"""OBS cue video stutter: the game server's playback summary becomes a one-time alert."""
from pathlib import Path
import sys
import tempfile
import unittest
from types import SimpleNamespace

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from incidents import IncidentStore
from notifications import _event_properties, _send_slack_session, slack_event_reply, slack_message, slack_session_card
from datetime import timedelta

from telemetry import Event, parse_utc

START = parse_utc("2026-10-24T23:00:00+00:00")
CARD, PAGE = "1700000000.000100", "abcdefab-1234-1234-1234-123456789abc"


def at(seconds):
    return START + timedelta(seconds=seconds)


def stamp(seconds):
    return at(seconds).isoformat(timespec="microseconds")


def snapshot(second, seq, active=True):
    return Event(site_id="store-1", source="game_server", source_id="server-1", event_id=f"s{seq}",
                 observed_utc=stamp(second), occurred_utc=stamp(second), event_type="game_monitor_snapshot",
                 fields={"boot_id": "server-1", "event_seq": seq, "game_session_id": "game-1" if active else None,
                         "game_group": "g2" if active else None, "game_active": active, "snapshot_complete": True, "theme": "origin",
                         "participants": [], "active_incidents": []})


def playback(second, seq, *, stalls=3, total=2300, worst=900, started=None, **fields):
    return Event(site_id="store-1", source="game_server", source_id="server-1", event_id=f"p{seq}",
                 observed_utc=stamp(second), occurred_utc=stamp(second), event_type="obs_playback",
                 fields={"boot_id": "server-1", "event_seq": seq, "theme": "origin", "input": "LOOP_v14.mp4",
                         "reason": "ended", "started_utc": stamp(second - 120 if started is None else started),
                         "played_ms": 118000, "stalls": stalls, "stall_total_ms": total, "worst_stall_ms": worst,
                         "sys_cpu_avg": 41, "sys_cpu_max": 92, "obs_cpu_max": 5, "render_lag_frames": 12, **fields})


class FlowTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.store = IncidentStore(Path(self.temp.name) / "incidents.db")
        self.store.start_run("run-1")
        self.seq = 0

    def tearDown(self):
        self.store.close()
        self.temp.cleanup()

    def process(self, item, second):
        self.seq += 1
        self.store.process(self.seq, item, now=stamp(second), mono=100, run_id="run-1", channels=["slack", "notion"])
        self.store.db.execute("INSERT OR REPLACE INTO incident_meta VALUES ('delivery_run','run-1')")

    def incidents(self):
        return [tuple(row) for row in self.store.db.execute("SELECT device_id,state,reason,session_id FROM incident_state ORDER BY opened_utc")]

    def outbox(self):
        return [tuple(row) for row in self.store.db.execute("SELECT version,destination,state FROM incident_outbox ORDER BY id")]

    def claim(self, now_epoch=100):
        return self.store.claim(run_id="run-1", mono=100, now_epoch=now_epoch)

    def test_a_stuttering_show_is_announced_once_on_the_days_video_card(self):
        self.process(snapshot(0, 1, active=False), 0)
        self.process(playback(200, 2), 201)
        self.process(playback(200, 2), 202)  # the same line read again from a rotated file
        # 23:01:20 UTC on 10/24 is 10/25 in Korea.
        self.assertEqual(self.incidents(), [("OBS", "recovered", "obs_playback_stall", "영상-20261025")])
        claimed = {}
        for _ in range(2):
            row = self.claim()
            claimed[row["destination"]] = row["payload"]
            self.store.finish(row["id"], SimpleNamespace(state="delivered", retry_after=0, code="ok",
                              remote_id=CARD if row["destination"] == "slack" else PAGE), now_epoch=100, channels=["slack", "notion"])
        payload = claimed["slack"]
        self.assertEqual((payload["status"], payload["kind"], payload["device_mac"]), ("stalled", "obs_stall", None))
        self.assertEqual(payload["occurred_at"], stamp(80))  # when the show started, not when its summary came
        self.assertEqual((payload["stall"]["stalls"], payload["stall"]["stall_total_ms"], payload["stall"]["input"]),
                         (3, 2300, "LOOP_v14.mp4"))
        # Over when reported: no recovery follow-up, and no blackbox table (there is no device).
        self.assertEqual(self.outbox(), [(1, "slack", "delivered"), (1, "notion", "delivered")])
        self.assertIsNone(self.claim())
        # The card lists it with its numbers.
        session = self.store.slack_session(self.store.db.execute("SELECT incident_id FROM incident_state").fetchone()[0])
        self.assertIn("3회 합계 2.3초 밀림 (최대 0.9초)", str(slack_session_card(payload, session)))

    def test_what_is_not_announced(self):
        self.process(snapshot(0, 1, active=False), 0)
        self.process(playback(200, 2, stalls=0, total=0, worst=0), 201)     # played cleanly
        self.process(playback(210, 3, stalls=1, total=300, worst=300), 211)  # too short to notice
        self.process(playback(220, 4, stalls=True, total="2300"), 221)       # malformed numbers
        self.process(playback(230, 5), 230 + 301)                            # an old file read again
        self.assertEqual(self.incidents(), [])

    def test_it_is_sent_during_a_game_and_ages_out_when_undeliverable(self):
        self.process(snapshot(0, 1), 0)  # a game is running; the stutter still goes to the video card
        self.process(playback(100, 2), 101)
        self.assertEqual(self.incidents()[0][3], "영상-20261025")
        row = self.claim()
        self.store.finish(row["id"], SimpleNamespace(state="retryable", retry_after=0, code="http_503", remote_id=None),
                          now_epoch=100, channels=["slack", "notion"])
        self.assertEqual(self.outbox()[0][2], "retryable")  # not canceled for being "closed"
        self.store.db.execute("UPDATE incident_outbox SET next_attempt=0")
        self.assertIsNone(self.claim(now_epoch=at(100).timestamp() + 3601))
        self.assertEqual([state for _, _, state in self.outbox()], ["canceled", "canceled"])

    def test_a_bad_start_time_falls_back_to_the_summary_time(self):
        self.process(snapshot(0, 1, active=False), 0)
        self.process(playback(200, 2, started=-90000), 201)  # more than an hour before: not this show
        opened = self.store.db.execute("SELECT opened_utc FROM incident_state").fetchone()[0]
        self.assertEqual(opened, stamp(200))


