#ifndef HAS1_ALTAR_WIFI_LINK_H
#define HAS1_ALTAR_WIFI_LINK_H

#include <stdint.h>

// Wi-Fi가 끊겼을 때 직전 AP로 먼저 다시 붙는 순서와, 끊긴 사유를 재부팅 너머로 넘기는 기록.
// Arduino 의존성이 없어 호스트 테스트(tests/run_wifi_link_tests.py)로 그대로 검증한다.
//
// 배경(2026-12-21 1호점 LA 14:04): Wi-Fi가 끊기면 HAS2_Wifi::MaintainWifi()가 스캔을 두 번
// 하고(회당 2~4초), -70 dBm보다 약한 AP는 건너뛰고, 후보당 3초 안에 못 붙으면 바로
// ESP.restart() 한다. 순간 끊김도 재부팅까지 가서 제단이 30~40초 반응하지 않았고, 왜
// 끊겼는지는 어디에도 남지 않았다.
//
// 순서: 끊기면 방금 붙어 있던 AP(채널·BSSID 고정)로 스캔 없이 다시 붙어 보고, 안 되면
// 같은 SSID의 아무 AP로 한 번 더 해 본다. 그래도 안 되면 그때 라이브러리의 예전 경로
// (스캔 → 후보 순서대로 → 재시작)로 넘긴다. 직전 AP는 신호가 약해도 시도한다.
struct WifiLinkCarry {
    uint32_t magic;
    uint32_t down_ms; // 끊긴 뒤 라이브러리 경로로 넘기기까지 걸린 시간
    uint8_t reason;   // 처음 끊긴 순간의 Wi-Fi 사유 코드(wifi_err_reason_t), 0 = 모름
    int8_t rssi;      // 끊기기 전 마지막으로 잰 신호 세기(dBm), 0 = 모름
    uint8_t tries;    // 직전 AP 재접속을 몇 번 해 봤는지
    uint8_t check;
};

namespace WifiLink {

static const uint32_t kMagic = 0x574c4b31; // "WLK1"
// 직전 AP(채널·BSSID 고정)로 먼저 이 횟수만큼, 그다음 같은 SSID의 아무 AP로 나머지를 해 본다.
static const uint8_t kPinnedAttempts = 2;
static const uint8_t kFastAttempts = 3;
// 한 번의 시도에 주는 시간. 채널을 아는 접속은 보통 1~2초(DHCP 포함)에 끝난다.
static const uint32_t kAttemptTimeoutMs = 4000;

enum Action {
    Idle = 0,     // 연결돼 있다
    Wait,         // 접속 시도가 진행 중이다
    JoinPinned,   // 직전 AP로 접속을 시작한다(채널·BSSID 고정)
    JoinAny,      // 같은 SSID의 아무 AP로 접속을 시작한다
    GiveUp,       // 직전 AP 재접속을 그만둔다 - 라이브러리 경로(스캔·재시작)로 넘긴다
    Recovered     // 다시 연결됐다
};

class Policy {
public:
    Policy() : down_(false), gave_up_(false), attempts_(0), down_since_(0), attempt_started_(0) {}

    // loop마다. connected = 지금 연결돼 있다, have_ap = 직전 AP 정보를 갖고 있다.
    Action tick(bool connected, bool have_ap, uint32_t now) {
        if (connected) {
            if (!down_) return Idle;
            down_ = false;
            return Recovered;
        }
        if (!down_) {
            down_ = true;
            gave_up_ = false;
            attempts_ = 0;
            down_since_ = now;
        }
        if (gave_up_) return Wait;
        if (!have_ap) {
            gave_up_ = true;
            return GiveUp;
        }
        if (attempts_ != 0 && static_cast<uint32_t>(now - attempt_started_) < kAttemptTimeoutMs) {
            return Wait;
        }
        if (attempts_ >= kFastAttempts) {
            gave_up_ = true;
            return GiveUp;
        }
        ++attempts_;
        attempt_started_ = now;
        return attempts_ <= kPinnedAttempts ? JoinPinned : JoinAny;
    }

    // 직전 AP 재접속이 진행 중이다 - 그동안 라이브러리의 스캔·재시작을 돌리지 않는다.
    bool recovering() const { return down_ && !gave_up_; }
    bool gaveUp() const { return down_ && gave_up_; }
    uint8_t attempts() const { return attempts_; }
    uint32_t downMs(uint32_t now) const { return static_cast<uint32_t>(now - down_since_); }

private:
    bool down_;
    bool gave_up_;
    uint8_t attempts_;
    uint32_t down_since_;
    uint32_t attempt_started_;
};

inline uint8_t checksum(const WifiLinkCarry &c) {
    return static_cast<uint8_t>(0x5Au ^ c.reason ^ static_cast<uint8_t>(c.rssi) ^ (c.tries << 3) ^
                                (c.down_ms & 0xFFu) ^ ((c.down_ms >> 8) & 0xFFu) ^
                                ((c.down_ms >> 16) & 0xFFu) ^ ((c.down_ms >> 24) & 0xFFu));
}

// 라이브러리 경로로 넘기기 직전에 - 재시작되면 다음 부팅이 이 기록을 서버에 올린다.
inline void store(WifiLinkCarry &c, uint8_t reason, int8_t rssi, uint8_t tries, uint32_t down_ms) {
    c.reason = reason;
    c.rssi = rssi;
    c.tries = tries;
    c.down_ms = down_ms;
    c.magic = kMagic;
    c.check = checksum(c);
}

inline void clear(WifiLinkCarry &c) {
    c.magic = 0;
    c.down_ms = 0;
    c.reason = 0;
    c.rssi = 0;
    c.tries = 0;
    c.check = 0;
}

// 재시작을 넘어온 기록이 온전한가. 부팅 때는 펌웨어가 스스로 재시작한 경우(ESP_RST_SW)에만
// 믿고, 전원 투입 뒤의 RTC 값은 지운다. 서버에 올린 뒤에 지운다 - Wi-Fi가 계속 안 붙어
// 재시작이 이어져도 처음 끊긴 사유가 남아 있게.
inline bool valid(const WifiLinkCarry &c) {
    return c.magic == kMagic && c.check == checksum(c);
}

} // namespace WifiLink

#endif
