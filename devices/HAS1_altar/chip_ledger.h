#ifndef HAS1_ALTAR_CHIP_LEDGER_H
#define HAS1_ALTAR_CHIP_LEDGER_H

#include <stdint.h>

// 제단에 들어간 생명칩이 서버 집계 없이 사라지지 않게 하는 장부.
// Arduino 의존성이 없어 호스트 테스트(tests/run_chip_ledger_tests.py)로 그대로 검증한다.
//
// 배경(2026-12-16~20 1호점 LA): 술래 태그 직후 제단이 재부팅되거나 Wi-Fi가 끊기면
//  - 부팅 배출(setup의 2초 통전)이 투입구에 있던 칩을 집계 없이 내리고,
//  - 크랭크 때 보낸 taken_chip +1이 실패해도 재시도 없이 솔레노이드가 열려
// "칩은 떨어졌는데 서버는 못 받은" 일이 반복됐다(직원이 수동 바침 처리).
//
// 규칙(하드웨어 팀 요청): 서버에 못 올린 칩이 있는 동안은 솔레노이드를 움직이지 않는다 -
// 통전 노이즈가 재전송·복구 구간과 겹치지 않게, 올린 다음에 연다.
//  - 크랭크 전송이 "서버가 못 받음"으로 끝나면 칩을 투입구에 둔 채(armed 유지) 다시
//    보내고, 전달된 뒤에 연다.
//  - 그 사이 재부팅되면 그 칩은 미전송(pending)으로 넘어가고, 부팅 배출을 서버 연결·
//    재전송 뒤로 미룬다. pending이 남아 있는 동안은 새 크랭크도 솔레노이드를 열지 않는다.
// 예외는 하나: Wi-Fi가 안 붙어 재부팅만 도는 경우 부팅 배출을 kMaxDeferredBoots번까지만
// 미루고 그 뒤로는 예전처럼 배출부터 한다(걸린 칩을 내리는 수단을 잃지 않게).
//
// 상태는 RTC no-init 메모리에 둔다: 재부팅(소프트웨어·패닉·워치독)을 건너가야 한다.
// 전원 투입·브라운아웃·외부 리셋 뒤에는 믿지 않고 지운다 - 그 경우는 직원이 전원을
// 뺐다 꽂은 것이고 이미 수동으로 바침 처리했을 수 있어, 다시 보내면 두 번 세진다.
struct ChipLedgerState {
    uint32_t magic;
    uint8_t loaded;   // 게임 중 IR이 본 칩이 투입구에 있다(아직 배출 전)
    uint8_t armed;    // 그 칩에 술래 태그까지 확인됐다(크랭크만 남음)
    uint8_t pending;  // 재부팅을 넘어온(부팅 배출로 내려가는) 칩 중 서버에 아직 못 올린 개수
    uint8_t deferred; // 부팅 배출을 재전송 뒤로 미룬 채 끝난 부팅이 연속 몇 번인지
    uint8_t sending;  // 지금 HTTP 요청이 나가 있다: 1 = 투입구 칩, 2 = 넘어온 칩 (0 = 없음)
    uint8_t check;
};

