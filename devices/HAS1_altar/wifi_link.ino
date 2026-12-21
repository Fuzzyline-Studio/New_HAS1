#include "HAS1_altar.h"
#include <HTTPClient.h>

// Wi-Fi 재접속 순서(wifi_link.h)를 하드웨어·서버에 잇는 부분.
//  - 끊기면 직전 AP로 스캔 없이 다시 붙는다. 그동안 WifiTimerFunc는 has2wifi.Loop()를 돌리지
//    않아 라이브러리의 스캔·재시작(MaintainWifi)이 끼어들지 않는다. loop()는 멈추지 않는다.
//  - 직전 AP 재접속을 그만두면 그때부터 라이브러리 경로가 예전처럼 돈다.
//  - 처음 끊긴 사유 코드와 직전 신호 세기를 복귀 뒤 서버 로그(crash_log)로 올린다. 재시작까지
//    갔으면 RTC로 넘겨 다음 부팅이 올린다.
static RTC_NOINIT_ATTR WifiLinkCarry wifi_carry;
static WifiLink::Policy wifi_policy;

// 직전 AP. 연결돼 있는 동안 한 번 받아 둔다.
static bool wifi_ap_known = false;
static String wifi_ap_ssid;
static String wifi_ap_psk;
static uint8_t wifi_ap_bssid[6];
static int32_t wifi_ap_channel = 0;
static int8_t wifi_last_rssi = 0;
static unsigned long wifi_rssi_sampled_ms = 0;

// 이번 끊김의 첫 사유. Wi-Fi 이벤트 태스크가 쓰고 loop가 읽는다. 재접속하려고 우리가 직접
// 끊을 때 나는 이벤트(ASSOC_LEAVE)가 덮어쓰지 않게 처음 것만 잡는다.
static volatile bool wifi_reason_latched = false;
static volatile uint8_t wifi_first_reason = 0;
static volatile int8_t wifi_event_rssi = 0;        // 끊긴 순간 드라이버가 알려 준 신호 세기(0 = 없음)
static volatile unsigned long wifi_reason_ms = 0;  // 그 이벤트를 받은 시각
// 연결을 유지한 채 이만큼 지난 사유는 버린다 - loop가 멈춘 사이(2초 통전·HTTP) 드라이버가
// 스스로 다시 붙어 끊김을 못 본 경우, 그 사유가 다음 끊김의 것으로 올라가지 않게.
static const unsigned long kWifiReasonStaleMs = 10000;
static const uint8_t kWifiReportMaxTries = 5;
static uint8_t wifi_report_tries = 0;

// 서버에 올릴 기록 한 건(crash_log 재사용 - chip_ledger.ino의 ChipReportEvent와 같은 방식).
// 진짜 크래시 보고와 겹치지 않게 따로 들고 있다가 그 뒤에 보낸다.
static bool wifi_report_pending = false;
static bool wifi_report_from_carry = false;
static char wifi_report_msg[96] = "";

static void WifiLinkBlackBox(const char *label, int32_t a, int32_t b, int32_t c, int32_t d)
{
  if (OtaLeanBoot()) return; // OTA 전용 부팅은 블랙박스를 띄우지 않는다
  BlackBoxAltar(label, a, b, c, d);
}

// crash_log 값은 URL 인코딩 없이 나가므로 A-Z a-z 0-9 - _ . 만 쓴다(crash.ino UrlSafeInPlace).
static void WifiLinkQueueReport(const char *event, uint8_t reason, int8_t rssi, uint32_t down_ms,
                                uint8_t tries, const char *via, bool from_carry)
{
  // 재시작을 넘어온 기록을 아직 못 올렸으면 그쪽을 지킨다(이번 건은 블랙박스에만 남는다).
  if (wifi_report_pending && wifi_report_from_carry && !from_carry) return;
  // "reason_"이라고 쓰지 않는다 - 서버가 crash_log의 reason_<대문자·숫자>를 크래시 사유로 읽는다.
  snprintf(wifi_report_msg, sizeof(wifi_report_msg), "wifi_%s_code_%u_rssi_%d_down_%lums_tries_%u_via_%s",
           event, (unsigned)reason, (int)rssi, (unsigned long)down_ms, (unsigned)tries, via);
  wifi_report_pending = true;
  wifi_report_from_carry = from_carry;
  wifi_report_tries = 0;
  Serial.printf("[WifiLink] %s\n", wifi_report_msg);
}

