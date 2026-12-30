#pragma once
#include <IoTGloveLocation.h>
#include <string.h>

// Installed device IDs use these uppercase room prefixes (HAS3:<device ID>).
// Use the user-specified server room IDs independently of BLE device naming.
constexpr iotglove::BeaconMapEntry kBeaconMap[] = {
    {'B', "bamboo"},  // BI1/BI2, BR1/BR2, BD1/BD2, BE, BT
    {'L', "living"},    // LA (Living Altar)
    {'T', "toilet"},
    {'S', "sleeping"},
    {'U', "underground"},
    {'H', "hallway"},
};

// The living-room tag machine (LT) is louder than the hallway dongle in the
// middle of the hallway and held gloves there in "living" for minutes. The
// living room is still located by its other devices. Keep UT: without it the
// underground entrance is reported as hallway.
constexpr const char* kLocationIgnored[] = {"HAS3:LT"};

inline bool usedForLocation(const char* advertisement) {
  if (!iotglove::mappedRoom(advertisement, kBeaconMap,
                            sizeof(kBeaconMap) / sizeof(kBeaconMap[0]))) return false;
  for (const char* ignored : kLocationIgnored)
    if (strcmp(advertisement, ignored) == 0) return false;
  return true;
}
