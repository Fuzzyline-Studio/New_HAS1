# 제단 블랙박스

제단(`HAS1_altar`, 본게임 LA · 훈련소 AA)이 태그·칩·크랭크·집계 요청·솔레노이드 흐름을
`libraries/HAS1BlackBox`의 flash 링에 남기고, 게임 밖에서 MQTT로 수집 PC
(`tools/windows-blackbox-logger`)에 올린다. 게임 HTTP(`has2wifi`), 워치독, OTA 절차,
파티션 표는 바꾸지 않는다. 라이브러리의 동작과 한계는
[라이브러리 README](../../libraries/HAS1BlackBox/README.md)를 따른다.

넣은 이유는 두 가지 사건이다. 2026-11-21 세션 1843에서 제단이 술래 태그 직후 PANIC으로
재부팅했는데 어느 줄에서 죽었는지 남지 않았고(부팅 배출이 칩을 집계 없이 내보냄), 세션
1847에서는 태그는 됐는데 집계가 안 나간 이유(칩 미감지 / 태그 이탈 / 클릭 누락)를 서버
로그만으로 가를 수 없었다.

## 설정

`library_and_pin.h`의 기본값. 정식 배포는 CI가 `secrets.h`에 broker URI와 암호를 쓴다.

| 매크로 | 기본값 | 뜻 |
|---|---|---|
| `HAS1_ALTAR_BLACKBOX_ENABLED` | `1` | `0`이면 기록/업로드 태스크를 만들지 않는다 |
| `HAS1_ALTAR_BLACKBOX_BROKER_URI` | `""` | 비어 있으면 flash에만 남긴다 |
| `HAS1_ALTAR_BLACKBOX_MQTT_USERNAME` | `""` | 비어 있으면 장치 STA MAC(대문자 12자리) |
| `HAS1_ALTAR_BLACKBOX_MQTT_PASSWORD` | `""` | 저장소에 커밋하지 않는다 |

브로커에는 제단마다 MAC 이름의 계정이 있어야 한다. 펌웨어 설정만으로는 계정이 생기지
않는다([RELEASE.md](../../docs/blackbox/RELEASE.md)). 수집기는 `HAS1_altar` 장치 토큰을
아는 버전이어야 한다(`protocol.py`).

파티션은 기존 `min_spiffs` 표(128 KiB `spiffs` + `coredump`)를 그대로 쓴다. `spiffs`에
파일이 있거나 모르는 내용이 있으면 지우지 않고 기록만 끈다(`bb_status` 5).

## 기록

값은 v[0..3]. 표의 흐름 기록은 `Recovery` 유형(7)이다. 라이브러리가 이 유형의 최근 8건을
RTC에도 복사하므로, 패닉·워치독 재부팅 직전 기록이 flash에 못 내려갔어도 다음 부팅에서
원래 부팅 ID·uptime으로 다시 기록된다(중복 가능, 전원 차단 시에는 보존되지 않는다).