namespace ChipLedger {

static const uint32_t kMagic = 0x43484c31; // "CHL1"
static const uint8_t kMaxPending = 20;
// 부팅 배출로 내려간 "태그 미확인" 칩은 부팅 뒤 이 시간 안에 술래가 태그해야 센다.
static const uint32_t kOrphanClaimMs = 30000;
static const uint32_t kRetryInitialMs = 2000;
static const uint32_t kRetryMaxMs = 10000;
// 부팅 배출은 연속 이 횟수의 부팅까지만 재전송 뒤로 미룬다.
static const uint8_t kMaxDeferredBoots = 2;
// 자동 재전송은 오래 끌지 않는다 - 그 사이 직원이 수동으로 바침 처리했을 수 있어, 한참
// 뒤에 다시 올리면 두 번 세진다.
//  - 붙잡아 둔 칩: 이 시간이 지나면 자동 재전송을 그만둔다. 칩은 투입구에 남고, 술래가
//    크랭크를 다시 돌리면 그때 새로 보낸다.
//  - 넘어온 칩: 부팅 뒤 이 시간이 지나도 못 올렸으면 버린다.
static const uint32_t kHoldMaxMs = 20000;
static const uint32_t kPendingMaxMs = 60000;
static const uint8_t kSendingHopper = 1;
static const uint8_t kSendingCarried = 2;

inline uint8_t checksum(const ChipLedgerState &s) {
    return static_cast<uint8_t>(0xA5u ^ s.loaded ^ (s.armed << 1) ^ (s.pending << 2) ^
                                (s.pending >> 3) ^ (s.deferred << 6) ^ (s.sending << 4));
}

inline void seal(ChipLedgerState &s) {
    s.magic = kMagic;
    s.check = checksum(s);
}

inline bool valid(const ChipLedgerState &s) {
    return s.magic == kMagic && s.loaded <= 1 && s.armed <= 1 && s.pending <= kMaxPending &&
           s.deferred <= kMaxDeferredBoots && s.sending <= kSendingCarried &&
           s.check == checksum(s);
}

inline void clear(ChipLedgerState &s) {
    s.loaded = 0;
    s.armed = 0;
    s.pending = 0;
    s.deferred = 0;
    s.sending = 0;
    seal(s);
}

struct BootResult {
    uint8_t recovered; // 태그까지 확인된 칩이 부팅 배출로 내려감 - 바로 미전송으로 옮겼다
    bool orphan;       // 태그 미확인 칩이 부팅 배출로 내려감 - 술래 태그를 기다린다
    bool defer_purge;  // 못 올린 칩이 있다 - 부팅 배출을 서버 연결·재전송 뒤로 미룬다
};

// 부팅 때 한 번, 부팅 배출(솔레노이드 2초) 전에. trusted = 웜 리셋(SW·패닉·워치독).
// 이번 부팅의 배출(바로든 미뤄서든)이 투입구를 비우므로 loaded/armed는 여기서 끝난다.
inline BootResult begin(ChipLedgerState &s, bool trusted) {
    BootResult result = {0, false, false};
    if (!trusted || !valid(s)) {
        clear(s);
        return result;
    }
    // 요청이 나가 있는 도중에 리셋됐다 - 서버가 이미 셌을 수 있으므로 그 칩은 다시
    // 올리지 않는다(결과 불명과 같은 처리).
    const uint8_t interrupted = s.sending;
    s.sending = 0;
    if (interrupted == kSendingCarried && s.pending) --s.pending;
    if (interrupted == kSendingHopper) {
        // 투입구 칩의 집계 요청이 나가 있었다 - 넘기지 않는다.
    } else if (s.loaded && s.armed) {
        if (s.pending < kMaxPending) ++s.pending;
        result.recovered = 1;
    } else if (s.loaded) {
        result.orphan = true;
    }
    s.loaded = 0;
    s.armed = 0;
    if (s.pending && s.deferred < kMaxDeferredBoots) {
        ++s.deferred;
        result.defer_purge = true;
    } else {
        s.deferred = 0;
    }
    seal(s);
    return result;
}

// 미뤘던 부팅 배출까지 왔다(서버 연결·재전송 시도를 마쳤다).
inline void purged(ChipLedgerState &s) {
    s.deferred = 0;
    seal(s);
}

// 게임 중 IR이 칩을 봤다. 이미 태그까지 확인된 칩이 있으면 그 확인은 유지한다
// (IR 채터링이나 두 번째 칩이 확인을 지우지 않게).
inline void load(ChipLedgerState &s) {
    if (!s.loaded) s.armed = 0;
    s.loaded = 1;
    seal(s);
}

// HTTP 요청 직전/직후. 그 사이 리셋되면 다음 부팅의 begin()이 그 칩을 넘기지 않는다.
inline void sendBegin(ChipLedgerState &s, uint8_t kind) {
    s.sending = kind;
    seal(s);
}

inline void sendEnd(ChipLedgerState &s) {
    s.sending = 0;
    seal(s);
}

inline bool holdExpired(uint32_t held_ms) { return held_ms >= kHoldMaxMs; }
inline bool pendingExpired(uint32_t uptime_ms) { return uptime_ms >= kPendingMaxMs; }

// 투입구의 칩에 술래 태그가 확인됐다(순서 무관).
inline void arm(ChipLedgerState &s) {
    if (!s.loaded) return;
    s.armed = 1;
    seal(s);
}

// 투입구의 칩 처리가 끝났다: 서버 집계가 끝나 배출하거나, 집계 없이 배출(setting).
inline void unload(ChipLedgerState &s) {
    s.loaded = 0;
    s.armed = 0;
    seal(s);
}

// 부팅 배출로 내려간 태그 미확인 칩을 술래 태그가 뒤늦게 확인했다.
inline void claimOrphan(ChipLedgerState &s) {
    if (s.pending < kMaxPending) ++s.pending;
    seal(s);
}

// 넘어온 미전송 1건을 정리한다(전달됨, 또는 결과 불명이라 포기).
inline void settle(ChipLedgerState &s) {
    if (s.pending) --s.pending;
    seal(s);
}

inline bool orphanClaimable(uint32_t uptime_ms) {
    return uptime_ms < kOrphanClaimMs;
}

// HTTP 결과 분류. 재시도는 "서버가 받지 못한 게 확실한" 경우만 한다 - 요청이 나간 뒤
// 응답만 잃은 경우(타임아웃·연결 끊김·중계 500)에 다시 보내면 서버가 두 번 셀 수 있고,
// 두 번 세는 쪽이 한 번 빠지는 쪽보다 나쁘다(빠진 칩은 직원이 보고 고칠 수 있다).
enum SendResult { Delivered = 0, NotSent = 1, Unknown = 2 };

// 요청을 아예 시도하지 않았다(Wi-Fi 끊김·서버 데이터 없음). HTTPClient 코드와 겹치지 않는 값.
static const int kNotAttempted = -100;

inline SendResult classify(int http_code) {
    if (http_code == 200) return Delivered;
    // HTTPClient: -1 연결 실패, -2 헤더 전송 실패. (-4는 요청을 다 보낸 뒤 응답 대기 중에도
    // 나오므로 "못 받음"으로 보지 않는다.)
    if (http_code == kNotAttempted || http_code == -1 || http_code == -2) return NotSent;
    return Unknown;
}

inline uint32_t retryDelayMs(uint8_t failures) {
    uint32_t delay_ms = kRetryInitialMs;
    for (uint8_t i = 1; i < failures && delay_ms < kRetryMaxMs; ++i) delay_ms *= 2;
    return delay_ms > kRetryMaxMs ? kRetryMaxMs : delay_ms;
}

} // namespace ChipLedger

#endif
