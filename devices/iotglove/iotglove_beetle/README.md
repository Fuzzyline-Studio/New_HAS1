# Beetle ESP32-C3

The sketch folder and entry point remain `iotglove_beetle/iotglove_beetle.ino`.
File names follow the repository's device layout while each `.cpp` compiles
independently through explicit header declarations.

| File | Role |
| --- | --- |
| `iotglove_beetle.ino` | Versions, setup/loop, reset and watchdog coordination |
| `iotglove_beetle.h` | Shared module declarations and types |
| `library_and_pin.h` | Pins, UART speed and timeout constants |
| `ble_location.cpp`, `beacon_map.h` | BLE collection and room-prefix mappings |
| `serial_communication.cpp` | UART framing and command handling |
| `diagnostics.cpp` | Bounded typed diagnostic log queue |
| `ota.cpp`, `ota_record.h` | OTA worker and persistent request/result state |

This file organization preserves board pins, firmware/partition versions,
signing configuration and the `iotglove_beetle` release target.

UART RX6/TX5, reset request input GPIO1 with pull-down, 115200 8N1. The TTGO owns
the active HIGH reset pulse. Beetle must see LOW for 50 ms after boot to arm; a
HIGH of at least 20 ms latches a request. After OTA is idle, the loop stops feeding
its own task-watchdog user and sets a 1 s panic timeout. The loop keeps yielding.
The core 3.3.11 C3 configuration enables panic reboot; verify a physical reboot
on the installed board as part of the first USB validation.

The user-confirmed schematic on 2026-09-17 connects TTGO GPIO12 (GPIO33 from
TTGO firmware v24; the Beetle input is unchanged) to Beetle symbol
physical pin 4, labelled GPIO1. The previously installed v1 image monitored
GPIO3; its UART worked after battery power was connected, but reset pulses did
not change the boot ID. The GPIO1 correction was subsequently installed by USB.
A fresh baseline followed by the TTGO reset pulse produced a different boot ID
and a matching post-pulse PING/HELLO response, confirming reboot and UART recovery.
That image's UART protocol did not expose the hardware reset cause, so the test did not
directly read back a WDT reset reason. See [validation evidence](../docs/VALIDATION.md).

That hardware verification used the earlier v1 image. The new optional `LOG`
frames report `esp_reset_reason()` at boot and after each PING, plus reset-latch
and OTA phases. A compatible TTGO can show them through its USB/Telnet console
without opening the Beetle enclosure. The boot snapshot is deduplicated by boot
ID; other event sequences are checked independently. The first v1-to-new-image
OTA cannot expose v1's internal phases, but the new boot can report its cause.
The queue holds eight typed records, emits at most two per loop, and drops excess
diagnostics without changing heartbeat or OTA completion handling. No arbitrary
library logs, Wi-Fi credentials, keys, or HTTP contents cross UART. The exact
schema is documented in [IoTGloveProtocol](../../../libraries/IoTGloveProtocol/README.md).

BLE scanning is disabled until a valid MODE command. It stops after 6 s without a
valid TTGO command. The native NimBLE GAP callback streams only mapped `HAS3:`
names into a 24-entry queue. There is no dynamic BLEScan address-result map.
Scanning is passive with a 100 ms interval/window and accepts complete local
names only. Location evaluation follows the reference every 200 ms: up to 96
samples in a 1.5 s window, at least two samples per device, median followed by
EMA (0.5 previous + 0.5 median), and the average of each room's two strongest
devices (or its only device). A candidate must lead by 5 dB for 1.2 s; initial
selection also waits 1.2 s. The stable room is retained through short gaps and
becomes unknown after 5 s without a valid HAS3 observation. Recovery from
unknown is immediate once a room has enough samples. There is no -92 dBm cutoff.
Heartbeats and invalid location reports continue during outages.

`beacon_map.h` maps the uppercase initial of `HAS3:<device ID>` to the server room:
`B` → `bamboo`, `L` → `living`, `T` → `toilet`, `S` → `sleeping`,
`U` → `underground`, and `H` → `hallway`. Bamboo devices are `BI1`, `BI2`,
`BR1`, `BR2`, `BD1`, `BD2`, `BE`, and `BT`; `LA` is the Living Altar.
Device IDs must contain 2–18 ASCII letters, digits, underscores, or hyphens.
The one-letter room initial alone is not a device ID. Each full device ID retains
its own RSSI history and expiry, including devices sharing a room prefix.
Unknown prefixes and malformed IDs are ignored. `LT` (the living-room tag machine)
is also ignored for location because it is louder than the hallway dongle in the
middle of the hallway; `UT` stays because the underground entrance depends on it.

