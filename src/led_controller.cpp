#include "led_controller.h"
#include "config.h"
#include "grid_layout.h"
#include "led_state.h"
#include "log.h"
#include "night_mode.h"
#if defined(PRODUCT_VARIANT_LOGO)
#include "logo_leds.h"
#endif

#include "led_fade.h"
#include "led_power.h"
#include "led_power_guard.h"
#include "led_segments.h"
#ifndef PIO_UNIT_TESTING
#include <Preferences.h>
#include <esp_system.h>
#endif
#include <vector>

#if defined(PRODUCT_VARIANT_LOGO) && defined(LOGO_DATA_PIN)
#define LOGO_HAS_DEDICATED_PIN 1
#else
#define LOGO_HAS_DEDICATED_PIN 0
#endif

// Optional second clock data line. A product opts in by defining BOTH
// CLOCK_DATA_PIN_2 and CLOCK_SEGMENT_SPLIT in its product_config.h; without
// them the clock is driven as a single segment exactly as before.
#if defined(CLOCK_DATA_PIN_2) && defined(CLOCK_SEGMENT_SPLIT)
#define CLOCK_HAS_SPLIT 1
#else
#define CLOCK_HAS_SPLIT 0
#endif

#ifndef PIO_UNIT_TESTING

// ---------------------------------------------------------------------------
// Physical output layer
//
// Upstream code addresses the clock with *logical* LED indices
// (0..getActiveLedCountTotal()-1) and the logo with its own 0-based indices.
// A product maps those logical buffers onto one or more physical data lines
// (GPIOs). buildSegments() turns the product/grid config into a table of
// {pin, source, logicalStart, length}; each entry is driven by its own
// Adafruit_NeoPixel instance. Writing a logical index routes to whichever
// segment carries it. Single-strip and logo products produce a one- or
// two-entry table, so their on-wire behaviour is unchanged.
// ---------------------------------------------------------------------------

static const uint8_t LED_MAX_SEGMENTS = 4;
static Adafruit_NeoPixel g_strips[LED_MAX_SEGMENTS];
static LedSegment g_segments[LED_MAX_SEGMENTS];
static uint8_t g_segmentCount = 0;

// Reconfigure the hardware only when the LED counts actually change.
static bool g_segmentsReady = false;
static uint16_t g_cfgClockTotal = 0xFFFF;
static uint16_t g_cfgLogoCount = 0xFFFF;

static bool g_ledsSuspended = false;

// Current budget of this boot, see led_power_guard.h.
static uint16_t g_powerLimitMa = LED_POWER_LIMIT_MA;
static uint16_t g_brownoutCount = 0;
static uint16_t g_powerScale = 256;  // what limitPower() did to the last frame, 256 = nothing

// What showLeds() last drew, so ledsTick() can redraw it while a fade runs.
static std::vector<uint16_t> g_lastIndices;
static unsigned long g_lastShowMs = 0;
static LedFade g_clockFade;  // r, g, b, w of the clock, brightness applied
#if defined(PRODUCT_VARIANT_LOGO)
static LedFade g_logoFade;   // r, g, b per logo LED, brightness applied
#endif

#if defined(PRODUCT_VARIANT_LOGO)
static const uint8_t DIAG_MAX = 4;
static uint16_t g_diagIndices[DIAG_MAX] = {};
static uint8_t g_diagCount = 0;
static uint8_t g_diagR = 0, g_diagG = 0, g_diagB = 0, g_diagW = 0;
#endif

// --- segment plumbing ------------------------------------------------------

static void configureStripsFromSegments() {
  for (uint8_t s = 0; s < g_segmentCount; ++s) {
    Adafruit_NeoPixel& strip = g_strips[s];
    strip.updateType(NEO_GRBW + NEO_KHZ800);
    strip.setPin(g_segments[s].pin);
    // Keep the strip functional even if the layout is missing (length 0).
    strip.updateLength(g_segments[s].length == 0 ? 1 : g_segments[s].length);
    strip.begin();
    strip.clear();
    strip.show();
  }
}