class CardTests(unittest.TestCase):
    STALL = {"incident_id": "incident-v", "site_id": "store-1", "device_id": "OBS", "device_mac": None,
             "game_session_id": "영상-20261025", "status": "stalled", "role": "obs", "kind": "obs_stall",
             "occurred_at": stamp(0), "opened_at": stamp(0), "close_reason": "obs_playback_stall",
             "stall": {"input": "LOOP_v14.mp4", "stalls": 3, "stall_total_ms": 2300, "worst_stall_ms": 900,
                       "sys_cpu_max": 92, "obs_cpu_max": 5, "render_lag_frames": 12}}

    def test_texts(self):
        text = str(slack_message(self.STALL))
        self.assertIn("🎞️ 영상 끊김", text)
        self.assertIn("PC CPU 최대 92% · OBS CPU 최대 5% · 렌더 지연 12프레임", text)
        reply = slack_event_reply(self.STALL, {})["text"]
        self.assertEqual(reply, "🎞️ 영상 끊김 · LOOP_v14.mp4 · 3회 합계 2.3초 밀림 (최대 0.9초) · "
                                "PC CPU 최대 92% · OBS CPU 최대 5% · 렌더 지연 12프레임 · 재생 시작 10/25 08:00:00")
        item = {"device_id": "OBS", "state": "recovered", "reason": "obs_playback_stall", "opened_utc": stamp(0),
                "updated_utc": stamp(120), "stall": '{"stalls": 3, "stall_total_ms": 2300, "worst_stall_ms": 900}'}
        card = slack_session_card(self.STALL, {"session_id": "영상-20261025", "site_id": "store-1", "incidents": [item, item]})
        self.assertEqual(card["blocks"][0]["text"]["text"], "🎞️ 영상 끊김 2건 · 훈련소 영상 10/25")
        self.assertIn("🎞️ 10/25 08:00:00 재생 · 3회 합계 2.3초 밀림 (최대 0.9초)", str(card))
        # Mixed with a device outage (never queued so, but rendered sanely): the usual title.
        mixed = slack_session_card(self.STALL, {"incidents": [item, {"device_id": "BG", "state": "open", "opened_utc": stamp(0)}]})
        self.assertIn("🔴 장애 진행 중 1건", mixed["blocks"][0]["text"]["text"])

    def test_notion_row(self):
        properties = _event_properties(self.STALL, "stalled", "incident-v")
        self.assertEqual(properties["이벤트"]["title"][0]["text"]["content"], "OBS 영상 끊김")
        self.assertEqual(properties["상태"]["status"]["name"], "복구됨")
        self.assertEqual(properties["장치"]["select"]["name"], "OBS")
        self.assertEqual(properties["종료 사유"]["select"]["name"], "영상 끊김")
        self.assertNotIn("지속(초)", properties)
        self.assertNotIn("MAC", properties)

    def test_first_of_the_day_opens_a_card_and_later_ones_only_edit_and_thread(self):
        calls = []
        def call(url, method, body, token):
            calls.append((url.rsplit("/", 1)[-1], body.get("thread_ts"), body.get("reply_broadcast")))
            return {"status": 200, "body": '{"ok": true, "ts": "1700000000.000100"}'}
        result = _send_slack_session(call, "xoxb-synthetic-token", "C0123456789", self.STALL)
        self.assertEqual((result.state, result.remote_id), ("delivered", CARD))
        self.assertEqual(calls, [("chat.postMessage", None, None), ("chat.postMessage", CARD, None)])
        calls.clear()
        _send_slack_session(call, "xoxb-synthetic-token", "C0123456789", dict(self.STALL, slack_session={"ts": CARD, "incidents": []}))
        self.assertEqual(calls, [("chat.update", None, None), ("chat.postMessage", CARD, None)])


if __name__ == "__main__":
    unittest.main()
