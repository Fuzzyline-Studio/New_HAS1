#include "HAS1_altar.h"
#include <HTTPClient.h>

// 생명칩 장부(chip_ledger.h)를 하드웨어·서버에 잇는 부분.
//  - 크랭크: taken_chip +1을 결과를 확인하며 보낸다. 서버가 못 받았으면 솔레노이드를 열지
//    않고 칩을 투입구에 둔 채 WifiTimerFunc가 다시 보내고, 전달된 뒤에 연다.
//  - 재부팅: 부팅 배출로 내려간 칩을 미전송으로 옮겨 서버 연결 뒤 보낸다. 다 올릴 때까지
//    새 크랭크는 솔레노이드를 열지 못한다(ChipLedgerBusy).
//  - 넘어온 칩이 있으면 부팅 배출도 서버 연결·재전송 뒤로 미룬다(ChipLedgerBeforePurge).
// 게임(game_state=activate)이 아닐 때는 보내지 않고, 게임을 벗어나면 장부를 지운다.
static RTC_NOINIT_ATTR ChipLedgerState chip_ledger;
static bool chip_orphan = false;          // 부팅 배출로 내려간 태그 미확인 칩 - 술래 태그 대기
static bool chip_hold = false;            // 크랭크 전송을 서버가 못 받아 투입구에 붙잡아 둔 칩
static uint8_t chip_send_failures = 0;
static unsigned long chip_next_retry_ms = 0;
static unsigned long chip_hold_since_ms = 0;

// HAS2_Wifi::Send()와 같은 요청. 라이브러리 Send()는 결과를 돌려주지 않아 직접 보낸다.
// 서버 주소는 HAS1_altar.h의 has2wifi 생성자와 같아야 한다.
// kind: 투입구 칩(kSendingHopper)인지 넘어온 칩(kSendingCarried)인지 - 요청 도중 리셋되면
// 다음 부팅이 그 칩을 다시 올리지 않게 장부에 표시해 둔다.
static int ChipSendOnce(uint8_t kind)
{
  if (WiFi.status() != WL_CONNECTED) return ChipLedger::kNotAttempted;
  const char *device_name = (const char *)my["device_name"];
  if (!device_name || !device_name[0]) return ChipLedger::kNotAttempted; // 서버 데이터를 아직 못 받음
  HTTPClient client;
  client.setReuse(false);
  client.setConnectTimeout(2000);
  client.setTimeout(3000);
  const String url = String(ALTAR_SERVER_HOST) + "/has2.php?request=Send&table=device&key=" +
                     String(device_name) + "&column=taken_chip&value=+1";
  if (!client.begin(url)) return ChipLedger::kNotAttempted;
  ChipLedger::sendBegin(chip_ledger, kind);
  const int code = client.GET();
  client.end();
  ChipLedger::sendEnd(chip_ledger);
  return code;
}

// 늦게 올린 칩을 서버 로그에도 남긴다(제단 전용 자유 형식 crash_log 재사용 - sensor.ino의
// RfidReportEvent와 같은 방식. 진짜 크래시 보고가 아직 안 나갔으면 덮어쓰지 않는다).
static void ChipReportEvent(const char *event, int code)
{
  Serial.printf("[Chip] %s code=%d pending=%u\n", event, code, (unsigned)chip_ledger.pending);
  if (g_crash_pending) return;
  snprintf(g_crash_msg, sizeof(g_crash_msg), "chip=%s code=%d pending=%u uptime=%lums",
           event, code, (unsigned)chip_ledger.pending, (unsigned long)millis());
  g_crash_pending = true;
}