| 텍스트 | 값 |
|---|---|
| `altar.tag.fetch` | 태그 조회(HTTP) 걸린 ms, 술래 여부, 제단 game_state가 activate인지 |
| `altar.tag.active` | 술래 태그 인정 시점. 그때 칩 대기(IR) 여부 |
| `altar.tag.left` | 태그 이탈로 게이트 내림. PN532 리더 정상 여부 |
| `altar.ir.chip` | 칩 감지(IR LOW). 그때 태그 유지 여부, 이미 칩 대기 중이었는지 |
| `altar.ir.clear` | IR가 HIGH로 복귀. 칩 대기 여부, 태그 유지 여부 |
| `altar.sw.click` | 크랭크 클릭(무시된 것 포함). 칩 대기, 태그 유지, setting 여부 |
| `altar.sw.release` | 스위치가 떼어짐. 칩 대기, 태그 유지 |
| `altar.count.begin` | `taken_chip +1` 전송 직전 |
| `altar.count.end` | 전송이 끝남. 걸린 ms, HTTP 결과(200 = 서버 반영, -1/-2/-100 = 서버가 못 받음 → 칩을 붙잡아 두고 재전송 뒤 배출, 그 외 = 결과 불명 → 재전송 안 함) |
| `altar.sw.held` | 못 올린 칩이 남아 있어 이 크랭크로는 솔레노이드를 열지 않음 |
| `altar.ledger.boot` | 부팅 때 장부(`chip_ledger.h`)에 넘어온 칩이 있음. 미전송 개수, 부팅 배출로 옮긴 개수, 태그 미확인 칩 여부, 리셋 사유 |
| `altar.ledger.orphan` | 부팅 배출로 내려간 태그 미확인 칩을 부팅 30초 안의 술래 태그로 인정. 미전송 개수 |
| `altar.ledger.resend` | 못 올린 칩 재전송. HTTP 결과, 남은 미전송 개수, 분류(0 전달 / 1 못 받음 / 2 불명), 1 = 부팅으로 넘어온 칩 / 0 = 붙잡아 둔 칩(전달 뒤 통전) |
| `altar.ledger.purge` | 미뤄 둔 부팅 배출 직전(서버 연결·재전송 시도 뒤). 남은 미전송 개수, 서버가 못 받은 횟수 |
| `altar.ledger.expired` | 자동 재전송 시한이 지남. 버린 넘어온 칩 개수, 1 = 넘어온 칩(60초) / 0 = 붙잡아 둔 칩(20초, 칩은 투입구에 남아 다음 크랭크가 새로 보냄) |
| `altar.ledger.cleared` | 게임을 벗어나 미전송 칩 기록을 버림. 버린 개수 |
| `altar.solenoid.on` | 통전 시작. 통전 길이 ms |
| `altar.solenoid.off` | 통전 끝 |
| `altar.taken.max` | 서버가 준 taken_chip, max_chip 변화 |
| `altar.rfid.reinit` | PN532 재초기화 예약 |
| `altar.rfid.recovered` | PN532 복구. 그동안 실패 횟수 |
| `ota.github.reboot` | github 지시로 OTA 전용 부팅으로 재시작. 그때 free heap, 최대 연속 블록, 이미 시도한 횟수 |
| `ota.github.skipped` | 이번 github 지시로 한도(3번)만큼 시도해서 다시 재부팅하지 않음. 시도 횟수 |
| `altar.wifi.lost` | Wi-Fi 끊김. 처음 끊긴 사유 코드(`wifi_err_reason_t`, 0 = 모름), 직전 RSSI, 직전 AP 채널 |
| `altar.wifi.rejoin` | 직전 AP 재접속 시도. 몇 번째, 1 = 같은 AP 고정 / 0 = 같은 SSID 아무 AP, 채널 |
| `altar.wifi.back` | 다시 연결됨. 끊겨 있던 ms, 시도 횟수, 0 = 직전 AP 재접속 / 1 = 라이브러리 스캔 |
| `altar.wifi.giveup` | 직전 AP 재접속을 그만두고 라이브러리 경로(스캔·재시작)로 넘김. 시도 횟수, 그때까지 ms |
| `altar.wifi.carry` | 직전 부팅이 Wi-Fi 때문에 재시작함. 사유 코드, 직전 RSSI, 끊겨 있던 ms, 시도 횟수 |
| `altar.led.forced` | 암전 프레임을 가드 없이 보냄(깨졌을 수 있음). 스트립 수, 기다린 ms |

그 밖의 기록:

| 유형 / 텍스트 | 값 |
|---|---|
| `Boot` `device.boot` | 리셋 사유, 펌웨어 버전, 파티션 버전 |
| `State` 상태 문자열 | v[0] = 0 game_state / 1 device_state 전환 |
| `Progress` `main.loop` | 60초 동안 loop가 가장 오래 멈춘 ms, loop 횟수 |
| `Health` `memory.main` | free heap, 최소 heap, 최대 연속 블록, loop 스택 여유 |
| `WifiSummary` `wifi` | Wi-Fi 상태, RSSI (`INT32_MIN` = 모름) |
| `WifiEvent` | 연결/끊김/IP (라이브러리 `BlackBoxWifi.h`) |
| `Crash` `prior.core…` | 직전 부팅의 패닉 PC·백트레이스 (라이브러리) |

플레이어 이름·UID·서버 응답 내용은 남기지 않는다.

### 읽는 법

- **정상 봉헌**: `tag.fetch` → `tag.active` / `ir.chip` (순서 무관) → `sw.click`(1,1,0) →
  `count.begin` → `count.end` → `solenoid.on` → `solenoid.off`.
- **집계 없이 열림**: `Boot device.boot` 바로 뒤의 `solenoid.on/off`는 부팅 배출이다.
  그 앞 부팅의 마지막 기록(RTC 재기록 포함)과 `prior.core`가 죽은 위치를 알려 준다.
- **태그는 됐는데 안 열림**: `sw.click`이 없으면 클릭이 안 들어온 것(스위치·폴링 누락),
  `sw.click`(0,…)이면 칩 미감지, `sw.click`(1,0,…)이면 클릭 순간 태그 이탈.
