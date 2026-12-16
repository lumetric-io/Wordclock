#pragma once

#if defined(PRODUCT_VARIANT_LOGO)

#include <Arduino.h>
#include <Preferences.h>

#include "grid_layout.h"

constexpr uint16_t LOGO_LED_STORAGE_COUNT = 52;

struct LogoLedColor {
  uint8_t r = 0;
  uint8_t g = 0;
  uint8_t b = 0;
};

class LogoLeds {
public:
  void begin();

  void setBrightness(uint8_t b);
  uint8_t getBrightness() const { return brightness; }

  bool setColor(uint16_t index, uint8_t r, uint8_t g, uint8_t b, bool persist = true);
  void setAll(uint8_t r, uint8_t g, uint8_t b);
  void flushColors();

  // Persistence is deferred like LedState: one write, 5 s after the last change.
  void flush();
  void loop();

  LogoLedColor getColor(uint16_t index) const;
  const LogoLedColor* getColors() const { return colors; }

private:
  void markDirty();

  LogoLedColor colors[LOGO_LED_STORAGE_COUNT];
  uint8_t brightness = 64;
  Preferences prefs;
  bool dirty = false;
  unsigned long lastChangeMs = 0;

  static const unsigned long AUTO_FLUSH_DELAY_MS = 5000;
};

extern LogoLeds logoLeds;

uint16_t getLogoStartIndex();
uint16_t getTotalStripLength();
uint16_t getLogoLedCount();

#endif