static void ensureSegments() {
  uint16_t clockTotal = getActiveLedCountTotal();
#if defined(PRODUCT_VARIANT_LOGO)
  uint16_t logoCount = getLogoLedCount();
#else
  uint16_t logoCount = 0;
#endif

  if (g_segmentsReady && clockTotal == g_cfgClockTotal &&
      logoCount == g_cfgLogoCount) {
    return;
  }
  g_cfgClockTotal = clockTotal;
  g_cfgLogoCount = logoCount;

  LedSegmentConfig cfg;
  cfg.clockPin = DATA_PIN;
#if CLOCK_HAS_SPLIT
  cfg.clockPin2 = CLOCK_DATA_PIN_2;
  cfg.clockSplit = CLOCK_SEGMENT_SPLIT;
#endif
  cfg.clockTotal = clockTotal;
#if defined(PRODUCT_VARIANT_LOGO)
  cfg.hasLogo = true;
  cfg.logoCount = logoCount;
#if LOGO_HAS_DEDICATED_PIN
  cfg.logoDedicated = true;
  cfg.logoPin = LOGO_DATA_PIN;
#endif
#endif

  std::vector<LedSegment> segs = buildSegments(cfg);
  g_segmentCount = 0;
  for (size_t i = 0; i < segs.size() && g_segmentCount < LED_MAX_SEGMENTS; ++i) {
    g_segments[g_segmentCount++] = segs[i];
  }
  configureStripsFromSegments();
  g_segmentsReady = true;
}

// Route a logical CLOCK index to the strip that carries it (no-op if unmapped).
static inline void clockSetPixel(uint16_t logicalIdx, uint32_t color) {
  for (uint8_t s = 0; s < g_segmentCount; ++s) {
    const LedSegment& seg = g_segments[s];
    if (seg.source == LedBuffer::CLOCK && logicalIdx >= seg.logicalStart &&
        static_cast<uint16_t>(logicalIdx - seg.logicalStart) < seg.length) {
      g_strips[s].setPixelColor(
          static_cast<uint16_t>(logicalIdx - seg.logicalStart), color);
      return;
    }
  }
}

static void clearClockStrips() {
  for (uint8_t s = 0; s < g_segmentCount; ++s) {
    if (g_segments[s].source == LedBuffer::CLOCK) g_strips[s].clear();
  }
}

// Brightness is applied to the colours here and the strips always run unscaled,
// so the buffers hold exactly what goes on the wire and can be added up.
static uint8_t applyBrightness(uint8_t value, uint8_t brightness) {
#if defined(PRODUCT_VARIANT_LOGO)
  return static_cast<uint8_t>((static_cast<uint16_t>(value) * brightness) / 255);
#else
  // The rounding of Adafruit_NeoPixel::setBrightness(), which did this before.
  return static_cast<uint8_t>((static_cast<uint32_t>(value) * (brightness + 1u)) >> 8);
#endif
}

// Scale the whole frame, clock and logo together, down to the product's current
// budget. No-op for products without one.
static void limitPower() {
#if LED_POWER_LIMIT_MA > 0
  uint32_t sum = 0;
  uint32_t ledCount = 0;
  for (uint8_t s = 0; s < g_segmentCount; ++s) {
    const uint8_t* px = g_strips[s].getPixels();
    const uint32_t bytes = static_cast<uint32_t>(g_strips[s].numPixels()) * 4;
    for (uint32_t i = 0; px && i < bytes; ++i) sum += px[i];
    ledCount += g_strips[s].numPixels();
  }
  const uint16_t scale = ledPowerScale(sum, ledCount, g_powerLimitMa);
  g_powerScale = scale;
  if (scale >= 256) return;
  for (uint8_t s = 0; s < g_segmentCount; ++s) {
    uint8_t* px = g_strips[s].getPixels();
    const uint32_t bytes = static_cast<uint32_t>(g_strips[s].numPixels()) * 4;
    for (uint32_t i = 0; px && i < bytes; ++i) px[i] = ledApplyPowerScale(px[i], scale);
  }
#endif
}

// The only way a lit frame reaches the strips, so nothing bypasses the limit.
static void finalizeAndShow() {
  limitPower();
  for (uint8_t s = 0; s < g_segmentCount; ++s) {
    g_strips[s].show();
  }
  g_lastShowMs = millis();
}

static void showSuspended() {
  g_clockFade.toBlack();
#if defined(PRODUCT_VARIANT_LOGO)
  g_logoFade.toBlack();
#endif
  for (uint8_t s = 0; s < g_segmentCount; ++s) {
    g_strips[s].clear();
    g_strips[s].show();
  }
}