// 부팅 배출을 재전송 뒤로 미뤄야 하면 true (setup이 TempleInit 뒤에 ChipLedgerBeforePurge를 부른다).
bool ChipLedgerBoot()
{
  const esp_reset_reason_t reason = esp_reset_reason();
  const bool trusted = reason == ESP_RST_SW || reason == ESP_RST_PANIC ||
                       reason == ESP_RST_INT_WDT || reason == ESP_RST_TASK_WDT ||
                       reason == ESP_RST_WDT;
  const ChipLedger::BootResult boot = ChipLedger::begin(chip_ledger, trusted);
  chip_orphan = boot.orphan;
  // OTA 전용 부팅은 게임 밖이고 서버에 칩을 올리지 않는다 - 예전 순서대로 배출한다.
  const bool defer_purge = boot.defer_purge && !OtaLeanBoot();
  if (!chip_ledger.pending && !chip_orphan) return defer_purge;
  Serial.printf("[Chip] boot: pending=%u recovered=%u orphan=%u\n", (unsigned)chip_ledger.pending,
                (unsigned)boot.recovered, chip_orphan ? 1u : 0u);
  if (!OtaLeanBoot())
  {
    BlackBoxAltar("altar.ledger.boot", chip_ledger.pending, boot.recovered, chip_orphan, (int32_t)reason);
  }
  return defer_purge;
}

// 미룬 부팅 배출 직전(TempleInit·DataChange 뒤): 넘어온 칩을 먼저 서버에 올린다.
// 서버가 계속 못 받으면 3번까지만 해 보고 배출로 넘어간다 - 남은 칩은 ChipLedgerService가
// 이어서 보내고, 그동안 크랭크는 막힌다. 게임 밖이면 DataChange가 이미 장부를 지웠다.
void ChipLedgerBeforePurge()
{
  uint8_t failures = 0;
  while (chip_ledger.pending && failures < 3 &&
         (String)(const char *)my["game_state"] == "activate")
  {
    esp_task_wdt_reset();
    const int code = ChipSendOnce(ChipLedger::kSendingCarried);
    const ChipLedger::SendResult result = ChipLedger::classify(code);
    BlackBoxAltar("altar.ledger.resend", code, chip_ledger.pending, (int32_t)result, 1);
    if (result == ChipLedger::NotSent)
    {
      ++failures;
      delay(500);
      continue;
    }
    ChipLedger::settle(chip_ledger);
    ChipReportEvent(result == ChipLedger::Delivered ? "resent" : "resend_unknown", code);
  }
  ChipLedger::purged(chip_ledger);
  BlackBoxAltar("altar.ledger.purge", chip_ledger.pending, failures, 0, 0);
}

void ChipLedgerLoad()
{
  if ((String)(const char *)my["game_state"] != "activate") return;
  ChipLedger::load(chip_ledger);
}

void ChipLedgerArm()
{
  ChipLedger::arm(chip_ledger);
}

void ChipLedgerUnload()
{
  ChipLedger::unload(chip_ledger);
}

// 게임을 벗어났다 - 남은 기록은 다음 게임에 넘기지 않는다.
void ChipLedgerClear()
{
  if (chip_ledger.pending && !OtaLeanBoot())
  {
    BlackBoxAltar("altar.ledger.cleared", chip_ledger.pending, 0, 0, 0);
  }
  ChipLedger::clear(chip_ledger);
  chip_orphan = false;
  chip_hold = false; // 붙잡아 둔 칩은 투입구에 남는다 - setting에서 크랭크로 꺼낸다
  chip_send_failures = 0;
}

// 못 올린 칩이 있다 - 그동안 크랭크는 솔레노이드를 열지 않는다.
bool ChipLedgerBusy()
{
  return chip_ledger.pending > 0 || chip_hold;
}

static void ChipRetryLater()
{
  if (chip_send_failures < UINT8_MAX) ++chip_send_failures;
  chip_next_retry_ms = millis() + ChipLedger::retryDelayMs(chip_send_failures);
}

// 술래 태그가 새로 확인될 때. 부팅 배출로 내려간 칩이 있고 부팅 직후면 그 칩을 센다.
void ChipLedgerTaggerSeen()
{
  if (!chip_orphan) return;
  chip_orphan = false;
  if (!ChipLedger::orphanClaimable((uint32_t)millis())) return;
  ChipLedger::claimOrphan(chip_ledger);
  chip_next_retry_ms = millis();
  BlackBoxAltar("altar.ledger.orphan", chip_ledger.pending, 0, 0, 0);
}

