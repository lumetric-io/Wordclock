#pragma once
#include <Preferences.h>

#include "log.h"

enum class WordAnimationMode : uint8_t { Classic = 0 };

// Sell mode: the fixed time the face shows in a showroom. Lives next to
// isSellMode() because the render override (clock_display.cpp) and the
// /setSellMode endpoint (web_routes.h) both hardcoded it and drifted apart
// from the UI label. Change it here; the UI strings in data/i18n/*.json are
// the one copy that can't read it.
// 08:43 renders "tien over half negen" (:40 step) plus three minute LEDs.
static const int SELL_MODE_HOUR = 8;
static const int SELL_MODE_MINUTE = 43;

class DisplaySettings {
public:
  void begin() {
    prefs_.begin("wc_display", false);  // Note: renamed namespace for safety
    hetIsDurationSec_ = prefs_.getUShort("his_sec", 360); // default ALWAYS (360s)
    if (hetIsDurationSec_ > 360) hetIsDurationSec_ = 360;
    // Sell mode never survives a start, whatever caused the start. A clock
    // once went to a customer with it still on, and then says 08:43 all day.
    // So it is kept in RAM only. Firmware up to 26.12.20 stored it under
    // "sell_on": the key is removed, which cures a clock that was shipped that
    // way at its first start on this firmware, and leaves nothing to switch
    // on again for an older firmware that might be installed later.
    sellMode_ = false;
    bool sellWasStored = false;
    if (prefs_.isKey("sell_on")) {
      sellWasStored = prefs_.getBool("sell_on", false);
      prefs_.remove("sell_on");
    }
    animateWords_ = prefs_.getBool("anim_on", false); // default OFF unless enabled via UI
    animationMode_ = WordAnimationMode::Classic; // Only Classic mode available

    autoUpdate_ = prefs_.getBool("auto_upd", true);

    // Legacy NVS hygiene: older firmwares persisted a runtime grid_id under
    // this namespace. The grid is now compile-time only (one variant per
    // product, see grid_layout.cpp::GRID_VARIANTS), so the key is dead and
    // removed if present. Safe to call when the key doesn't exist.
    if (prefs_.isKey("grid_id")) {
      prefs_.remove("grid_id");
    }
    prefs_.end();
    if (sellWasStored) {
      logInfo("🛒 Sell time was still on when the clock started; switched off");
    }

    // Update channel: persisted user choice wins. On first boot (no
    // stored value yet) derive the default from FIRMWARE_VERSION rather
    // than hardcoding "stable" — otherwise a freshly-flashed early/develop
    // firmware would immediately auto-OTA back to stable on first WiFi
    // connect (isVersionNewer treats "26.5.10" as newer than
    // "26.5.10-rc.3" because the suffix differs). The user can still
    // change the channel via the admin UI; once stored, that choice
    // survives reboots and any future re-flash leaves it untouched.
    prefs_.begin("wc_display", true);
    hasStoredUpdateChannel_ = prefs_.isKey("upd_ch");
    const String buildChannel = detectBuildChannel();
    String ch = hasStoredUpdateChannel_
                  ? prefs_.getString("upd_ch", buildChannel)
                  : buildChannel;
    channelSwitchPending_ = prefs_.getBool("upd_sw", false);
    prefs_.end();
    ch.toLowerCase();
    if (ch != "stable" && ch != "early" && ch != "develop") ch = "stable";
    updateChannel_ = ch;
    if (!hasStoredUpdateChannel_) {
      logInfo(String("ℹ️ No stored update channel; defaulting to build channel '") +
              updateChannel_ + "'");
    }
    if (updateChannel_ == "develop" && autoUpdate_) {
      autoUpdate_ = false;
      prefs_.begin("wc_display", false);
      prefs_.putBool("auto_upd", autoUpdate_);
      prefs_.end();
      logInfo("🔁 Automatic updates disabled for develop channel");
    }
    initialized_ = true;

    dirty_ = false;
    lastFlush_ = millis();
  }

  uint16_t getHetIsDurationSec() const { return hetIsDurationSec_; }
  bool isSellMode() const { return sellMode_; }
  bool getAnimateWords() const { return animateWords_; }
  WordAnimationMode getAnimationMode() const { return animationMode_; }
  uint8_t getAnimationModeId() const { return static_cast<uint8_t>(animationMode_); }
  bool getAutoUpdate() const { return autoUpdate_; }
  String getUpdateChannel() const { return updateChannel_; }
  bool hasStoredChannel() const { return hasStoredUpdateChannel_; }

