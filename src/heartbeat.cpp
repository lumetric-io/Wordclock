#include "heartbeat.h"

#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <esp_system.h>
#include <time.h>

#include "config.h"
#include "device_commands.h"
#include "device_identity.h"
#include "device_registration.h"
#include "display_settings.h"
#include "grid_layout.h"
#include "language_settings.h"
#include "led_controller.h"
#include "led_state.h"
#include "log.h"
#include "night_mode.h"
#include "ota_updater.h"
#include "secrets.h"
#include "update_status.h"

// Retry interval after failure (5 minutes)
#define HEARTBEAT_RETRY_INTERVAL_MS (5 * 60 * 1000UL)

// sendHeartbeat() runs synchronously inside loop(), so every millisecond it
// spends waiting is a millisecond the display does not animate. A successful
// beacon already costs ~1 s; the old single 15 s timeout meant one dropped
// response froze the clock for fifteen seconds — visible on a wall.
//
// Split in two, because the two waits are not the same risk:
//   - connect covers DNS + TCP + the TLS handshake, which is the slow part on
//     an ESP32 and the part that legitimately needs room on a weak link.
//   - read is the wait for the response to a request already sent. The portal
//     answers this endpoint in well under a second, so anything still absent
//     after 5 s is not coming. Capping it costs nothing and is what keeps a
//     radio dip from stalling the animation.
// Observed 2026-08-17: a beacon at RSSI -91 dBm was written server-side and
// still timed out client-side. See ROADMAP.md.
#define HEARTBEAT_CONNECT_TIMEOUT_MS 10000
#define HEARTBEAT_READ_TIMEOUT_MS 5000

// State
// Active beat rhythm. Starts at the compiled default and follows whatever
// the last successful beat's response said (see applyNextBeatSeconds).
static unsigned long s_heartbeatIntervalMs = HEARTBEAT_INTERVAL_MS;
static unsigned long s_lastHeartbeatMs = 0;
static unsigned long s_lastFailureMs = 0;
static bool s_initialized = false;
static bool s_triggerPending = false;
static bool s_startupDelayComplete = false;
static unsigned long s_startupMs = 0;
/** When true, heartbeat is permanently stopped after re-register failed following 401 */
static bool s_heartbeatStopped = false;
/** Last HTTP status from sendHeartbeat (0 if no response or not yet sent) */
static int s_lastHeartbeatHttpCode = 0;

// Forward declarations
static bool isAtHalfMinute();
static bool shouldSendHeartbeat(unsigned long nowMs);
static void applyNextBeatSeconds(const String& body);

void initHeartbeat() {
  s_lastHeartbeatMs = 0;
  s_lastFailureMs = 0;
  s_initialized = true;
  s_triggerPending = false;
  s_startupDelayComplete = false;
  s_startupMs = millis();
  s_heartbeatStopped = false;
  s_lastHeartbeatHttpCode = 0;
  logInfo("💓 Heartbeat module initialized");
}

void triggerHeartbeat() {
  s_triggerPending = true;
  logDebug("💓 Heartbeat triggered");
}

void processHeartbeat(unsigned long nowMs) {
  if (!s_initialized) return;
  if (s_heartbeatStopped) return;

  // Check WiFi connection
  if (WiFi.status() != WL_CONNECTED) return;
  
  // Check if device is registered
  String deviceId = get_device_id();
  String deviceToken = get_device_token();
  if (deviceId.isEmpty() || deviceToken.isEmpty()) return;
  
  // Handle startup delay
  if (!s_startupDelayComplete) {
    if (nowMs - s_startupMs < HEARTBEAT_STARTUP_DELAY_MS) {
      return;
    }
    s_startupDelayComplete = true;
    s_triggerPending = true;  // Send first heartbeat after startup
    logDebug("💓 Startup delay complete, will send first heartbeat");
  }
  
  // Check if we're in retry cooldown after a failure
  if (s_lastFailureMs > 0 && nowMs - s_lastFailureMs < HEARTBEAT_RETRY_INTERVAL_MS) {
    return;
  }
  
  // Check if we should send heartbeat
  if (!shouldSendHeartbeat(nowMs)) return;
  
  // Send heartbeat
  if (sendHeartbeat()) {
    s_lastHeartbeatMs = nowMs;
    s_lastFailureMs = 0;  // Reset failure state on success
    s_triggerPending = false;
  } else if (s_lastHeartbeatHttpCode == 401) {
    // Unauthorized: re-register to refresh credentials, then send first heartbeat
    logWarn("💓 Heartbeat 401: re-registering to refresh credentials");
    String outId, outToken, outError;
    if (register_device_with_fleet(outId, outToken, outError)) {
      logInfo("💓 Re-registered successfully, sending first heartbeat");
      s_lastFailureMs = 0;
      s_triggerPending = true;
      if (sendHeartbeat()) {
        s_lastHeartbeatMs = nowMs;
        s_triggerPending = false;
      } else {
        s_lastFailureMs = nowMs;
      }
    } else {
      logError("💓 Re-register failed: " + outError + " – stopping heartbeat");
      s_heartbeatStopped = true;
    }
  } else {
    s_lastFailureMs = nowMs;  // Start retry cooldown
  }
}