- **Wi-Fi 끊김**: `wifi.lost` → `wifi.rejoin`(1~3번) → `wifi.back`이면 재부팅 없이 복귀한 것.
  `wifi.giveup` 뒤 `Boot`가 오면 라이브러리가 재시작한 것이고 다음 부팅의 `wifi.carry`가 사유를 잇는다.
  같은 내용이 서버 콘솔 로그에 `key=<제단> col=crash_log`로 한 줄 남는다:
  `wifi_back_reason_<코드>_rssi_<dBm>_down_<ms>ms_tries_<n>_via_fast|scan`, 재시작했으면
  `wifi_restart_…_via_reboot`. 사유 200번대는 제단 쪽에서 AP를 놓친 것(200 비컨 유실,
  201 AP 못 찾음), 그 밖(2·4·8 등)은 AP가 끊은 것이다.
- `main.loop`의 최대 멈춤은 블로킹 HTTP와 2초 통전을 포함한다. 클릭은 loop 폴링이라
  이 멈춤 안에서 눌렸다 떼어지면 기록 자체가 없다.

## 게임에 주는 영향

- **업로드**: `game_state`를 아직 못 받았거나 `activate`인 동안, Wi-Fi가 끊긴 동안에는
  올리지 않는다. 게임이 끝나 `setting`/`ready`가 되면 밀린 기록을 올린다. 진행 중이던
  세션이 권한 회수 뒤 끝나는 데는 시간이 걸릴 수 있다.
- **LED**: flash 쓰기가 LED 전송 중간에 끼면 프레임이 깨질 수 있어 모든 `show()`가
  `NeoShow()`를 거친다. 가드를 못 잡으면 그 스트립은 보류되고 다음 loop에서 그 시점의 픽셀
  버퍼로 다시 보낸다(loop는 기다리지 않는다). 통전 직전 암전(`NeoSceneOff`)만 최대
  100 ms 기다리고, 그래도 못 잡으면 가드 없이 보낸다.
- **기록 호출**: `log()`는 대기 없는 큐 넣기다. flash 쓰기는 별도 태스크가 한다. 큐(32건)가
  차면 버리고 개수를 센다(`bb_dropped`).
- **OTA**: 블랙박스는 메모리를 약 30 KiB 상시 쓰고, GitHub TLS는 약 45 KiB(연속 17 KiB
  블록 2개)가 필요하다. 그래서 `device_state`가 `github`이 되면 제단은 표시를 남기고
  재부팅해 **BLE와 블랙박스를 켜지 않은 OTA 전용 부팅**에서 `ota.check()`를 돌린다.
  업데이트가 없거나 실패하면 한 번 더 재부팅해 정상으로 돌아온다(재부팅마다 2초 부팅 배출이
  돈다). 서버 상태가 `github`에 남아 있으면 정상 부팅이 다시 시도하되, 한 번의 지시로
  OTA 전용 부팅은 최대 3번이다(그 부팅이 패닉으로 죽는 경우 포함, `ota_boot_policy.h`).
  `github`을 벗어나면 횟수를 지운다. OTA 전용 부팅에서 서버 상태가 `github`이 아니면 바로
  정상 부팅으로 돌아가고, 어떤 경우에도 5분을 넘기면 타이머가 재부팅한다.
- 블랙박스 태스크는 워치독을 먹이지 않고, 블랙박스가 재부팅을 일으키지도 않는다.

용량은 1,920건이다. 한 게임에 흐름 기록 100~150건 + 분당 4~6건 정도라 몇 게임 분량이지만
추정치다. 가득 차면 오래된 것부터 덮어쓰고 `Lost`로 범위를 남긴다.

## 확인

텔넷 접속 첫 줄 `[diagnostics]` 끝에 블랙박스 상태가 붙는다: `bb_ready`(0/1),
`bb_status`(1 = 정상, 5 = 모르는 내용이 있어 손대지 않음), `bb_partition`(spiffs 바이트),
`bb_flash_errors`, `bb_uploaded`, `bb_upload_failures`, `bb_dropped`,
`bb_core_state`(1 이번 리셋의 코어덤프, 2 예전 것, 3 없음), `bb_core_pc`. 그 앞의
`heap`/`heap_block`은 free heap과 최대 연속 블록, `ota_boot`는 OTA 전용 부팅(1) 여부다.

호스트 테스트(`tests/run_solenoid_tests.py`, `tests/run_rfid_presence_tests.py`)는 실제
`sensor.ino` 함수를 가짜 하드웨어로 돌려, 기록 요청이 집계·통전 순서를 바꾸지 않는지와
무시된 클릭도 기록되는지를 본다. flash 타이밍, LED 실물, MQTT, 실제 전원 차단은 검증하지
않는다. 배포 뒤 대기 상태의 제단 한 대가 수집 PC SQLite에 저장되는지, `memory.main`의
heap 여유, LED 깨짐 여부를 먼저 확인한다.