  // Set when the channel was changed on purpose (admin page or fleet command)
  // and not yet acted on. The automatic update check only ever moves a clock
  // forward; this is the one exception, so that switching from develop or
  // early back to stable really lands on what stable ships, older or not. The
  // update check clears it once it has decided on a signed manifest. Stored,
  // because the check may run after a reboot.
  bool channelSwitchPending() const { return channelSwitchPending_; }
  void clearChannelSwitch() {
    if (!channelSwitchPending_) return;
    channelSwitchPending_ = false;
    markDirty();
  }

  void setHetIsDurationSec(uint16_t s) {
    if (s > 360) s = 360;
    if (hetIsDurationSec_ == s) return;
    hetIsDurationSec_ = s;
    markDirty();
  }

  // Not stored, see begin(): off again at the next start.
  void setSellMode(bool on) { sellMode_ = on; }

  void setAnimateWords(bool on) {
    if (animateWords_ == on) return;
    animateWords_ = on;
    markDirty();
  }

  void setAnimationMode(WordAnimationMode mode) {
    // Only Classic mode is supported
    animationMode_ = WordAnimationMode::Classic;
  }

  void setAnimationModeById(uint8_t id) {
    // Only Classic mode is supported
    animationMode_ = WordAnimationMode::Classic;
  }

  void setAutoUpdate(bool on) {
    if (autoUpdate_ == on) return;
    autoUpdate_ = on;
    markDirty();
  }

  void setUpdateChannel(const String& channel) {
    String ch = channel;
    ch.toLowerCase();
    if (ch != "stable" && ch != "early" && ch != "develop") ch = "stable"; // default/fallback
    if (ch == updateChannel_) return;
    updateChannel_ = ch;
    channelSwitchPending_ = true;
    markDirty();
    logInfo(String("🔀 Update channel set to ") + updateChannel_);
    if (updateChannel_ == "develop" && autoUpdate_) {
      autoUpdate_ = false;
      markDirty();
      logInfo("🔁 Automatic updates disabled for develop channel");
    }
  }

  void resetUpdateChannel() {
    setUpdateChannel("stable");
    hasStoredUpdateChannel_ = false;
  }

  /**
   * @brief Force immediate write to persistent storage
   * @note Call before critical operations (OTA, deep sleep, restart)
   */
  void flush() {
    if (!dirty_) return;

    prefs_.begin("wc_display", false);
    // Batch write all settings
    prefs_.putUShort("his_sec", hetIsDurationSec_);
    prefs_.putBool("anim_on", animateWords_);
    prefs_.putUChar("anim_mode", static_cast<uint8_t>(animationMode_));
    prefs_.putBool("auto_upd", autoUpdate_);
    prefs_.putString("upd_ch", updateChannel_);
    prefs_.putBool("upd_sw", channelSwitchPending_);
    prefs_.end();

    dirty_ = false;
    lastFlush_ = millis();
  }

  /**
   * @brief Automatic flush if dirty and sufficient time passed
   * @note Call periodically from main loop (every 1-5 seconds)
   */
  void loop() {
    if (dirty_ && (millis() - lastFlush_) >= AUTO_FLUSH_DELAY_MS) {
      flush();
    }
  }

  // Query persistence state
  bool isDirty() const { return dirty_; }
  unsigned long millisSinceLastFlush() const {
    return millis() - lastFlush_;
  }

private:
  // Map FIRMWARE_VERSION → channel name. The release pipeline
  // (tools/release.sh) enforces:
  //   develop builds → "*-dev.X" or "*-dev"
  //   early builds   → "*-rc.X"  or "*-early"
  //   stable builds  → no pre-release suffix
  // Used as the first-boot fallback for the persisted update channel.
  static String detectBuildChannel() {
    String v(FIRMWARE_VERSION);
    v.toLowerCase();
    if (v.indexOf("-dev") >= 0) return String("develop");
    if (v.indexOf("-rc") >= 0 || v.indexOf("-early") >= 0) return String("early");
    return String("stable");
  }

  void markDirty() {
    if (!dirty_) {
      dirty_ = true;
      lastFlush_ = millis();
    }
  }

  uint16_t hetIsDurationSec_ = 360; // default ALWAYS
  bool sellMode_ = false;
  bool animateWords_ = false; // default OFF
  WordAnimationMode animationMode_ = WordAnimationMode::Classic;
  bool autoUpdate_ = true;    // default ON to keep current behavior
  String updateChannel_ = "stable";
  bool hasStoredUpdateChannel_ = false;
  bool channelSwitchPending_ = false;
  bool initialized_ = false;
  bool dirty_ = false;
  unsigned long lastFlush_ = 0;

  Preferences prefs_;

  static const unsigned long AUTO_FLUSH_DELAY_MS = 5000;  // 5 seconds
};

extern DisplaySettings displaySettings;