static bool shouldSendHeartbeat(unsigned long nowMs) {
  // Triggered heartbeat (e.g., after WiFi reconnect)
  if (s_triggerPending && isAtHalfMinute()) {
    return true;
  }
  
  // Regular interval check
  if (s_lastHeartbeatMs == 0) {
    // First heartbeat - wait for trigger or half minute
    return s_triggerPending && isAtHalfMinute();
  }
  
  // Check if interval has passed
  if (nowMs - s_lastHeartbeatMs < s_heartbeatIntervalMs) {
    return false;
  }
  
  // Only send at :30 seconds to avoid LED update conflicts
  return isAtHalfMinute();
}

static bool isAtHalfMinute() {
  struct tm timeinfo;
  if (!getLocalTime(&timeinfo, 0)) {
    // If time not available, allow heartbeat anyway
    return true;
  }
  // Send between :28 and :32 seconds (4-second window)
  return timeinfo.tm_sec >= 28 && timeinfo.tm_sec <= 32;
}

// Server-driven beat rhythm (portal sql/028). The response may carry
// `nextBeatSeconds`; a valid value (60..86400) becomes the interval for the
// NEXT beat, anything else - absent key, junk, out of range, unparseable
// body - means the compiled default. Re-deriving from scratch on every
// successful beat is the point: the portal states the desired rhythm each
// time, so clearing it server-side rolls the fleet back within one beat and
// no state lingers here. RAM only, filtered parse so an unexpected field
// costs no heap; this is the first consumer of the response body on this
// firmware line (the legacy line also pulls its command downlink from it).
static void applyNextBeatSeconds(const String& body) {
  unsigned long next = HEARTBEAT_INTERVAL_MS;
  if (body.length() > 0 && body.length() <= 4096) {
    JsonDocument filter;
    filter["nextBeatSeconds"] = true;
    JsonDocument doc;
    if (deserializeJson(doc, body.c_str(), body.length(),
                        DeserializationOption::Filter(filter)) ==
        DeserializationError::Ok) {
      long secs = doc["nextBeatSeconds"] | 0L;
      if (secs >= 60 && secs <= 86400) {
        next = (unsigned long)secs * 1000UL;
      }
    }
  }
  if (next != s_heartbeatIntervalMs) {
    logInfo(String("💓 Beat interval now ") + String(next / 1000UL) +
            " s (portal-directed)");
    s_heartbeatIntervalMs = next;
  }
}

