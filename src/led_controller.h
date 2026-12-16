#ifndef LED_CONTROLLER_H
#define LED_CONTROLLER_H

#ifndef PIO_UNIT_TESTING
#include <Adafruit_NeoPixel.h>
#endif
#include <stdint.h>
#include <vector>

// Export the function prototypes:
void earlyLedClear();  // Call as early as possible in setup() to prevent garbage LED flashes
/** Sets the current budget of this boot: lower after a brownout, back to normal after a power cycle. Call before the first lit frame. */
void initLedPowerLimit();
/** Logs a lowered current budget. Call once the log file is open. */
void logLedPowerLimit();
/** Current budget of this boot in mA, 0 = this product has none. */
uint16_t getLedPowerLimitMa();
/** How much of the set brightness the budget left of the last frame: 100 = not dimmed. */
uint8_t getLedPowerScalePercent();
/** Brownout resets since the power was last switched on. */
uint16_t getBrownoutCount();
void initLeds();
void showLeds(const std::vector<uint16_t> &ledIndices);
/** Redraws the last showLeds() frame while a colour or brightness fade is running. Call from the loop, between regular frames. */
void ledsTick();
void showLedsColor(const std::vector<uint16_t> &ledIndices,
                   uint8_t r, uint8_t g, uint8_t b, uint8_t w = 0);
/** Set only the given LED indices to (r,g,b,w) and show; does not clear the strip. Use for overlaying event blink on top of the clock. */
void setLedsColorOverlay(const std::vector<uint16_t> &ledIndices,
                         uint8_t r, uint8_t g, uint8_t b, uint8_t w = 0);
void showLedsWithBrightness(const std::vector<uint16_t> &ledIndices, 
                            const std::vector<uint8_t> &brightnessMultipliers);
void setLedsSuspended(bool suspended);
#if defined(PRODUCT_VARIANT_LOGO)
void setDiagLedOverride(const uint16_t* indices, uint8_t count, uint8_t r, uint8_t g, uint8_t b, uint8_t w);
void clearDiagLedOverride();
#endif

#ifdef PIO_UNIT_TESTING
const std::vector<uint16_t>& test_getLastShownLeds();
void test_clearLastShownLeds();
#endif

#endif // LED_CONTROLLER_H
