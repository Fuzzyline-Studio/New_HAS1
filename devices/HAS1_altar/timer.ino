#include "HAS1_altar.h"

void TimerInit()
{
  static const esp_task_wdt_config_t wdt_cfg = {
    .timeout_ms    = 30000,
    .idle_core_mask = 0,
    .trigger_panic  = true,
  };
  esp_task_wdt_reconfigure(&wdt_cfg);  // 이미 초기화된 WDT 설정만 변경
  esp_task_wdt_add(NULL);              // 현재 태스크(loop) 등록
  wifi_timer_id = wifi_timer.setInterval(2000, WifiTimerFunc);
}
/**
 * @brief 타이머 동작
 */
void TimerRun()
{
  esp_task_wdt_reset();
  g_loop_count++;
  BleAdvertiserMaintain();
  WifiLinkMaintain(); // Wi-Fi가 끊기면 직전 AP로 먼저 다시 붙는다 (연결 중이면 바로 반환)
  rfid_timer.run();
  nsec_tag_timer.run();
  wifi_timer.run();
}

/**
 * @brief RFID가 연속적으로 찍히지 않게 하기위해 플래그를 줌
 */
void RfidTagTimerFunc()
{
  rfid_tag = false;
}

void WifiTimerFunc()
{
  BREADCRUMB("WifiTimerFunc");
  // 직전 AP 재접속이 진행 중이면 서버 통신을 건너뛴다 - has2wifi.Loop()의 MaintainWifi가
  // 스캔으로 loop를 멈추고 못 붙으면 바로 재시작하기 때문이다. 재접속을 그만두면 다시 돈다.
  const bool rejoining = WifiLinkRecovering();
  if (!rejoining) has2wifi.Loop(DataChange);
  ChipLedgerService(); // 못 보낸 생명칩 재전송 (DataChange가 게임 상태를 반영한 뒤)
  if (!rejoining)
  {
    WifiLinkReportSend((const char *)my["device_name"]); // 크래시 보고가 남아 있으면 다음 tick에
    CrashReportSend((const char *)my["device_name"]);
  }
  CrashNvsFlush();
}

void NsecTagTimerFailFunc()
{
  Serial.println("Tag failed");
  nsec_tag_num = 0;
  nsec_tag_bool = false;
}

void NsecTagTimerSuccessFunc()
{
  Serial.println("Tag success, 2s elapsed");
  nsec_tag_num = 0;
}