bool sendHeartbeat() {
  s_lastHeartbeatHttpCode = 0;

  String deviceId = get_device_id();
  String deviceToken = get_device_token();
  
  if (deviceId.isEmpty() || deviceToken.isEmpty()) {
    logWarn("💓 Cannot send heartbeat: device not registered");
    return false;
  }
  
  if (WiFi.status() != WL_CONNECTED) {
    logWarn("💓 Cannot send heartbeat: WiFi not connected");
    return false;
  }
  
  const String url = String(API_BASE_URL) + "/api/v1/devices/heartbeat";
  
  WiFiClientSecure client;
  client.setInsecure();  // Skip certificate validation (same as registration)
  
  HTTPClient http;
  if (!http.begin(client, url)) {
    logWarn("💓 http.begin failed");
    return false;
  }
  
  http.addHeader("Content-Type", "application/json");
  http.addHeader(DEVICE_API_HEADER, deviceToken);
  http.setConnectTimeout(HEARTBEAT_CONNECT_TIMEOUT_MS);
  http.setTimeout(HEARTBEAT_READ_TIMEOUT_MS);
  
  // Build payload
  JsonDocument req;
  req["deviceId"] = deviceId;
  req["firmware"] = FIRMWARE_VERSION;
  req["ui"] = getUiVersion();
  req["channel"] = displaySettings.getUpdateChannel();
  // The automatic OTA toggle, next to the channel it applies to. Off is a
  // normal owner choice (and forced while the channel is develop); the
  // registry uses this to tell "updates switched off" from "cannot reach the
  // OTA host" when a release is not landing. See portal/sql/026.
  req["autoUpdate"] = displaySettings.getAutoUpdate();
  // How the last update check ended and how many seconds ago, whoever started
  // it (update_status.h). The two fields above say what this clock is supposed
  // to do about updates; these say what happened when it tried. "failed" beat
  // after beat is a clock that cannot reach the OTA host, "blocked" one that
  // gave up on an image, and neither was visible from outside before.
  //
  // They are also what closes the check_update command (device_commands.h),
  // and the portal takes the presence of updateCheck as proof that this
  // firmware knows that command: never ship the field without the kind, or the
  // kind without the field. It is "none" from the first beat after a start
  // until a check has run, and the age is left out for exactly that long.
  if (updateCheckReportsBack()) {
    req["updateCheck"] = updateCheckResultName();
    const long updateCheckAge = updateCheckAgeSeconds();
    if (updateCheckAge >= 0) req["updateCheckAge"] = updateCheckAge;
  }
  req["uptime"] = (long)(millis() / 1000);
  req["freeHeap"] = (long)ESP.getFreeHeap();
  req["rssi"] = WiFi.RSSI();
  // The address on the clock's own LAN: the only way into its web UI, and on
  // a customer's network nobody knows it (wordclock.local does not resolve on
  // Android, the portal's external IP only names the house). An address at
  // this beat, not an identifier: DHCP moves it. The portal stores 0.0.0.0
  // as NULL. See portal/sql/030.
  req["localIp"] = WiFi.localIP().toString();

  // Grid variant
  const GridVariantInfo* gridInfo = getGridVariantInfo(getActiveGridVariant());
  if (gridInfo && gridInfo->key) {
    req["gridVariant"] = gridInfo->key;
  }

  // Language, dialect and — the one that matters for the rollout — who chose
  // the language. Arming the display gate is only safe once no device in the
  // fleet still reports langSrc "default". Clocks provisioned by a bootstrap
  // that stores the plate language report "factory" from their first beat.
  req["lang"] = LanguageSettings::activeLanguage();
  req["dialect"] = LanguageSettings::activeDialect();
  req["langSrc"] = LanguageSettings::sourceName();

  // Active log threshold. Matters for reading the fleet's log feed as much as
  // for support: the firmware filters in log() before anything is stored, so
  // a device left on the default ERROR level cannot produce a WARN at all.
  // Without this field, "no warnings from that clock" and "that clock is
  // incapable of warning" are indistinguishable in the data.
  req["logLevel"] = logLevelName();

  // Whether this clock throws its logs away on the next boot. Reported for the
  // same reason as logLevel, and it is also what closes the
  // set_log_delete_on_boot command: there is no ack anywhere in this protocol,
  // so a setting the beat does not carry is one the portal can never see take.
  // Independently useful after the fact — it makes "the log I asked for is
  // gone" an answerable question rather than a mystery.
  req["logDeleteOnBoot"] = getLogDeleteOnBoot();

  // And how many days of them are kept. The third of the three log settings,
  // and the one that decides whether an intermittent fault is still on disk by
  // the time anyone goes looking: pruning runs when the log file is opened, so
  // at the default of one day a clock loses yesterday at the first midnight
  // even with delete-on-boot off. Closes set_log_retention_days.
  req["logRetentionDays"] = (long)getLogRetentionDays();

  // Whether any of the above is actually producing a file.
  //
  // The three settings say what this clock intends to do with its logs. None
  // of them says whether it is doing it, and until 2026-08-22 nothing did: a
  // clock whose file sink had died reported `logLevel=debug`,
  // `logDeleteOnBoot=false`, `logRetentionDays=3` and a healthy beat every
  // hour while writing nothing to /logs for eight hours. All three log
  // commands would have closed green against it. The RAM ring buffer at /log
  // kept answering, so even a support session would have looked fine until
  // somebody asked for a file.
  //
  // Three fields because they answer three different questions:
  //   logSinkOk        is it writing right now
  //   logSinkFailures  did it ever stop since boot (a sink that recovered at
  //                    03:00 is indistinguishable from a healthy one without
  //                    this, and the hour it lost is gone either way)
  //   logBytes         is anything landing on disk at all. The only one that
  //                    catches the worst variant, where writes report success
  //                    and the bytes still are not there. Stalled bytes on a
  //                    clock that is up and at debug level is the signature.
  //
  // logBytes is a size, not a health verdict: it legitimately DROPS at a boot
  // with delete-on-boot on and at a midnight prune. Nothing should alert on it
  // falling, only on it standing still.
  req["logSinkOk"] = logSinkHealthy();
  req["logSinkFailures"] = (long)logSinkFailureCount();
  req["logBytes"] = (long)logBytesOnDisk();

  // Extended system diagnostics
  req["minFreeHeap"] = (long)ESP.getMinFreeHeap();
  req["heapSize"] = (long)ESP.getHeapSize();
  // Largest block the allocator could still hand out in one piece. freeHeap
  // says how much is left, this says whether any of it is usable: 160 kB free
  // in 20 kB fragments fails a TLS handshake exactly as hard as having none,
  // and that is the shape an OTA failure takes on a clock that has been up for
  // months. minFreeHeap cannot substitute — it is a since-boot watermark and
  // therefore monotone, so it describes one moment weeks ago, not now.
  req["maxAllocHeap"] = (long)ESP.getMaxAllocHeap();
  req["cpuFreqMhz"] = ESP.getCpuFreqMHz();
  req["chipTemp"] = temperatureRead();
  // resetReason: esp_reset_reason_t as int. 0=UNKNOWN, 1=POWERON, 2=EXT, 3=SW, 4=PANIC,
  // 5=INT_WDT, 6=TASK_WDT, 7=WDT, 8=DEEPSLEEP, 9=BROWNOUT, 10=SDIO. See docs/HEARTBEAT_RESET_REASON.md
  req["resetReason"] = (int)esp_reset_reason();

  // Is this clock on a supply or cable that cannot carry it? ledLimitMa is the
  // LED current budget in force, lowered after every brownout reset and back to
  // the product's own after a power cycle (led_power_guard.h). Left out on a
  // product without a budget: 0 would read as "no light". brownoutCount counts
  // since the last power cycle.
  if (getLedPowerLimitMa() > 0) req["ledLimitMa"] = (long)getLedPowerLimitMa();
  req["brownoutCount"] = (long)getBrownoutCount();
  
  // Wordclock state
  req["brightness"] = ledState.getBrightness();
  req["nightModeActive"] = nightMode.isActive();
  // Is the face showing the fixed showroom time instead of the time? A clock
  // went to a customer that way and nothing in the fleet could tell. It is also
  // what closes the set_sell_mode command (device_commands.h), and the portal
  // takes its presence as proof that this firmware knows set_brightness,
  // set_auto_update and set_sell_mode. Never ship the field without the three
  // kinds, or the kinds without the field.
  req["sellMode"] = displaySettings.isSellMode();
  // TODO: server expects this field; with the setup wizard removed, hardcoded true.
  // Drop the field once the heartbeat server tolerates its absence.
  req["setupComplete"] = true;
  
  String payload;
  serializeJson(req, payload);
  
  logDebug("💓 Sending heartbeat to " + url);
  
  int code = http.POST(payload);
  s_lastHeartbeatHttpCode = (code > 0) ? code : 0;
  
  if (code <= 0) {
    logWarn("💓 HTTP error: " + http.errorToString(code));
    http.end();
    return false;
  }
  
  String body = http.getString();
  http.end();
  
  if (code < 200 || code >= 300) {
    logWarn("💓 Heartbeat failed: HTTP " + String(code) + " - " + body);
    return false;
  }
  
  // The response body used to be read and thrown away. It still says
  // {"ok": true} on almost every beat, but the portal may now attach a
  // `commands` array to it (P4.10) - the downlink rides the connection the
  // clock already made. Nothing here can fail the beat: the beat is done.
  deviceCommandsHandleResponse(body);

  // Same body, second optional key: the rhythm the portal wants for the next
  // beat. Also cannot fail the beat.
  applyNextBeatSeconds(body);

  logInfo("💓 Heartbeat sent successfully");
  return true;
}