// 크랭크 입력 + 태그 + 칩이 확인된 순간, 솔레노이드를 열기 전에. HTTP 결과 코드를 돌려준다.
// 서버가 못 받았으면 칩을 붙잡아 둔다(ChipLedgerBusy가 true) - 장부의 armed는 그대로라
// 그 사이 재부팅돼도 부팅 배출과 함께 미전송으로 넘어간다.
int ChipLedgerCrank()
{
  // 게임 밖(ready 등)의 크랭크는 예전처럼 한 번 보내고 끝낸다 - 붙잡아 두면 다음 게임으로
  // 넘어가 그 게임의 칩으로 세질 수 있다.
  const bool in_game = (String)(const char *)my["game_state"] == "activate";
  const int code = ChipSendOnce(ChipLedger::kSendingHopper);
  if (in_game && ChipLedger::classify(code) == ChipLedger::NotSent)
  {
    chip_hold = true;
    chip_hold_since_ms = millis();
    chip_send_failures = 0;
    ChipRetryLater();
    Serial.printf("[Chip] server did not get the count (code=%d) - chip held until it does\n", code);
  }
  else
  {
    ChipLedger::unload(chip_ledger);
  }
  return code;
}

// WifiTimerFunc(2초)에서 호출 - 못 올린 칩을 한 번에 하나씩 다시 보낸다.
// 넘어온 미전송(pending)을 먼저 비우고, 그다음 붙잡아 둔 칩을 올린 뒤 배출한다.
void ChipLedgerService()
{
  if (chip_orphan && !ChipLedger::orphanClaimable((uint32_t)millis())) chip_orphan = false;
  if (!ChipLedgerBusy() || OtaLeanBoot()) return;
  if ((String)(const char *)my["game_state"] != "activate") return;

  // 자동 재전송 시한. 넘어온 칩은 버리고, 붙잡아 둔 칩은 자동 재전송만 그만둔다
  // (칩은 투입구에 남아 다음 크랭크가 새로 보낸다).
  if (chip_ledger.pending && ChipLedger::pendingExpired((uint32_t)millis()))
  {
    BlackBoxAltar("altar.ledger.expired", chip_ledger.pending, 1, 0, 0);
    while (chip_ledger.pending) ChipLedger::settle(chip_ledger);
    ChipReportEvent("carried_expired", 0);
  }
  if (chip_hold && ChipLedger::holdExpired((uint32_t)(millis() - chip_hold_since_ms)))
  {
    BlackBoxAltar("altar.ledger.expired", 0, 0, 0, 0);
    chip_hold = false;
    Serial.println("[Chip] held chip not delivered in time - waiting for the next crank");
  }
  if (!ChipLedgerBusy()) return;
  if (WiFi.status() != WL_CONNECTED) return;
  if ((long)(millis() - chip_next_retry_ms) < 0) return;

  const bool from_boot = chip_ledger.pending > 0;
  const int code = ChipSendOnce(from_boot ? ChipLedger::kSendingCarried : ChipLedger::kSendingHopper);
  const ChipLedger::SendResult result = ChipLedger::classify(code);
  BlackBoxAltar("altar.ledger.resend", code, chip_ledger.pending, (int32_t)result, from_boot);
  if (result == ChipLedger::NotSent)
  {
    ChipRetryLater();
    return;
  }
  chip_send_failures = 0;
  chip_next_retry_ms = millis();
  if (from_boot)
  {
    ChipLedger::settle(chip_ledger);
  }
  else
  {
    ChipLedger::unload(chip_ledger);
    chip_hold = false;
  }
  ChipReportEvent(result == ChipLedger::Delivered ? "resent" : "resend_unknown", code);
  // 붙잡아 둔 칩은 서버 처리가 끝난 지금 내린다(넘어온 미전송은 부팅 배출로 이미 내려갔다).
  if (!from_boot) ReleaseHeldChip();
}