// setup: 블랙박스를 띄운 뒤, Wi-Fi 접속 전에. 직전 부팅이 Wi-Fi를 못 살려 재시작했으면 그 기록을
// 올릴 준비를 한다.
void WifiLinkBoot()
{
  if (esp_reset_reason() != ESP_RST_SW)
  {
    WifiLink::clear(wifi_carry);
    return;
  }
  if (!WifiLink::valid(wifi_carry)) return;
  WifiLinkQueueReport("restart", wifi_carry.reason, wifi_carry.rssi, wifi_carry.down_ms,
                      wifi_carry.tries, "reboot", true);
  WifiLinkBlackBox("altar.wifi.carry", wifi_carry.reason, wifi_carry.rssi,
                   (int32_t)wifi_carry.down_ms, wifi_carry.tries);
}

static void WifiLinkOnDisconnected(WiFiEvent_t, WiFiEventInfo_t info)
{
  if (wifi_reason_latched) return;
  // ASSOC_LEAVE는 이쪽(펌웨어·라이브러리)이 스스로 끊은 것이라 끊김의 원인이 아니다.
  if (info.wifi_sta_disconnected.reason == WIFI_REASON_ASSOC_LEAVE) return;
  wifi_first_reason = (uint8_t)info.wifi_sta_disconnected.reason;
  wifi_event_rssi = (int8_t)info.wifi_sta_disconnected.rssi;
  wifi_reason_ms = millis();
  wifi_reason_latched = true;
}