#if defined(PRODUCT_VARIANT_LOGO)
// Route a logo index to the dedicated logo segment, or — when the logo shares
// the clock chain — to the tail of the clock buffer.
static inline void logoSetPixel(uint16_t logoIdx, uint32_t color) {
  for (uint8_t s = 0; s < g_segmentCount; ++s) {
    if (g_segments[s].source == LedBuffer::LOGO) {
      if (logoIdx < g_segments[s].length) {
        g_strips[s].setPixelColor(logoIdx, color);
      }
      return;
    }
  }
  // No dedicated logo segment: logo is appended to the clock chain.
  clockSetPixel(static_cast<uint16_t>(getActiveLedCountTotal() + logoIdx), color);
}

static void renderLogoLeds() {
  const LogoLedColor* colors = logoLeds.getColors();
  uint8_t logoBrightness = nightMode.applyToBrightness(logoLeds.getBrightness());
  uint16_t count = getLogoLedCount();
  std::vector<uint8_t> target;
  target.reserve(static_cast<size_t>(count) * 3);
  for (uint16_t i = 0; i < count; ++i) {
    target.push_back(applyBrightness(colors[i].r, logoBrightness));
    target.push_back(applyBrightness(colors[i].g, logoBrightness));
    target.push_back(applyBrightness(colors[i].b, logoBrightness));
  }
  g_logoFade.setTarget(target, millis());
  for (uint16_t i = 0; i < count; ++i) {
    const size_t base = static_cast<size_t>(i) * 3;
    logoSetPixel(i, Adafruit_NeoPixel::Color(g_logoFade.at(base), g_logoFade.at(base + 1),
                                             g_logoFade.at(base + 2), 0));
  }
}

static void applyDiagOverride() {
  for (uint8_t i = 0; i < g_diagCount; ++i) {
    clockSetPixel(g_diagIndices[i],
                  Adafruit_NeoPixel::Color(g_diagR, g_diagG, g_diagB, g_diagW));
  }
}

void setDiagLedOverride(const uint16_t* indices, uint8_t count, uint8_t r,
                        uint8_t g, uint8_t b, uint8_t w) {
  g_diagCount = count < DIAG_MAX ? count : DIAG_MAX;
  for (uint8_t i = 0; i < g_diagCount; ++i) g_diagIndices[i] = indices[i];
  g_diagR = r; g_diagG = g; g_diagB = b; g_diagW = w;
  if (g_diagCount > 0) {
    for (uint8_t i = 0; i < g_diagCount; ++i) {
      clockSetPixel(g_diagIndices[i], Adafruit_NeoPixel::Color(r, g, b, w));
    }
    finalizeAndShow();
  }
}

void clearDiagLedOverride() {
  if (g_diagCount > 0) {
    for (uint8_t i = 0; i < g_diagCount; ++i) {
      clockSetPixel(g_diagIndices[i], 0);
    }
    finalizeAndShow();
  }
  g_diagCount = 0;
}
#endif  // PRODUCT_VARIANT_LOGO

#else   // PIO_UNIT_TESTING
static std::vector<uint16_t> lastShown;
#endif  // PIO_UNIT_TESTING


// Clear LEDs as early as possible during boot to prevent garbage flashes.
// The grid layout isn't loaded yet, so use a safe maximum length and clear
// every data line this product may drive; ensureSegments() reconfigures the
// real lengths later.
void earlyLedClear() {
#ifndef PIO_UNIT_TESTING
  static const uint16_t EARLY_CLEAR_LED_COUNT = 600;

  uint8_t pins[LED_MAX_SEGMENTS];
  uint8_t pinCount = 0;
  pins[pinCount++] = DATA_PIN;
#if CLOCK_HAS_SPLIT
  pins[pinCount++] = CLOCK_DATA_PIN_2;
#endif
#if defined(PRODUCT_VARIANT_LOGO) && LOGO_HAS_DEDICATED_PIN
  pins[pinCount++] = LOGO_DATA_PIN;
#endif

  for (uint8_t i = 0; i < pinCount; ++i) {
    g_strips[i].updateType(NEO_GRBW + NEO_KHZ800);
    g_strips[i].setPin(pins[i]);
    g_strips[i].updateLength(EARLY_CLEAR_LED_COUNT);
    g_strips[i].begin();
    g_strips[i].clear();
    g_strips[i].show();
  }

  // Force ensureSegments() to reconfigure with the real layout next call.
  g_segmentsReady = false;
  g_cfgClockTotal = 0xFFFF;
  g_cfgLogoCount = 0xFFFF;
#endif
}

