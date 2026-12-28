#pragma once

#include <stdint.h>

// Finds the current this clock's charger and cable can really deliver.
//
// LED_POWER_LIMIT_MA assumes a supply that holds 5 V. A 50x50 on a 3 m USB-C
// cable does not have that: it browned out on light colours at half brightness,
// while the same charger with a 0.5 m cable was fine (M-17). A limit low enough
// for that cable would dim every clock, so instead each brownout reset lowers
// the limit of this one clock by a tenth. Switching the power off and on
// restores the product's limit, because that is when a cable gets replaced.

// Lowest limit the guard goes to: below this the face is hardly readable, and a
// supply that cannot deliver it is not helped by dimming any further.
#ifndef LED_POWER_FLOOR_MA
#define LED_POWER_FLOOR_MA 400
#endif

enum class LedPowerBoot { PowerOn, Brownout, Other };

// Limit for this boot. productMa: LED_POWER_LIMIT_MA, 0 = product has no limit.
// storedMa: what an earlier brownout left behind, 0 = nothing.
inline uint16_t ledPowerLimitForBoot(uint16_t productMa, uint16_t storedMa, LedPowerBoot boot) {
  if (productMa <= LED_POWER_FLOOR_MA) return productMa;
  if (boot == LedPowerBoot::PowerOn) return productMa;
  uint16_t limit = productMa;
  if (storedMa >= LED_POWER_FLOOR_MA && storedMa < productMa) limit = storedMa;
  if (boot == LedPowerBoot::Brownout) {
    limit = static_cast<uint16_t>(static_cast<uint32_t>(limit) * 9 / 10);
    if (limit < LED_POWER_FLOOR_MA) limit = LED_POWER_FLOOR_MA;
  }
  return limit;
}

// Brownout resets since the power was last switched on. The heartbeat carries
// it: resetReason only shows the latest restart, so ten brownouts between two
// beats look like one, and a clock that keeps resetting at the floor looks like
// one that settled there.
inline uint16_t ledBrownoutCountForBoot(uint16_t storedCount, LedPowerBoot boot) {
  if (boot == LedPowerBoot::PowerOn) return 0;
  if (boot == LedPowerBoot::Brownout && storedCount < UINT16_MAX) return storedCount + 1;
  return storedCount;
}
