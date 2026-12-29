#include "hal.h"
#include "library_and_pin.h"
#include "reset_trace.h"
#include <esp_system.h>

// ── 재부팅 사유 보고 ─────────────────────────────────────────────────────────
// 아이템박스가 게임 중에 스스로 재부팅하는 일이 있는데(1호점 BI2는 박스 여는 구간,
// LI 계열은 퍼즐 시작 순간), 사유를 어디에도 남기지 않아 전원 강하인지 크래시인지
// 가를 수 없었다. 부팅할 때마다 리셋 사유와 죽기 직전 위치를 crash_log로 서버에 보낸다.

RTC_NOINIT_ATTR ResetTrace g_resetTrace;
static char g_resetReport[96] = "";

static const char *ResetReasonStr(esp_reset_reason_t r) {
    switch (r) {
        case ESP_RST_POWERON:   return "POWERON";
        case ESP_RST_EXT:       return "EXT";
        case ESP_RST_SW:        return "SW";
        case ESP_RST_PANIC:     return "PANIC";
        case ESP_RST_INT_WDT:   return "INT_WDT";
        case ESP_RST_TASK_WDT:  return "TASK_WDT";
        case ESP_RST_WDT:       return "WDT";
        case ESP_RST_DEEPSLEEP: return "DEEPSLEEP";
        case ESP_RST_BROWNOUT:  return "BROWNOUT";
        case ESP_RST_SDIO:      return "SDIO";
        default:                return "UNKNOWN";
    }
}

// setup() 맨 앞에서 호출 — 이번 부팅이 g_resetTrace를 덮어쓰기 전에 읽어 둔다.
void ResetReportInit() {
    bool hasTrace = (g_resetTrace.magic == RESET_TRACE_MAGIC);
    const char *stateName =
        hasTrace ? GameStateName((GameState)g_resetTrace.gameState) : "";
    FormatResetReport(g_resetReport, sizeof(g_resetReport),
                      ResetReasonStr(esp_reset_reason()), hasTrace, stateName,
                      g_resetTrace.boxMotion, g_resetTrace.uptimeMs);
    g_resetTrace.magic = 0;  // 첫 loop() 전에 다시 죽으면 낡은 위치를 재사용하지 않는다
    Log("RESET", g_resetReport);
}

const char *ResetReportText() { return g_resetReport; }

// loop()마다 호출 — RAM 쓰기뿐이라 부담이 없다.
void ResetTraceUpdate() {
    g_resetTrace.uptimeMs  = millis();
    g_resetTrace.gameState = (uint8_t)gameState;
    g_resetTrace.boxMotion = (uint8_t)BoxMotionCode();
    g_resetTrace.magic     = RESET_TRACE_MAGIC;
}