// TempleInit: has2wifi.Setup()이 Wi-Fi를 붙인 뒤에(부팅 접속 과정의 끊김 이벤트는 잡지 않는다).
void WifiLinkInit()
{
  WiFi.onEvent(WifiLinkOnDisconnected, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
}

static void WifiLinkRememberAp()
{
  const uint8_t *bssid = WiFi.BSSID();
  wifi_ap_ssid = WiFi.SSID();
  wifi_ap_psk = WiFi.psk();
  wifi_ap_channel = WiFi.channel();
  if (!bssid || wifi_ap_ssid.length() == 0 || wifi_ap_channel <= 0)
  {
    wifi_ap_known = false;
    return;
  }
  memcpy(wifi_ap_bssid, bssid, sizeof(wifi_ap_bssid));
  wifi_ap_known = true;
}

// 끊긴 순간의 신호 세기: 드라이버가 이벤트로 알려 준 값이 있으면 그것, 없으면 마지막으로 잰 값.
static int8_t WifiLinkLostRssi()
{
  return (wifi_reason_latched && wifi_event_rssi != 0) ? (int8_t)wifi_event_rssi : wifi_last_rssi;
}

static void WifiLinkJoin(bool pinned, uint8_t attempt)
{
  if (attempt > 1)
  {
    // 앞선 시도가 아직 접속 중이면 설정을 바꿀 수 없다("sta is connecting") - 먼저 멈춘다.
    WiFi.disconnect(false, false);
    const unsigned long started = millis();
    while (WiFi.status() != WL_DISCONNECTED && millis() - started < 300) delay(10);
  }
  Serial.printf("[WifiLink] rejoin attempt %u (%s) ch=%ld\n", (unsigned)attempt,
                pinned ? "same AP" : "any AP", (long)wifi_ap_channel);
  WifiLinkBlackBox("altar.wifi.rejoin", attempt, pinned, wifi_ap_channel, 0);
  WiFi.begin(wifi_ap_ssid.c_str(), wifi_ap_psk.c_str(), pinned ? wifi_ap_channel : 0,
             pinned ? wifi_ap_bssid : nullptr, true);
}

// loop마다(TimerRun). 연결돼 있으면 상태 확인만 하고 바로 돌아간다.
void WifiLinkMaintain()
{
  const bool connected = WiFi.status() == WL_CONNECTED;
  const unsigned long now = millis();
  const bool was_gave_up = wifi_policy.gaveUp();
  const WifiLink::Action action = wifi_policy.tick(connected, wifi_ap_known, (uint32_t)now);

  switch (action)
  {
  case WifiLink::Idle:
    if (!wifi_ap_known) WifiLinkRememberAp();
    if (now - wifi_rssi_sampled_ms >= 2000)
    {
      wifi_rssi_sampled_ms = now;
      wifi_last_rssi = (int8_t)WiFi.RSSI();
    }
    if (wifi_reason_latched && now - wifi_reason_ms > kWifiReasonStaleMs)
    {
      wifi_reason_latched = false;
      wifi_ap_known = false; // 그사이 다른 AP로 붙었을 수 있다 - 다음 loop에서 다시 받아 둔다
    }
    break;

  case WifiLink::JoinPinned:
  case WifiLink::JoinAny:
    if (wifi_policy.attempts() == 1)
    {
      Serial.printf("[WifiLink] lost: reason=%u last_rssi=%d\n",
                    wifi_reason_latched ? (unsigned)wifi_first_reason : 0u, (int)wifi_last_rssi);
      WifiLinkBlackBox("altar.wifi.lost", wifi_reason_latched ? wifi_first_reason : 0,
                       wifi_last_rssi, wifi_ap_channel, 0);
    }
    WifiLinkJoin(action == WifiLink::JoinPinned, wifi_policy.attempts());
    break;

  case WifiLink::GiveUp:
  {
    // 여기서부터 라이브러리가 스캔하고, 못 붙으면 재시작한다 - 다음 부팅이 올리게 넘긴다.
    const uint32_t down_ms = wifi_policy.downMs((uint32_t)now);
    WifiLink::store(wifi_carry, wifi_reason_latched ? wifi_first_reason : 0, WifiLinkLostRssi(),
                    wifi_policy.attempts(), down_ms);
    // 마지막 시도가 아직 접속 중이면 라이브러리의 스캔이 실패해 후보를 하나도 못 보고 바로
    // 재시작한다(HAS2_Wifi TryConnect 주석) - 멈춘 뒤에 넘긴다.
    WiFi.disconnect(false, false);
    {
      const unsigned long started = millis();
      while (WiFi.status() != WL_DISCONNECTED && millis() - started < 1000) delay(10);
    }
    Serial.printf("[WifiLink] rejoin gave up after %u tries (%lu ms) - library scan/restart path\n",
                  (unsigned)wifi_policy.attempts(), (unsigned long)down_ms);
    WifiLinkBlackBox("altar.wifi.giveup", wifi_policy.attempts(), (int32_t)down_ms, 0, 0);
    break;
  }

  case WifiLink::Recovered:
  {
    const uint32_t down_ms = wifi_policy.downMs((uint32_t)now);
    WiFi.setSleep(false); // 라이브러리 TryConnect와 같은 설정(응답 지연 방지)
    WifiLinkQueueReport("back", wifi_reason_latched ? wifi_first_reason : 0, WifiLinkLostRssi(),
                        down_ms, wifi_policy.attempts(), was_gave_up ? "scan" : "fast", false);
    WifiLinkBlackBox("altar.wifi.back", (int32_t)down_ms, wifi_policy.attempts(), was_gave_up, 0);
    WifiLink::clear(wifi_carry);
    wifi_reason_latched = false;
    WifiLinkRememberAp(); // 다른 AP로 붙었을 수 있다
    break;
  }

  case WifiLink::Wait:
    break;
  }
}

// 직전 AP 재접속이 진행 중이다 - WifiTimerFunc가 그동안 서버 통신을 돌리지 않는다.
bool WifiLinkRecovering()
{
  return wifi_policy.recovering();
}

// WifiTimerFunc: 크래시 보고가 나간 다음 tick에 보낸다(둘이 같은 crash_log 칸을 쓴다).
// 서버가 받은 것(200)을 확인한 뒤에 지운다 - HAS2_Wifi::Send()는 결과를 돌려주지 않아 직접
// 보낸다(chip_ledger.ino ChipSendOnce와 같은 요청). 몇 번 해도 안 되면 버린다.
void WifiLinkReportSend(const char *device_name)
{
  if (!wifi_report_pending || g_crash_pending) return;
  if (!device_name || device_name[0] == '\0' || WiFi.status() != WL_CONNECTED) return;
  HTTPClient client;
  client.setReuse(false);
  client.setConnectTimeout(2000);
  client.setTimeout(3000);
  const String url = String(ALTAR_SERVER_HOST) + "/has2.php?request=Send&table=device&key=" +
                     String(device_name) + "&column=crash_log&value=" + wifi_report_msg;
  const int code = client.begin(url) ? client.GET() : -1;
  client.end();
  if (code != 200 && ++wifi_report_tries < kWifiReportMaxTries) return;
  wifi_report_pending = false;
  if (wifi_report_from_carry) WifiLink::clear(wifi_carry);
  wifi_report_from_carry = false;
}
