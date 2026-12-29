#pragma once
// 재부팅 사유 보고 문자열 조립 — 하드웨어 의존이 없어 호스트 테스트로 검증한다
// (tests/run_reset_trace_tests.py).
//
// HAS2_Wifi::Send()는 value를 URL 인코딩 없이 GET 쿼리에 그대로 붙이므로
// 영문·숫자·밑줄만 쓴다(공백·'='·'&'가 들어가면 서버가 값을 잘라 읽는다).
#include <stdint.h>
#include <stdio.h>

// 직전 부팅이 죽기 직전의 위치. RTC 메모리에 두어 전원이 유지되는 리셋(브라운아웃·
// 패닉·워치독·ESP.restart)에서는 살아남고, 전원이 완전히 끊기면 magic이 깨진다.
#define RESET_TRACE_MAGIC 0x49544231u  // "ITB1"
struct ResetTrace {
    uint32_t magic;
    uint32_t uptimeMs;   // 마지막 loop() 시각
    uint8_t  gameState;  // GameState
    uint8_t  boxMotion;  // 0 정지, 1 여는 중, 2 닫는 중
};

// 예: reason_BROWNOUT_state_BOX_OPENING_box_1_uptime_48213ms
//     reason_POWERON_state_none            (직전 위치를 알 수 없음)
static inline int FormatResetReport(char *out, size_t size, const char *reason,
                                    bool hasTrace, const char *stateName,
                                    unsigned boxMotion, uint32_t uptimeMs) {
    if (!hasTrace)
        return snprintf(out, size, "reason_%s_state_none", reason);
    return snprintf(out, size, "reason_%s_state_%s_box_%u_uptime_%lums",
                    reason, stateName, boxMotion, (unsigned long)uptimeMs);
}