#ifndef PIO_UNIT_TESTING
// Writes only on a change, so an ordinary restart costs no flash write.
static void storeUShort(Preferences& prefs, const char* key, uint16_t stored, uint16_t value) {
  if (value == stored) return;
  if (value) prefs.putUShort(key, value);
  else prefs.remove(key);
}
#endif

void initLedPowerLimit() {
#ifndef PIO_UNIT_TESTING
  const esp_reset_reason_t reason = esp_reset_reason();
  const LedPowerBoot boot = reason == ESP_RST_POWERON    ? LedPowerBoot::PowerOn
                            : reason == ESP_RST_BROWNOUT ? LedPowerBoot::Brownout
                                                         : LedPowerBoot::Other;
  Preferences prefs;
  prefs.begin("wc_power", false);
  const uint16_t storedLimit = prefs.getUShort("limit_ma", 0);
  const uint16_t storedCount = prefs.getUShort("brownouts", 0);
  g_powerLimitMa = ledPowerLimitForBoot(LED_POWER_LIMIT_MA, storedLimit, boot);
  g_brownoutCount = ledBrownoutCountForBoot(storedCount, boot);
  storeUShort(prefs, "limit_ma", storedLimit, g_powerLimitMa < LED_POWER_LIMIT_MA ? g_powerLimitMa : 0);
  storeUShort(prefs, "brownouts", storedCount, g_brownoutCount);
  prefs.end();
#endif
}

uint16_t getLedPowerLimitMa() {
#ifndef PIO_UNIT_TESTING
  return g_powerLimitMa;
#else
  return LED_POWER_LIMIT_MA;
#endif
}

uint8_t getLedPowerScalePercent() {
#ifndef PIO_UNIT_TESTING
  return static_cast<uint8_t>(static_cast<uint32_t>(g_powerScale) * 100 / 256);
#else
  return 100;
#endif
}

uint16_t getBrownoutCount() {
#ifndef PIO_UNIT_TESTING
  return g_brownoutCount;
#else
  return 0;
#endif
}

void logLedPowerLimit() {
#if !defined(PIO_UNIT_TESTING) && LED_POWER_LIMIT_MA > 0
  if (g_powerLimitMa >= LED_POWER_LIMIT_MA) return;
  logWarn(String("LEDs limited to ") + g_powerLimitMa + " mA instead of " + LED_POWER_LIMIT_MA +
          " mA after a brownout: use a shorter or thicker USB cable, then switch the power off and on");
#endif
}

void initLeds() {
#ifndef PIO_UNIT_TESTING
  ensureSegments();
  for (uint8_t s = 0; s < g_segmentCount; ++s) {
    g_strips[s].clear();
    g_strips[s].show();
  }
#else
  lastShown.clear();
#endif
}

void setLedsSuspended(bool suspended) {
#ifndef PIO_UNIT_TESTING
  g_ledsSuspended = suspended;
  if (g_ledsSuspended) {
    ensureSegments();
    showSuspended();
  }
#else
  (void)suspended;
#endif
}

#ifndef PIO_UNIT_TESTING
static void renderClock() {
  ensureSegments();
  if (g_ledsSuspended) {
    showSuspended();
    return;
  }
  clearClockStrips();
  if (g_lastIndices.empty()) {
    // Off at once; whatever lights up next fades in from black.
    g_clockFade.toBlack();
  } else {
    const uint8_t brightness = nightMode.applyToBrightness(ledState.getBrightness());
    uint8_t r, g, b, w;
    ledState.getRGBW(r, g, b, w);
    g_clockFade.setTarget({applyBrightness(r, brightness), applyBrightness(g, brightness),
                           applyBrightness(b, brightness), applyBrightness(w, brightness)},
                          millis());
    const uint32_t color = Adafruit_NeoPixel::Color(g_clockFade.at(0), g_clockFade.at(1),
                                                    g_clockFade.at(2), g_clockFade.at(3));
    for (uint16_t idx : g_lastIndices) clockSetPixel(idx, color);
  }
#if defined(PRODUCT_VARIANT_LOGO)
  renderLogoLeds();
  applyDiagOverride();
#endif
  finalizeAndShow();
}
#endif

