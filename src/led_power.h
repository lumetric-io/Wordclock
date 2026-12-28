#pragma once

#include <stdint.h>

// Current budget for all LEDs of a product together, in mA at 5 V. A product
// sets LED_POWER_LIMIT_MA in its product_config.h; 0 means no limit. The logo
// products have none yet: their supply is not the 3 A charger, and with a bright
// logo they legitimately draw more than that.
#ifndef LED_POWER_LIMIT_MA
#define LED_POWER_LIMIT_MA 0
#endif

// Estimates, not measurements: 20 mA for one colour channel at full, and 1 mA
// for the driver chip of every LED on the strip, lit or not.
#ifndef LED_MA_PER_CHANNEL
#define LED_MA_PER_CHANNEL 20
#endif
#ifndef LED_IDLE_MA
#define LED_IDLE_MA 1
#endif

// channelSum: all channel bytes of the frame added up, as they go on the wire.
inline uint32_t ledEstimateMilliamps(uint32_t channelSum, uint32_t ledCount) {
  return channelSum * LED_MA_PER_CHANNEL / 255 + ledCount * LED_IDLE_MA;
}

// Factor (256 = unchanged) that brings a frame within limitMa. Every channel is
// multiplied by the same factor, so the colour stays and only the brightness
// gives.
inline uint16_t ledPowerScale(uint32_t channelSum, uint32_t ledCount, uint32_t limitMa) {
  if (limitMa == 0 || ledEstimateMilliamps(channelSum, ledCount) <= limitMa) return 256;
  const uint32_t idleMa = ledCount * LED_IDLE_MA;
  if (idleMa >= limitMa) return 0;
  const uint64_t budget = static_cast<uint64_t>(limitMa - idleMa) * 255 * 256;
  return static_cast<uint16_t>(budget / (static_cast<uint64_t>(channelSum) * LED_MA_PER_CHANNEL));
}

inline uint8_t ledApplyPowerScale(uint8_t value, uint16_t scale) {
  return static_cast<uint8_t>((static_cast<uint32_t>(value) * scale) >> 8);
}