Naming validation follows the reference
[`updated_IoTglove` protocol at e1c7707](https://github.com/Fuzzyline-HAS2/updated_IoTglove/blob/e1c7707a7e02fba6f04c29725985db357f9255cc/location_protocol.h).
Room scoring and stabilization follow
[`wifi_location/beetle_ble.ino` at the same commit](https://github.com/Fuzzyline-HAS2/updated_IoTglove/blob/e1c7707a7e02fba6f04c29725985db357f9255cc/wifi_location/beetle_ble.ino).
As in that repository, Beetle resolves the room and TTGO forwards it; TTGO does
not classify raw BLE readings. This installation keeps its six canonical Origin
server room names and the existing `IG1|LOC` framing with RSSI, age, and validity.
The existing wire RSSI range remains -127..0 dBm; readings outside it are
rejected instead of using the reference's -127..20 dBm clamp.
Changed rooms are reported immediately and repeated every second. The age is
since the latest accepted HAS3 observation, matching the reference's global
five-second loss timeout while it retains a stable room. TTGO still validates
freshness and clears the server field with an empty string when invalid; the
reference instead mutes proximity vibration on `ROOM:unknown` without clearing
its server location. OTA, heartbeat and game-state controls stay on the existing
IoTGlove protocol.

OTA uses the patched `first_store` HAS2_Wifi
`TrySetupFixed("badland", "badland_shoot")` API in a worker. The `badland` theme
selects the existing server; `badland_shoot` is the only Wi-Fi target. Its existing
credentials remain inside first_store. A failed connection returns false without
trying saved or alternate APs, scanning candidates, or rebooting. Each request
uses the existing connection timeout and OTA deadline.
No `Setup()`/`Loop()` restart-on-Wi-Fi-failure path runs. The stock repository
build scripts stage that patch. A normal unsigned build has OTA disabled; copy
`secrets.h.example` to ignored `secrets.h` and supply the real deployment key for
signed OTA. The key is never sent over UART.

Firmware-only OTA requires the USB-installed partition layout to stay unchanged.
Partition OTA is intentionally disabled for this first version. The stored request
ID, source boot ID, source firmware, and requested target distinguish an applied
update from a failed/interrupted one.

`IG1|OTA|<requestId>|check\n` retains the fixed latest-release tag and SecureOTA
flow. `IG1|OTA|<requestId>|version|<N>\n` selects the immutable
`iotglove_beetle-v<N>` archive; N is canonical decimal 1 through 2147483647.
The shared pinned-release client verifies signed metadata for this board, exact
firmware, partition version, and image signature. A lower target version is an
explicit rollback. A same-version target skips only after metadata validation.
The current USB-installed partition version must match; no partition rewrite is
performed. Missing archives, bad metadata/signatures, and mismatched partitions
produce `failed` and stop the two-board update sequence.

For a pinned update, `updated` is reported only after a different boot ID is
running the exact requested version, which must differ from the source firmware.
The latest-release command retains its version-change completion rule. NVS keeps
the full request/result, so PING and identical request retries replay the result.
Reusing an ID with a different target is rejected. Older NVS records contain no
target/boot evidence: their IDs migrate as `failed`, requiring a fresh request ID.

Scanning pauses during OTA, the UART/main loop remains responsive, and reset-line
requests are deferred until flash work ends. A worker stuck over 180 s stops the
loop watchdog feed and triggers recovery within its 30 s timeout. BLE discovery
stuck over 8 s does the same. A watchdog reboot cannot guarantee recovery from a
hardware power fault. TTGO v24 moved the request line from the GPIO12 boot strap
to GPIO33; the Beetle pull-down on GPIO1 keeps the line LOW while the TTGO boots.

Host regression tests cover the real UART parser, location tracker, reset latch,
and NVS OTA recovery policy (upgrade/rollback, wrong target, same boot, partition
mismatch, duplicate request, and legacy migration). Real BLE RF, GPIO pulses,
watchdog panics, signed OTA, and NVS power-loss
behavior still require the two physical boards.