void showLeds(const std::vector<uint16_t> &ledIndices) {
#ifndef PIO_UNIT_TESTING
  g_lastIndices = ledIndices;
  renderClock();
#else
  lastShown = ledIndices;
#endif
}

void ledsTick() {
#ifndef PIO_UNIT_TESTING
  bool fading = g_clockFade.active();
#if defined(PRODUCT_VARIANT_LOGO)
  fading = fading || g_logoFade.active();
#endif
  if (g_ledsSuspended || !fading || millis() - g_lastShowMs < LedFade::STEP_MS) return;
  renderClock();
#endif
}

void showLedsColor(const std::vector<uint16_t> &ledIndices,
                   uint8_t r, uint8_t g, uint8_t b, uint8_t w) {
#ifndef PIO_UNIT_TESTING
  ensureSegments();
  if (g_ledsSuspended) {
    showSuspended();
    return;
  }
  clearClockStrips();
  uint8_t brightness = nightMode.applyToBrightness(ledState.getBrightness());
  for (uint16_t idx : ledIndices) {
    clockSetPixel(idx, Adafruit_NeoPixel::Color(applyBrightness(r, brightness),
                                                applyBrightness(g, brightness),
                                                applyBrightness(b, brightness),
                                                applyBrightness(w, brightness)));
  }
#if defined(PRODUCT_VARIANT_LOGO)
  renderLogoLeds();
  applyDiagOverride();
#endif
  finalizeAndShow();
#else
  (void)ledIndices;
  (void)r;
  (void)g;
  (void)b;
  (void)w;
#endif
}

void setLedsColorOverlay(const std::vector<uint16_t> &ledIndices,
                         uint8_t r, uint8_t g, uint8_t b, uint8_t w) {
#ifndef PIO_UNIT_TESTING
  ensureSegments();
  if (g_ledsSuspended) {
    return;
  }
  uint8_t brightness = nightMode.applyToBrightness(ledState.getBrightness());
  for (uint16_t idx : ledIndices) {
    clockSetPixel(idx, Adafruit_NeoPixel::Color(applyBrightness(r, brightness),
                                                applyBrightness(g, brightness),
                                                applyBrightness(b, brightness),
                                                applyBrightness(w, brightness)));
  }
  finalizeAndShow();
#else
  (void)ledIndices;
  (void)r;
  (void)g;
  (void)b;
  (void)w;
#endif
}

void showLedsWithBrightness(const std::vector<uint16_t> &ledIndices,
                            const std::vector<uint8_t> &brightnessMultipliers) {
#ifndef PIO_UNIT_TESTING
  ensureSegments();
  if (g_ledsSuspended) {
    showSuspended();
    return;
  }
  clearClockStrips();
  uint8_t r, g, b, w;
  ledState.getRGBW(r, g, b, w);
  uint8_t brightness = nightMode.applyToBrightness(ledState.getBrightness());
  for (size_t i = 0; i < ledIndices.size() && i < brightnessMultipliers.size(); ++i) {
    uint16_t idx = ledIndices[i];
    uint8_t multiplier = brightnessMultipliers[i];
    uint8_t finalR = (r * multiplier) / 255;
    uint8_t finalG = (g * multiplier) / 255;
    uint8_t finalB = (b * multiplier) / 255;
    uint8_t finalW = (w * multiplier) / 255;
    clockSetPixel(idx,
                  Adafruit_NeoPixel::Color(applyBrightness(finalR, brightness),
                                           applyBrightness(finalG, brightness),
                                           applyBrightness(finalB, brightness),
                                           applyBrightness(finalW, brightness)));
  }
#if defined(PRODUCT_VARIANT_LOGO)
  renderLogoLeds();
  applyDiagOverride();
#endif
  finalizeAndShow();
#else
  lastShown = ledIndices;
#endif
}

#ifdef PIO_UNIT_TESTING
const std::vector<uint16_t>& test_getLastShownLeds() {
  return lastShown;
}

void test_clearLastShownLeds() {
  lastShown.clear();
}
#endif
