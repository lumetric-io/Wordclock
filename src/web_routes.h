#pragma once
#include "network_init.h"
#include "fs_compat.h"
#if OTA_ENABLED || UPDATE_UPLOAD_ENABLED
#include <Update.h>
#endif
#include <WebServer.h>
#include <esp_system.h>
#include <ctype.h>
#include <PubSubClient.h>
#include <time.h>
#include <ArduinoJson.h>
#include <vector>
#include <algorithm>
#include <map>
#include "secrets.h"
#include "sequence_controller.h"
#include "led_state.h"
#if defined(PRODUCT_VARIANT_LOGO)
#include "logo_leds.h"
#endif
#include "log.h"
#include "time_mapper.h"
#if OTA_ENABLED
#include "ota_updater.h"
#include "update_status.h"
#endif
#include "led_controller.h"
#include "led_power.h"
#include "led_events.h"
#include "config.h"
#include "display_settings.h"
#include "language_settings.h"
#include "ui_auth.h"
#include "wordclock.h"
#include "clock_display.h"
#include "mqtt_settings.h"
#include "mqtt_client.h"
#include "night_mode.h"
#include "build_info.h"
#include "system_utils.h"
#include "device_identity.h"
#include "device_registration.h"
#include "ble_provisioning.h"
#include <WiFi.h>
#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>


// References to global variables
extern WebServer server;
extern String logBuffer[];
extern int logIndex;
extern bool clockEnabled;
extern bool g_wifiHadCredentialsAtBoot;

#if OTA_ENABLED
static TaskHandle_t g_otaTaskHandle = nullptr;

static void otaUpdateTask(void* params) {
  (void)params;
  logInfo("🧵 OTA update task started");
  set_update_running(true);
  mqtt_publish_update_status(true);
  setLedsSuspended(true);
  checkForFirmwareUpdate();
  setLedsSuspended(false);
  set_update_running(false);
  mqtt_publish_update_status(false);
  g_otaTaskHandle = nullptr;
  logInfo("🧵 OTA update task finished");
  vTaskDelete(nullptr);
}

// Re-install the bootstrap firmware on this device. installProductFirmware
// reboots on success and never returns; on failure we clear the running flag
// so the operator can retry from the UI without a power cycle. Hardcoded
// "stable" channel — matches the bootstrap firmware's own self-update policy.
static void installBootstrapTask(void* /*params*/) {
  logInfo("🧵 Bootstrap re-install task started");
  set_update_running(true);
  mqtt_publish_update_status(true);
  setLedsSuspended(true);
  bool ok = installProductFirmware("nextgen-bootstrap", "stable");
  setLedsSuspended(false);
  if (!ok) {
    logError("❌ Bootstrap re-install failed");
    set_update_running(false);
    mqtt_publish_update_status(false);
  }
  g_otaTaskHandle = nullptr;
  vTaskDelete(nullptr);
}
#endif

// The UI version only changes when an fs.bin is installed, and that reboots
// the device, so this is a boot-constant. getUiVersion() opens a file on
// LittleFS and serveFile() runs on every static request, so read it once.
static const String& cachedUiVersion() {
  static const String v = getUiVersion();
  return v;
}

// Attach cache validators to a static response, and answer a conditional
// request outright when the client already holds this exact version.
//
// Static assets used to ship with no Cache-Control, no ETag and no
// Last-Modified. With no validators at all a browser is free to cache
// heuristically and reuse without ever asking, so any fs.bin OTA could leave a
// customer looking at the previous UI with nothing to indicate it was stale —
// that is how the language picker appeared to be missing on 2026-08-12 when
// the device was demonstrably serving the new file.
//
// `no-cache` (not `no-store`) keeps the cached copy usable but forces a
// revalidation every time. On its own that would mean re-downloading ~92 KB of
// dashboard.html on every load, so the ETag is the other half of the fix: an
// unchanged page then costs one round trip and no body. Version + size is
// enough of a tag because the UI version turns over exactly when the files do.
//
// Returns true when it has already sent a 304, in which case the caller must
// not stream a body.
static bool applyStaticCacheHeaders(size_t size) {
  String etag = "\"" + cachedUiVersion() + "-" + String((uint32_t)size) + "\"";
  server.sendHeader("Cache-Control", "no-cache");
  server.sendHeader("ETag", etag);
  // Exact match only. Browsers echo back the strong tag we sent verbatim; a
  // weakened or multi-tag If-None-Match simply misses and costs a full body,
  // which is the pre-existing behaviour rather than a regression.
  if (server.header("If-None-Match") == etag) {
    server.send(304, "text/plain", "");
    return true;
  }
  return false;
}

// Serve file, preferring a .gz variant if client accepts gzip
static void serveFile(const char* path, const char* mime) {
  // Gzip temporarily disabled; always serve plain files
  bool acceptGzip = false;
  String gzPath = String(path) + ".gz";
  if (acceptGzip) {
    File gz = FS_IMPL.open(gzPath, "r");
    if (gz) {
      // The gzipped and plain forms differ in size, so they get distinct
      // ETags on their own — no Vary juggling needed here.
      if (applyStaticCacheHeaders(gz.size())) { gz.close(); return; }
      server.sendHeader("Content-Encoding", "gzip");
      server.streamFile(gz, mime);
      gz.close();
      return;
    }
  }
  File f = FS_IMPL.open(path, "r");
  if (!f) {
    File gz = FS_IMPL.open(gzPath, "r");
    if (gz) {
      if (applyStaticCacheHeaders(gz.size())) { gz.close(); return; }
      server.sendHeader("Content-Encoding", "gzip");
      server.streamFile(gz, mime);
      gz.close();
      return;
    }
    // No validators on a 404 — there is nothing to revalidate against.
    server.send(404, "text/plain", String(path) + " not found");
    return;
  }
  if (applyStaticCacheHeaders(f.size())) { f.close(); return; }
  server.streamFile(f, mime);
  f.close();
}
// Simple Basic-Auth guard for admin resources
static bool ensureAdminAuth() {
  if (!server.authenticate(ADMIN_USER, ADMIN_PASS)) {
    server.requestAuthentication(BASIC_AUTH, ADMIN_REALM);
    return false;
  }
  return true;
}

// UI is now open; only admin pages are protected
static bool ensureUiAuth() {
  return true;
}

static const char* nightEffectToStr(NightModeEffect effect) {
  return (effect == NightModeEffect::Off) ? "off" : "dim";
}

static const char* nightOverrideToStr(NightModeOverride mode) {
  switch (mode) {
    case NightModeOverride::ForceOn:  return "force_on";
    case NightModeOverride::ForceOff: return "force_off";
    case NightModeOverride::Auto:
    default:                          return "auto";
  }
}

static void sendNightModeConfig() {
  JsonDocument doc;
  doc["enabled"] = nightMode.isEnabled();
  doc["effect"] = nightEffectToStr(nightMode.getEffect());
  doc["dim_percent"] = nightMode.getDimPercent();
  doc["start"] = nightMode.formatMinutes(nightMode.getStartMinutes());
  doc["end"] = nightMode.formatMinutes(nightMode.getEndMinutes());
  doc["start_minutes"] = nightMode.getStartMinutes();
  doc["end_minutes"] = nightMode.getEndMinutes();
  doc["override"] = nightOverrideToStr(nightMode.getOverride());
  doc["active"] = nightMode.isActive();
  doc["schedule_active"] = nightMode.isScheduleActive();
  doc["time_synced"] = nightMode.hasTime();
  String out;
  serializeJson(doc, out);
  server.send(200, "application/json", out);
}

#if defined(PRODUCT_VARIANT_LOGO)
static bool parseHexColor(String hex, uint8_t& r, uint8_t& g, uint8_t& b) {
  String filtered;
  filtered.reserve(hex.length());
  for (size_t i = 0; i < hex.length(); ++i) {
    char c = hex.charAt(i);
    if (isxdigit(static_cast<unsigned char>(c))) {
      filtered += static_cast<char>(toupper(static_cast<unsigned char>(c)));
    }
  }
  if (filtered.length() != 6) return false;
  long val = strtol(filtered.c_str(), nullptr, 16);
  r = (val >> 16) & 0xFF;
  g = (val >> 8) & 0xFF;
  b =  val       & 0xFF;
  return true;
}

static void refreshCurrentTimeDisplay() {
  struct tm timeinfo;
  if (getLocalTime(&timeinfo)) {
    std::vector<uint16_t> indices = get_led_indices_for_time(&timeinfo);
    showLeds(indices);
  }
}

static void sendLogoState() {
  JsonDocument doc;
  doc["brightness"] = logoLeds.getBrightness();
  uint16_t logoCount = getLogoLedCount();
  doc["count"] = logoCount;
  doc["start"] = getLogoStartIndex();
  JsonArray arr = doc["colors"].to<JsonArray>();
  const LogoLedColor* colors = logoLeds.getColors();
  for (uint16_t i = 0; i < logoCount; ++i) {
    char buf[7];
    snprintf(buf, sizeof(buf), "%02X%02X%02X", colors[i].r, colors[i].g, colors[i].b);
    arr.add(String(buf));
  }
  String out;
  serializeJson(doc, out);
  server.send(200, "application/json", out);
}
#endif

// Clear persistent settings (factory reset helper)
static void performFactoryReset() {
  Preferences p;
  const char* keys[] = { "ui_auth", "display", "led", "log", "setup" };
  for (auto ns : keys) {
    p.begin(ns, false);
    p.clear();
    p.end();
  }
}

// Clear all log files (helper function)
static void clearAllLogFiles() {
  logFlushFile();
  logCloseFile();
  size_t deleted = 0;
  size_t failed = 0;
  File dir = FS_IMPL.open("/logs");
  if (dir) {
    while (true) {
      File entry = dir.openNextFile();
      if (!entry) break;
      if (!entry.isDirectory()) {
        String name = entry.name();
        // Normalize path: remove leading "/" and "logs/" prefix if present
        if (name.startsWith("/")) name = name.substring(1);
        if (name.startsWith("logs/")) name = name.substring(5);
        String full = String("/logs/") + name;
        entry.close();
        if (FS_IMPL.remove(full)) {
          deleted++;
        } else {
          failed++;
          logWarn("Failed to remove log file: " + full);
        }
      } else {
        entry.close();
      }
    }
    dir.close();
    logInfo("🗑️ Cleared " + String(deleted) + " log files" + (failed > 0 ? " (" + String(failed) + " failed)" : ""));
  } else {
    logWarn("Failed to open /logs directory for clearing");
  }
  // Re-enable file sink (will recreate today's file if needed)
  logEnableFileSink();
}

// Token for allowing factory reset from Forgot Password page
static String g_factoryToken;
static unsigned long g_factoryTokenExp = 0; // millis deadline

static String generateFactoryToken(unsigned long ttl_ms = 60000) {
  char buf[24];
  uint32_t r = esp_random();
  snprintf(buf, sizeof(buf), "%08X%08lX", (unsigned)r, (unsigned long)millis());
  g_factoryToken = String(buf);
  g_factoryTokenExp = millis() + ttl_ms;
  return g_factoryToken;
}

// Function to register all routes
void setupWebRoutes() {
  // WebServer discards every request header that is not named here, so
  // If-None-Match must be collected or applyStaticCacheHeaders() would never
  // see a conditional request and every revalidation would cost a full body.
  static const char* headerKeys[] = { "Accept-Encoding", "If-None-Match" };
  server.collectHeaders(headerKeys, sizeof(headerKeys) / sizeof(headerKeys[0]));

  // Helper defined at file scope: serveFile()
  // Main pages
  // Dashboard (protected)
  server.on("/dashboard.html", HTTP_GET, []() {
    if (!ensureUiAuth()) {
      logWarn("[API] /dashboard.html: Auth failed");
      return;
    }
    serveFile("/dashboard.html", "text/html");
  });

  // ── Page aliases ────────────────────────────────────────────────
  // The `-v2` URLs are gone (2026-08-17). They never had files of their own —
  // the editorial redesign always shipped under the plain names — and their
  // last form was a 301 to the canonical URL, so any bookmark that still
  // pointed at one has had its browser rewrite it. They now 404 like any other
  // unknown path.
  // The -legacy pages are different: real files, the old Tailwind build,
  // reachable by URL only as a fallback.
  server.on("/dashboard-legacy.html", HTTP_GET, []() {
    if (!ensureUiAuth()) return;
    serveFile("/dashboard-legacy.html", "text/html");
  });
  server.on("/admin-legacy.html", HTTP_GET, []() {
    if (!ensureAdminAuth()) return;
    serveFile("/admin-legacy.html", "text/html");
  });
  server.on("/mqtt-legacy.html", HTTP_GET, []() {
    if (!ensureUiAuth()) return;
    serveFile("/mqtt-legacy.html", "text/html");
  });
  server.on("/logs-legacy.html", HTTP_GET, []() {
    if (!ensureUiAuth()) return;
    serveFile("/logs-legacy.html", "text/html");
  });
  server.on("/update-legacy.html", HTTP_GET, []() {
    if (!ensureUiAuth()) return;
    serveFile("/update-legacy.html", "text/html");
  });
  server.on("/chronolett.css", HTTP_GET, []() {
    serveFile("/chronolett.css", "text/css");
  });
  server.on("/chronolett-compact.css", HTTP_GET, []() {
    serveFile("/chronolett-compact.css", "text/css");
  });
  // i18n: shared loader + per-language dictionaries (EN/NL).
  // Lives in /i18n/ so future languages slot in next to the existing JSON.
  server.on("/i18n/i18n.js", HTTP_GET, []() {
    serveFile("/i18n/i18n.js", "application/javascript");
  });
  server.on("/i18n/en.json", HTTP_GET, []() {
    serveFile("/i18n/en.json", "application/json");
  });
  server.on("/i18n/nl.json", HTTP_GET, []() {
    serveFile("/i18n/nl.json", "application/json");
  });

  // RAL Classic colour picker: shared JS module + 205-entry palette.
  // Lazy-loaded only when the user opens the RAL dialog in the brand UI.
  server.on("/ral-picker.js", HTTP_GET, []() {
    serveFile("/ral-picker.js", "application/javascript");
  });
  server.on("/ral-classic.json", HTTP_GET, []() {
    serveFile("/ral-classic.json", "application/json");
  });

  // Favicon placeholder to avoid 404 noise
  server.on("/favicon.ico", HTTP_GET, []() {
    server.send(204);
  });

  // Factory reset token endpoint (public): returns a short-lived token for reset
  server.on("/factorytoken", HTTP_GET, []() {
    // Issue new token valid for 60s
    String tok = generateFactoryToken(60000);
    server.send(200, "text/plain", tok);
  });

  // Factory reset (admin or valid token, requires POST). Resets preferences + WiFi and restarts.
  server.on("/factoryreset", HTTP_POST, []() {
    bool allowed = false;
    // Admin credentials allow reset unconditionally
    if (server.authenticate(ADMIN_USER, ADMIN_PASS)) {
      allowed = true;
    } else {
      // Check for valid short-lived token
      if (server.hasArg("token")) {
        String tok = server.arg("token");
        if (tok.length() > 0 && tok == g_factoryToken) {
          unsigned long now = millis();
          if (g_factoryTokenExp != 0 && (long)(g_factoryTokenExp - now) > 0) {
            allowed = true;
          }
        }
      }
    }
    if (!allowed) {
      // Admin/token required; return 403 without triggering browser auth popups
      server.send(403, "text/plain", "Forbidden (admin or valid token required)");
      return;
    }
    server.send(200, "text/html", R"rawliteral(
      <html>
        <head><meta http-equiv='refresh' content='8;url=/' /></head>
        <body>
          <h1>Factory reset started...</h1>
          <p>The device will reset to factory defaults and reboot shortly.</p>
        </body>
      </html>
    )rawliteral");
    delay(200);
    performFactoryReset();
    resetWiFiSettings(); // will restart
  });

  // Handle password change
  server.on("/setUIPassword", HTTP_POST, []() {
    if (!ensureAdminAuth()) return;
    if (!server.hasArg("new") || !server.hasArg("confirm")) {
      server.send(400, "text/plain", "Missing fields");
      return;
    }
    String n = server.arg("new");
    String c = server.arg("confirm");
    if (n != c) { server.send(400, "text/plain", "Passwords do not match"); return; }
    if (n.length() < 6) { server.send(400, "text/plain", "Minimum 6 characters"); return; }
    if (!uiAuth.setPassword(n)) { server.send(500, "text/plain", "Save failed"); return; }
    server.send(200, "text/plain", "OK");
  });

  // Protected admin page (Admin auth only)
  server.on("/admin.html", HTTP_GET, []() {
    if (!ensureAdminAuth()) return;
    serveFile("/admin.html", "text/html");
  });
  server.on("/logs.html", HTTP_GET, []() {
    if (!ensureUiAuth()) return;
    serveFile("/logs.html", "text/html");
  });

  // Public landing page: go straight to dashboard
  server.on("/", HTTP_GET, []() {
    File f = FS_IMPL.open("/dashboard.html", "r");
    if (!f) {
      logError("[API] /: dashboard.html not found");
      server.send(404, "text/plain", "dashboard.html not found");
      return;
    }
    f.close();
    serveFile("/dashboard.html", "text/html");
  });

  server.on("/api/ble/start", HTTP_POST, []() {
    if (!ensureUiAuth()) return;
    if (isBleProvisioningActive()) {
      server.send(409, "text/plain", "BLE provisioning already active");
      return;
    }
    startBleProvisioning(BleProvisioningReason::ManualTrigger);
    server.send(200, "text/plain", "OK");
  });

  server.on("/api/ble/status", HTTP_GET, []() {
    JsonDocument doc;
    doc["active"] = isBleProvisioningActive();
    doc["state"] = getBleProvisioningState();
    doc["hardware_id"] = get_hardware_id();
    String out;
    serializeJson(doc, out);
    server.send(200, "application/json", out);
  });

#if OTA_ENABLED
  // Update page (protected)
  server.on("/update.html", HTTP_GET, []() {
    if (!ensureUiAuth()) return;
    serveFile("/update.html", "text/html");
  });
#endif

  // MQTT settings page (protected)
  server.on("/mqtt.html", HTTP_GET, []() {
    if (!ensureUiAuth()) return;
    serveFile("/mqtt.html", "text/html");
  });

  // MQTT config API
  server.on("/api/mqtt/config", HTTP_GET, []() {
    if (!ensureUiAuth()) return;
    MqttSettings cfg;
    mqtt_settings_load(cfg);
    // Do not expose password; indicate if set
    String json = "{";
    json += "\"host\":\"" + cfg.host + "\",";
    json += "\"port\":" + String(cfg.port) + ",";
    json += "\"user\":\"" + cfg.user + "\",";
    json += "\"has_pass\":" + String(cfg.pass.length() > 0 ? "true" : "false") + ",";
    json += "\"allow_unauth\":" + String(cfg.allowAnonymous ? "true" : "false") + ",";
    json += "\"discovery\":\"" + cfg.discoveryPrefix + "\",";
    json += "\"base\":\"" + cfg.baseTopic + "\"";
    json += "}";
    server.send(200, "application/json", json);
  });

  server.on("/api/mqtt/config", HTTP_POST, []() {
    if (!ensureUiAuth()) return;
    MqttSettings current;
    mqtt_settings_load(current);
    MqttSettings next = current;

    if (server.hasArg("host")) next.host = server.arg("host");
    if (server.hasArg("port")) next.port = (uint16_t) server.arg("port").toInt();
    if (server.hasArg("user")) next.user = server.arg("user");
    if (server.hasArg("allow_unauth")) next.allowAnonymous = server.arg("allow_unauth") == "1" || server.arg("allow_unauth") == "true" || server.arg("allow_unauth") == "on";
    if (server.hasArg("pass")) {
      String p = server.arg("pass");
      if (p.length() > 0) next.pass = p; // empty means keep existing
    }
    if (server.hasArg("discovery")) next.discoveryPrefix = server.arg("discovery");
    if (server.hasArg("base")) next.baseTopic = server.arg("base");

    // Basic validation
    if (next.host.length() == 0 || next.port == 0) {
      server.send(400, "text/plain", "host/port required");
      return;
    }
    if (next.allowAnonymous) {
      // explicit opt-out from auth -> clear any existing credentials
      next.user = "";
      next.pass = "";
    } else {
      // Require user+pass when auth is enabled. Allow keeping existing password if already set.
      bool hasUser = next.user.length() > 0;
      bool hasPass = next.pass.length() > 0;
      if (!hasUser || !hasPass) {
        server.send(400, "text/plain", "user/password required unless 'no auth' is checked");
        return;
      }
    }

    mqtt_apply_settings(next);
    server.send(200, "text/plain", "OK");
  });

  // Clear MQTT settings (disable without factory reset)
  server.on("/api/mqtt/clear", HTTP_POST, []() {
    if (!ensureUiAuth()) return;
    mqtt_settings_clear();
    MqttSettings empty;
    empty.host = "";
    empty.port = 1883;
    empty.user = "";
    empty.pass = "";
    empty.discoveryPrefix = "homeassistant";
    empty.baseTopic = "wordclock";
    empty.allowAnonymous = false;
    mqtt_apply_settings(empty);
    server.send(200, "text/plain", "OK");
  });

  // MQTT runtime status
  server.on("/api/mqtt/status", HTTP_GET, []() {
    if (!ensureUiAuth()) return;
    bool c = mqtt_is_connected();
    String json = String("{\"connected\":") + (c ? "true" : "false") + 
                  ",\"last_error\":\"" + mqtt_last_error() + "\"}";
    server.send(200, "application/json", json);
  });

  // Force MQTT reconnection (clears abort state)
  server.on("/api/mqtt/reconnect", HTTP_POST, []() {
    if (!ensureUiAuth()) return;
    logInfo("🔄 Force MQTT reconnect requested via web UI");
    mqtt_force_reconnect();
    server.send(200, "text/plain", "MQTT reconnection triggered");
  });

  // MQTT connection test (does not save). Accepts form-encoded: host, port, user?, pass?
  server.on("/api/mqtt/test", HTTP_POST, []() {
    if (!ensureUiAuth()) return;
    if (!server.hasArg("host") || !server.hasArg("port")) {
      server.send(400, "text/plain", "host/port required");
      return;
    }
    String host = server.arg("host");
    uint16_t port = (uint16_t) server.arg("port").toInt();
    String user = server.arg("user");
    String pass = server.arg("pass");
    bool allowUnauth = server.hasArg("allow_unauth") && (server.arg("allow_unauth") == "1" || server.arg("allow_unauth") == "true" || server.arg("allow_unauth") == "on");
    if (!allowUnauth) {
      if (user.length() == 0 || pass.length() == 0) {
        server.send(400, "text/plain", "user/password required unless 'no auth' is checked");
        return;
      }
    }

    // Quick TCP reachability test
    WiFiClient testClient;
    testClient.setTimeout(3000);
    if (!testClient.connect(host.c_str(), port)) {
      server.send(502, "text/plain", "TCP connect failed");
      return;
    }
    testClient.stop();

    // Optional MQTT handshake if auth requested
    if (!allowUnauth) {
      WiFiClient mc;
      PubSubClient tmp(mc);
      tmp.setServer(host.c_str(), port);
      String cid = String("wordclock_test_") + String(millis());
      bool ok = tmp.connect(cid.c_str(), user.c_str(), pass.c_str());
      if (!ok) {
        int st = tmp.state();
        server.send(401, "text/plain", String("MQTT auth failed (state ") + st + ")");
        return;
      }
      tmp.disconnect();
    }

    server.send(200, "text/plain", "OK");
  });

#if OTA_ENABLED
  // Auto update toggle
  server.on("/getAutoUpdate", []() {
    if (!ensureUiAuth()) {
      logWarn("[API] /getAutoUpdate: Auth failed");
      return;
    }
    bool autoUpdate = displaySettings.getAutoUpdate();
    String result = autoUpdate ? "on" : "off";
    server.send(200, "text/plain", result);
  });
  server.on("/setAutoUpdate", []() {
    if (!ensureUiAuth()) return;
    if (!server.hasArg("state")) {
      server.send(400, "text/plain", "Missing state");
      return;
    }
    String st = server.arg("state");
    bool on = (st == "on" || st == "1" || st == "true");
    if (on && displaySettings.getUpdateChannel() == "develop") {
      server.send(400, "text/plain", "Automatic updates are disabled on the develop channel");
      return;
    }
    displaySettings.setAutoUpdate(on);
  logInfo(String("🔁 Auto firmware updates ") + (on ? "ON" : "OFF"));
    server.send(200, "text/plain", "OK");
  });

  // Update channel (stable/early)
  server.on("/api/update/channel", HTTP_GET, []() {
    if (!ensureUiAuth()) {
      logWarn("[API] /api/update/channel: Auth failed");
      return;
    }
    JsonDocument doc;
    String channel = displaySettings.getUpdateChannel();
    doc["channel"] = channel;
    doc["default"] = "stable";
    String out;
    serializeJson(doc, out);
    server.send(200, "application/json", out);
  });

  server.on("/api/update/channel", HTTP_POST, []() {
    if (!ensureUiAuth()) return;
    String ch;
    if (server.hasArg("channel")) {
      ch = server.arg("channel");
    } else if (server.hasArg("plain")) {
      JsonDocument doc;
      DeserializationError err = deserializeJson(doc, server.arg("plain"));
      if (!err && doc["channel"].is<const char*>()) {
        ch = String(doc["channel"].as<const char*>());
      }
    }
    ch.toLowerCase();
    if (ch != "stable" && ch != "early" && ch != "develop") {
      server.send(400, "text/plain", "channel must be 'stable', 'early', or 'develop'");
      return;
    }
    displaySettings.setUpdateChannel(ch);
    mqtt_publish_state(true);
    JsonDocument doc;
    doc["channel"] = displaySettings.getUpdateChannel();
    doc["default"] = "stable";
    String out;
    serializeJson(doc, out);
    server.send(200, "application/json", out);
  });
#endif

  // Grid is compile-time only (one variant per product); the runtime
  // /getGridVariant, /listGridVariants, /setGridVariant endpoints have
  // been removed along with the dashboard's grid selector.

  // Fetch log
  server.on("/log", []() {
    if (!ensureUiAuth()) {
      logWarn("[API] /log: Auth failed");
      return;
    }
    String logContent = "";
    int i = logIndex;
    int lineCount = 0;
    for (int count = 0; count < LOG_BUFFER_SIZE; count++) {
      String line = logBuffer[i];
      if (line.length() > 0) {
        logContent += line + "\n";
        lineCount++;
      }
      i = (i + 1) % LOG_BUFFER_SIZE;
    }
    server.send(200, "text/plain", logContent);
  });

  server.on("/api/logs", HTTP_GET, []() {
    if (!ensureUiAuth()) return;
    logFlushFile();
    struct LogItem {
      String name;
      size_t size;
      String date;
    };
    // Deduplicate by date: keep the largest file per date
    std::vector<LogItem> items;
    std::map<String, LogItem, std::greater<String>> bestByDate;
    File dir = FS_IMPL.open("/logs");
    if (dir) {
      while (true) {
        File entry = dir.openNextFile();
        if (!entry) break;
        if (!entry.isDirectory()) {
          String name = entry.name();
          size_t size = entry.size();
          String shortName = name;
          if (shortName.startsWith("/")) shortName = shortName.substring(1);
          if (shortName.startsWith("logs/")) shortName = shortName.substring(5);
          String date = shortName;
          int dot = date.lastIndexOf('.');
          if (dot > 0) date = date.substring(0, dot);
          LogItem item;
          item.name = shortName.length() ? shortName : name;
          item.size = size;
          item.date = date;
          auto it = bestByDate.find(date);
          if (it == bestByDate.end() || size > it->second.size) {
            bestByDate[date] = item;
          }
        }
        entry.close();
      }
      dir.close();
    }
    for (const auto& kv : bestByDate) {
      items.push_back(kv.second);
    }
    JsonDocument doc;
    JsonArray arr = doc.to<JsonArray>();
    for (const auto& item : items) {
      JsonObject o = arr.add<JsonObject>();
      o["name"] = item.name;
      o["size"] = item.size;
      o["date"] = item.date;
    }
    String out;
    serializeJson(doc, out);
    server.send(200, "application/json", out);
  });

  // Logs summary
  server.on("/api/logs/summary", HTTP_GET, []() {
    if (!ensureUiAuth()) {
      logWarn("[API] /api/logs/summary: Auth failed");
      return;
    }
    logFlushFile();
    // Deduplicate per date: keep the largest file for each date to match the list view
    size_t total = 0;
    size_t count = 0;
    std::map<String, size_t, std::greater<String>> bestByDate;
    File dir = FS_IMPL.open("/logs");
    if (dir) {
      while (true) {
        File entry = dir.openNextFile();
        if (!entry) break;
        if (!entry.isDirectory()) {
          String shortName = entry.name();
          if (shortName.startsWith("/")) shortName = shortName.substring(1);
          if (shortName.startsWith("logs/")) shortName = shortName.substring(5);
          String date = shortName;
          int dot = date.lastIndexOf('.');
          if (dot > 0) date = date.substring(0, dot);
          size_t sz = entry.size();
          auto it = bestByDate.find(date);
          if (it == bestByDate.end() || sz > it->second) {
            bestByDate[date] = sz;
          }
        }
        entry.close();
      }
      dir.close();
    } else {
      logWarn("[API] /api/logs/summary: Failed to open /logs directory");
    }
    for (const auto& kv : bestByDate) {
      total += kv.second;
      count++;
    }
    JsonDocument doc;
    doc["total_bytes"] = (uint32_t)total;
    doc["count"] = (uint32_t)count;
    String out;
    serializeJson(doc, out);
    server.send(200, "application/json", out);
  });

  server.on("/api/logs/settings", HTTP_GET, []() {
    if (!ensureUiAuth()) return;
    JsonDocument doc;
    doc["retention_days"] = getLogRetentionDays();
    doc["delete_on_boot"] = getLogDeleteOnBoot();
    doc["level"] = (uint8_t)LOG_LEVEL;
    String out;
    serializeJson(doc, out);
    server.send(200, "application/json", out);
  });

  server.on("/api/logs/settings", HTTP_POST, []() {
    if (!ensureUiAuth()) return;
    if (server.hasArg("retention_days")) {
      setLogRetentionDays(server.arg("retention_days").toInt());
    }
    if (server.hasArg("delete_on_boot")) {
      setLogDeleteOnBoot(server.arg("delete_on_boot") == "true" || server.arg("delete_on_boot") == "1");
    }
    if (server.hasArg("level")) {
      setLogLevel((LogLevel)server.arg("level").toInt());
    }
    server.send(200, "application/json", "{\"status\":\"ok\"}");
  });

  server.on("/buildinfo", HTTP_GET, []() {
    if (!ensureUiAuth()) return;
    JsonDocument doc;
    doc["firmware"] = FIRMWARE_VERSION;
    doc["ui"] = getUiVersion();
    doc["git_sha"] = BUILD_GIT_SHA;
    doc["git_branch"] = BUILD_GIT_BRANCH;
    doc["build_time_utc"] = BUILD_TIME_UTC;
    doc["environment"] = BUILD_ENV_NAME;
    doc["ui_sync_supported"] = (SUPPORT_OTA_V2 == 0);
    doc["ota_enabled"] = (bool)OTA_ENABLED;
    String out;
    serializeJson(doc, out);
    server.send(200, "application/json", out);
  });

  server.on("/api/device/info", HTTP_GET, []() {
    if (!ensureUiAuth()) {
      logWarn("[API] /api/device/info: Auth failed");
      return;
    }
    unsigned long upMs = millis();
    unsigned long upSec = upMs / 1000UL;
    unsigned long days = upSec / 86400UL;
    upSec %= 86400UL;
    unsigned long hours = upSec / 3600UL;
    upSec %= 3600UL;
    unsigned long mins = upSec / 60UL;
    unsigned long secs = upSec % 60UL;
    char upBuf[32];
    snprintf(upBuf, sizeof(upBuf), "%lud %02lu:%02lu:%02lu", days, hours, mins, secs);

    JsonDocument doc;
    doc["uptime_ms"] = millis();
    doc["uptime_human"] = upBuf;
    doc["heap_free"] = ESP.getFreeHeap();
    doc["heap_min_free"] = ESP.getMinFreeHeap();
    doc["cpu_freq_mhz"] = ESP.getCpuFreqMHz();
    doc["chip_model"] = ESP.getChipModel();
    doc["chip_rev"] = ESP.getChipRevision();
    doc["sdk"] = ESP.getSdkVersion();
    doc["rssi"] = WiFi.RSSI();
    doc["product_id"] = PRODUCT_ID;
#if LED_POWER_LIMIT_MA > 0
    // Power card on the admin page. Absent on a product without a LED budget.
    doc["led_limit_ma"] = getLedPowerLimitMa();
    doc["led_limit_max_ma"] = LED_POWER_LIMIT_MA;
    doc["led_scale_percent"] = getLedPowerScalePercent();
#endif
    doc["brownout_count"] = getBrownoutCount();
#if defined(PRODUCT_VARIANT_MINI)
    doc["product"] = "mini";
#elif defined(PRODUCT_VARIANT_LOGO)
    doc["product"] = "logo";
#elif defined(PRODUCT_VARIANT_NEXTGEN)
    doc["product"] = "nextgen";
#else
    doc["product"] = PRODUCT_ID;
#endif
#if defined(ARDUINO_ARCH_ESP32)
    doc["hardware_id"] = get_hardware_id();
    doc["device_id"] = get_device_id();
    doc["has_device_token"] = get_device_token().length() > 0;
#endif
#if defined(ARDUINO_ARCH_ESP32)
    doc["temp_c"] = temperatureRead();
#endif
    String out;
    serializeJson(doc, out);
    server.send(200, "application/json", out);
  });

  // ---------------------------------------------------------------------
  // Language and dialect
  // ---------------------------------------------------------------------
  // The language is which front plate this clock has, so switching it swaps
  // the letter grid, the word table and the LED counts. Doing that under a
  // running render loop is not worth the risk for a setting a customer touches
  // once, so a language change is persisted and applied by a reboot. The
  // dialect only swaps the phrase table and takes effect immediately.
  server.on("/api/language", HTTP_GET, []() {
    if (!ensureUiAuth()) return;
    JsonDocument doc;
    doc["active"] = LanguageSettings::activeLanguage();
    doc["stored"] = LanguageSettings::storedLanguage();
    doc["source"] = LanguageSettings::sourceName();
    doc["setupComplete"] = LanguageSettings::isSetupComplete();
    doc["rebootRequired"] = LanguageSettings::rebootRequired();
    JsonArray available = doc["available"].to<JsonArray>();
    for (size_t i = 0; i < getLanguageCount(); ++i) {
      available.add(getLanguageCode(i));
    }
    String out;
    serializeJson(doc, out);
    server.send(200, "application/json", out);
  });

  server.on("/api/language", HTTP_POST, []() {
    if (!ensureUiAuth()) return;
    const String code = server.hasArg("lang") ? server.arg("lang") : String();
    if (code.length() == 0) {
      server.send(400, "text/plain", "Missing 'lang'");
      return;
    }
    if (!LanguageSettings::setLanguage(code.c_str())) {
      server.send(400, "text/plain", "Unknown language: " + code);
      return;
    }
    const bool reboot = LanguageSettings::rebootRequired();
    JsonDocument doc;
    doc["stored"] = LanguageSettings::storedLanguage();
    doc["source"] = LanguageSettings::sourceName();
    doc["rebootRequired"] = reboot;
    String out;
    serializeJson(doc, out);
    server.send(200, "application/json", out);
    if (reboot) {
      delay(100);  // let the response leave before the radio goes down
      safeRestart();
    }
  });

  server.on("/api/dialect", HTTP_GET, []() {
    if (!ensureUiAuth()) return;
    JsonDocument doc;
    doc["active"] = LanguageSettings::activeDialect();
    JsonArray available = doc["available"].to<JsonArray>();
    for (size_t i = 0; i < getDialectCount(); ++i) {
      const ClockDialect* d = getDialect(i);
      if (!d) continue;
      JsonObject item = available.add<JsonObject>();
      item["id"] = d->id;
      item["label"] = d->label;
      item["sample"] = d->sample;
    }
    // Axes, when the variant has them. A client that ignores this key still
    // works off `available` exactly as before — which is what keeps older
    // dashboards (and Home Assistant) functioning against new firmware.
    for (size_t i = 0; i < getDialectAxisCount(); ++i) {
      const DialectAxis* axis = getDialectAxis(i);
      if (!axis) continue;
      JsonObject a = doc["axes"].add<JsonObject>();
      a["id"] = axis->id;
      a["label"] = axis->label;
      a["active"] = getActiveDialectAxisValue(axis->id);
      for (size_t o = 0; o < axis->optionCount; ++o) {
        JsonObject opt = a["options"].add<JsonObject>();
        opt["value"] = axis->options[o].value;
        opt["label"] = axis->options[o].label;
        opt["sample"] = axis->options[o].sample;
      }
    }
    String out;
    serializeJson(doc, out);
    server.send(200, "application/json", out);
  });

  server.on("/api/dialect", HTTP_POST, []() {
    if (!ensureUiAuth()) return;
    // Two ways in. `?dialect=<id>` sets the whole reading at once and is what
    // older clients send. `?axis=<id>&value=<v>` moves one axis and leaves the
    // others alone — the device resolves the resulting tuple, so the mapping
    // from answers to a dialect id lives with the data rather than in the UI.
    String id = server.hasArg("dialect") ? server.arg("dialect") : String();
    if (id.length() == 0 && server.hasArg("axis")) {
      const String axis = server.arg("axis");
      const String value = server.hasArg("value") ? server.arg("value") : String();
      if (value.length() == 0) {
        server.send(400, "text/plain", "Missing 'value' for axis " + axis);
        return;
      }
      const ClockDialect* resolved = findDialectByAxisChange(axis.c_str(), value.c_str());
      if (!resolved) {
        server.send(400, "text/plain", "No dialect for axis " + axis + "=" + value);
        return;
      }
      id = resolved->id;
    }
    if (id.length() == 0) {
      server.send(400, "text/plain", "Missing 'dialect' or 'axis'");
      return;
    }
    if (!LanguageSettings::setDialect(id.c_str())) {
      server.send(400, "text/plain", "Unknown dialect for active language: " + id);
      return;
    }
    JsonDocument doc;
    doc["active"] = LanguageSettings::activeDialect();
    for (size_t i = 0; i < getDialectAxisCount(); ++i) {
      const DialectAxis* axis = getDialectAxis(i);
      if (!axis) continue;
      doc["axes"][axis->id] = getActiveDialectAxisValue(axis->id);
    }
    String out;
    serializeJson(doc, out);
    server.send(200, "application/json", out);
  });

  server.on("/api/device/register", HTTP_POST, []() {
    if (!ensureUiAuth()) return;
    String deviceId;
    String token;
    String err;
    if (!register_device_with_fleet(deviceId, token, err)) {
      server.send(502, "text/plain", err);
      return;
    }
    JsonDocument doc;
    doc["deviceId"] = deviceId;
    doc["token"] = token;
    String out;
    serializeJson(doc, out);
    server.send(200, "application/json", out);
  });

#if OTA_ENABLED
  server.on("/api/update/status", HTTP_GET, []() {
    if (!ensureUiAuth()) return;
    JsonDocument doc;
    doc["running"] = is_update_running();
    String out;
    serializeJson(doc, out);
    server.send(200, "application/json", out);
  });
#endif

  // Cross-firmware identity probe. Both per-device and bootstrap firmwares
  // expose this endpoint — admin UIs poll it to detect when the device has
  // rebooted into bootstrap after an /api/installBootstrap call. Deliberately
  // unauthenticated so the polling JS can distinguish "device offline" from
  // "needs credentials". Returns nothing sensitive (version + product id).
  server.on("/api/firmware/identity", HTTP_GET, []() {
    JsonDocument doc;
    doc["role"] = "product";
    doc["firmware"] = FIRMWARE_VERSION;
    doc["ui"] = UI_VERSION;
    doc["product_id"] = PRODUCT_ID;
    String out;
    serializeJson(doc, out);
    server.send(200, "application/json", out);
  });

  server.on("/log/download", HTTP_GET, []() {
    if (!ensureUiAuth()) return;
    logFlushFile();
    String path;
    if (server.hasArg("date")) {
      String date = server.arg("date");
      bool valid = (date.length() == 10 &&
                    isdigit(date[0]) && isdigit(date[1]) && isdigit(date[2]) && isdigit(date[3]) &&
                    date[4] == '-' &&
                    isdigit(date[5]) && isdigit(date[6]) &&
                    date[7] == '-' &&
                    isdigit(date[8]) && isdigit(date[9]));
      if (!valid) {
        server.send(400, "text/plain", "Invalid date format");
        return;
      }
      path = String("/logs/") + date + ".log";
    } else {
      path = logLatestFilePath();
      if (path.length() == 0) {
        server.send(404, "text/plain", "No log files available");
        return;
      }
      if (!path.startsWith("/")) {
        path = "/" + path;
      }
      if (!path.startsWith("/logs/")) {
        path = String("/logs/") + path;
      }
    }
    File f = FS_IMPL.open(path, "r");
    if (!f) {
      server.send(404, "text/plain", "Log file not found");
      return;
    }
    String filename = path.substring(path.lastIndexOf('/') + 1);
    server.sendHeader("Content-Disposition", String("attachment; filename=\"") + filename + "\"");
    server.streamFile(f, "text/plain");
    f.close();
  });

  // Get status
  server.on("/status", []() {
    if (!ensureUiAuth()) {
      logWarn("[API] /status: Auth failed");
      return;
    }
    String status = clockEnabled ? "on" : "off";
    server.send(200, "text/plain", status);
  });

  // Current LED status event (for dashboard)
  server.on("/api/led/event", HTTP_GET, []() {
    if (!ensureUiAuth()) return;
    LedEvent e = ledEventGetCurrent();
    const char* name = "FirmwareCheck";
    switch (e) {
      case LedEvent::FirmwareCheck:         name = "FirmwareCheck"; break;
      case LedEvent::FirmwareAvailable:    name = "FirmwareAvailable"; break;
      case LedEvent::FirmwareDownloading:   name = "FirmwareDownloading"; break;
      case LedEvent::FirmwareApplying:     name = "FirmwareApplying"; break;
      case LedEvent::NtpFailed:             name = "NtpFailed"; break;
      case LedEvent::MqttDisconnected:      name = "MqttDisconnected"; break;
      case LedEvent::BleProvisioning:      name = "BleProvisioning"; break;
      case LedEvent::WifiManagerPortal:    name = "WifiManagerPortal"; break;
    }
    JsonDocument doc;
    doc["event"] = name;
    String out;
    serializeJson(doc, out);
    server.send(200, "application/json", out);
  });

#if defined(PRODUCT_VARIANT_LOGO)
  server.on("/api/diag/led", HTTP_POST, []() {
    if (!ensureUiAuth()) return;
    JsonDocument doc;
    DeserializationError err = deserializeJson(doc, server.arg("plain"));
    if (err) { server.send(400, "text/plain", "Invalid JSON"); return; }
    JsonArray arr = doc["indices"].as<JsonArray>();
    if (arr.isNull()) { server.send(400, "text/plain", "Missing indices"); return; }
    if (arr.size() == 0) {
      clearDiagLedOverride();
      server.send(200, "text/plain", "OK");
      return;
    }
    String colorHex = doc["color"] | String("");
    if (colorHex.length() < 6) { server.send(400, "text/plain", "Missing color"); return; }
    uint32_t val = strtoul(colorHex.c_str(), nullptr, 16);
    uint8_t r, g, b, w;
    if (colorHex.length() == 8) {
      r = (val >> 24) & 0xFF; g = (val >> 16) & 0xFF;
      b = (val >> 8)  & 0xFF; w = val & 0xFF;
    } else {
      r = (val >> 16) & 0xFF; g = (val >> 8) & 0xFF;
      b = val & 0xFF;         w = 0;
    }
    uint16_t indices[4] = {};
    uint8_t count = 0;
    for (JsonVariant v : arr) {
      if (count < 4) indices[count++] = (uint16_t)v.as<int>();
    }
    setDiagLedOverride(indices, count, r, g, b, w);
    server.send(200, "text/plain", "OK");
  });
#endif

  // Turn on/off
  server.on("/toggle", []() {
    if (!ensureUiAuth()) return;
    String state = server.arg("state");
    clockEnabled = (state == "on");
    // Apply immediately
    if (clockEnabled) {
      struct tm timeinfo;
      if (getLocalTime(&timeinfo)) {
        auto indices = get_led_indices_for_time(&timeinfo);
        showLeds(indices);
      }
    } else {
      // Clear LEDs when turning off
      showLeds({});
    }
    server.send(200, "text/plain", "OK");
  });
  
  // Device restart
  server.on("/restart", []() {
    if (!ensureUiAuth()) return;
    logInfo("⚠️ Restart requested via dashboard");
    if (getLogDeleteOnBoot()) {
      // Clear all log files before restart (if enabled in settings)
      logInfo("🗑️ Clearing all log files before restart");
      clearAllLogFiles();
      // Give filesystem time to complete the deletion operations
      delay(500);
    } else {
      logInfo("🧾 Log delete-on-boot disabled; preserving logs on restart");
    }
    server.send(200, "text/html", R"rawliteral(
      <html>
        <head>
          <meta http-equiv='refresh' content='5;url=/' />
        </head>
        <body>
          <h1>Wordclock is restarting...</h1>
          <p>Device will restart shortly. You will be redirected to the dashboard in 5 seconds.</p>
        </body>
      </html>
    )rawliteral");
    delay(100);  // Small delay to finish the HTTP response
    safeRestart();
  });

  // Wi-Fi enrolment from the admin page. Counterpart to connectFactoryWifi():
  // a chip that came up on the workshop network is reachable here, so the
  // operator can hand it its real network without ever opening the portal.
  //
  // The GET is open like the rest of the UI — it returns a network name the
  // operator is standing in front of, no secret. The POST writes credentials,
  // so it takes admin auth, same as /setUIPassword. The stored password is
  // never readable back through either.
  server.on("/api/wifi", HTTP_GET, []() {
    if (!ensureUiAuth()) return;
    JsonDocument doc;
    doc["ssid"] = getStoredWifiSsid();
    doc["connected"] = isWiFiConnected();
    String out;
    serializeJson(doc, out);
    server.send(200, "application/json", out);
  });

  server.on("/api/wifi", HTTP_POST, []() {
    if (!ensureAdminAuth()) return;
    String ssid, password;
    if (server.hasArg("ssid")) {
      ssid = server.arg("ssid");
      if (server.hasArg("password")) password = server.arg("password");
    } else if (server.hasArg("plain")) {
      JsonDocument doc;
      if (!deserializeJson(doc, server.arg("plain"))) {
        if (doc["ssid"].is<const char*>()) ssid = String(doc["ssid"].as<const char*>());
        if (doc["password"].is<const char*>()) password = String(doc["password"].as<const char*>());
      }
    }
    if (ssid.isEmpty() || ssid.length() > 32) {
      server.send(400, "text/plain", "ssid must be 1-32 characters");
      return;
    }
    // Empty means an open network. Anything in between is not a WPA key and
    // would be rejected by the driver with a less obvious error.
    if (!password.isEmpty() && (password.length() < 8 || password.length() > 63)) {
      server.send(400, "text/plain", "password must be empty (open network) or 8-63 characters");
      return;
    }
    if (!storeWifiCredentials(ssid, password)) {
      server.send(500, "text/plain", "Storing credentials failed");
      return;
    }
    JsonDocument doc;
    doc["ssid"] = ssid;
    doc["applies"] = "next_boot";
    String out;
    serializeJson(doc, out);
    server.send(200, "application/json", out);
  });

  server.on("/resetwifi", []() {
    if (!ensureUiAuth()) return;
  logInfo("⚠️ WiFi reset requested via dashboard");
    server.send(200, "text/html", R"rawliteral(
      <html>
        <head>
          <meta http-equiv='refresh' content='10;url=/' />
        </head>
        <body>
          <h1>Resetting WiFi...</h1>
          <p>WiFi settings will be cleared. You may need to reconnect to the 'Wordclock' access point.</p>
        </body>
      </html>
    )rawliteral");
    delay(100);  // Small delay to finish the HTTP response
    resetWiFiSettings();
  });
  
  server.on("/setColor", HTTP_GET, []() {
    if (!ensureUiAuth()) return;
    if (!server.hasArg("color")) {
      server.send(400, "text/plain", "Missing color");
      return;
    }
    String hex = server.arg("color");  // "RRGGBB"
    String filtered;
    filtered.reserve(hex.length());
    for (size_t i = 0; i < hex.length(); ++i) {
      char c = hex.charAt(i);
      if (isxdigit(static_cast<unsigned char>(c))) {
        filtered += static_cast<char>(toupper(static_cast<unsigned char>(c)));
      }
    }
    if (filtered.length() != 6) {
      server.send(400, "text/plain", "Invalid color");
      return;
    }

    long val = strtol(filtered.c_str(), nullptr, 16);
    uint8_t r = (val >> 16) & 0xFF;
    uint8_t g = (val >> 8) & 0xFF;
    uint8_t b =  val       & 0xFF;
  
    ledState.setRGB(r, g, b);
  
    // Refresh display immediately with new color
    struct tm timeinfo;
    if (getLocalTime(&timeinfo)) {
      std::vector<uint16_t> indices = get_led_indices_for_time(&timeinfo);
      showLeds(indices);
    }
  
    server.send(200, "text/plain", "OK");
  });

  // Get current color as RRGGBB (white maps to FFFFFF)
  server.on("/getColor", HTTP_GET, []() {
    if (!ensureUiAuth()) {
      logWarn("[API] /getColor: Auth failed");
      return;
    }
    uint8_t r, g, b, w;
    ledState.getRGBW(r, g, b, w);
    if (w > 0) { r = g = b = 255; }
    char buf[7];
    snprintf(buf, sizeof(buf), "%02X%02X%02X", r, g, b);
    server.send(200, "text/plain", String(buf));
  });
  
  
  server.on("/startSequence", []() {
    if (!ensureUiAuth()) return;
  logInfo("✨ Startup sequence started via dashboard");
    extern StartupSequence startupSequence;
    startupSequence.start();
    server.send(200, "text/plain", "Startup sequence executed");
  });
  
#if UPDATE_UPLOAD_ENABLED
  server.on(
    "/uploadFirmware",
    HTTP_POST,
    []() {
      if (!ensureUiAuth()) return;
      server.send(200, "text/plain", Update.hasError() ? "Firmware update failed" : "Firmware update successful. Rebooting...");
      if (!Update.hasError()) {
        delay(1000);
        safeRestart();
      }
    },
    []() {
      if (!ensureUiAuth()) return;
      HTTPUpload& upload = server.upload();

      if (upload.status == UPLOAD_FILE_START) {
        logInfo("📂 Upload started: " + upload.filename);
        if (!Update.begin(UPDATE_SIZE_UNKNOWN)) {
          logError("❌ Update.begin() failed");
          Update.printError(Serial);
        }
      } else if (upload.status == UPLOAD_FILE_WRITE) {
        size_t written = Update.write(upload.buf, upload.currentSize);
        if (written != upload.currentSize) {
          logError("❌ Error writing chunk");
          Update.printError(Serial);
        } else {
          logDebug("✏️ Written: " + String(written) + " bytes");
        }
      } else if (upload.status == UPLOAD_FILE_END) {
        logInfo("📥 Upload completed");
        logDebug("Total " + String(Update.size()) + " bytes");
        if (!Update.end(true)) {
          logError("❌ Update.end() failed");
          Update.printError(Serial);
        }
      }
    }
  );

  // Separate endpoint for filesystem (UI) updates
  server.on(
    "/uploadFs",
    HTTP_POST,
    []() {
      if (!ensureUiAuth()) return;
      server.send(200, "text/plain", Update.hasError() ? "Filesystem update failed" : "Filesystem update successful. Rebooting...");
      if (!Update.hasError()) {
        delay(1000);
        safeRestart();
      }
    },
    []() {
      if (!ensureUiAuth()) return;
      HTTPUpload& upload = server.upload();
      if (upload.status == UPLOAD_FILE_START) {
        logInfo("📂 Filesystem upload started: " + upload.filename);
        // Same stale-mount hazard as the OTA fs path: the write below
        // replaces the littlefs partition under the live mount. Quiesce
        // before writing, remount fresh at END or ABORTED.
        logPauseFileSink();
        FS_IMPL.end();
        if (!Update.begin(UPDATE_SIZE_UNKNOWN, U_SPIFFS)) {
          logError("❌ Update.begin(U_SPIFFS) failed");
          Update.printError(Serial);
        }
      } else if (upload.status == UPLOAD_FILE_WRITE) {
        size_t written = Update.write(upload.buf, upload.currentSize);
        if (written != upload.currentSize) {
          logError("❌ Error writing chunk (filesystem)");
          Update.printError(Serial);
        } else {
          logDebug("✏️ Filesystem written: " + String(written) + " bytes");
        }
      } else if (upload.status == UPLOAD_FILE_END) {
        if (!Update.end(true)) {
          logError("❌ Update.end(U_SPIFFS) failed");
          Update.printError(Serial);
        }
        if (!FS_IMPL.begin(false)) {
          logError("❌ Filesystem remount after upload failed");
        }
        logResumeFileSink();
        logInfo("📥 Filesystem upload completed");
        logDebug("Filesystem total " + String(Update.size()) + " bytes");
      } else if (upload.status == UPLOAD_FILE_ABORTED) {
        Update.abort();
        FS_IMPL.begin(false);
        logResumeFileSink();
        logError("❌ Filesystem upload aborted");
      }
    }
  );
#endif


#if OTA_ENABLED
  server.on("/checkForUpdate", HTTP_ANY, []() {
    if (!ensureUiAuth()) return;
    if (is_update_running()) {
      server.send(409, "text/plain", "Firmware update already running");
      return;
    }
    logInfo("Firmware update manually started via UI (background task)");
    BaseType_t ok = xTaskCreatePinnedToCore(
      otaUpdateTask,
      "otaUpdate",
      12288,
      nullptr,
      1,
      &g_otaTaskHandle,
      tskNO_AFFINITY
    );
    if (ok != pdPASS) {
      set_update_running(false);
      mqtt_publish_update_status(false);
      g_otaTaskHandle = nullptr;
      logError("Failed to start OTA update task");
      server.send(500, "text/plain", "Failed to start firmware update");
      return;
    }
    set_update_running(true);
    mqtt_publish_update_status(true);
    server.send(200, "text/plain", "Firmware update started");
  });

  // Admin-only: replace the running per-device firmware with the bootstrap
  // firmware. Useful when an operator needs to re-provision a device for a
  // different product without a USB connection. After the OTA reboot, the
  // device hosts the bootstrap product picker at http://wordclock.local/.
  server.on("/api/installBootstrap", HTTP_POST, []() {
    if (!ensureAdminAuth()) return;
    if (is_update_running()) {
      server.send(409, "text/plain", "Firmware update already running");
      return;
    }
    logWarn("⚠️ Bootstrap re-install requested via admin UI");
    BaseType_t ok = xTaskCreatePinnedToCore(
      installBootstrapTask,
      "installBootstrap",
      12288,
      nullptr,
      1,
      &g_otaTaskHandle,
      tskNO_AFFINITY
    );
    if (ok != pdPASS) {
      g_otaTaskHandle = nullptr;
      logError("Failed to start bootstrap re-install task");
      server.send(500, "text/plain", "Failed to start bootstrap install");
      return;
    }
    server.send(202, "text/plain", "Bootstrap install started");
  });
#endif

#if SUPPORT_OTA_V2 == 0
  server.on("/syncUI", HTTP_POST, []() {
    if (!ensureAdminAuth()) return;
    logInfo("🗂️ UI sync requested by admin");
    syncFilesFromManifest();
    server.send(200, "text/plain", "UI sync started");
  });
#endif

  server.on("/getBrightness", []() {
    if (!ensureUiAuth()) {
      logWarn("[API] /getBrightness: Auth failed");
      return;
    }
    uint8_t brightness = ledState.getBrightness();
    server.send(200, "text/plain", String(brightness));
  });  

  server.on("/setBrightness", []() {
    if (!ensureUiAuth()) return;
    if (!server.hasArg("level")) {
      server.send(400, "text/plain", "Missing brightness level");
      return;
    }
  
    int level = server.arg("level").toInt();
    level = constrain(level, 0, 255);
    ledState.setBrightness(level);
  
      // Apply to active LEDs
    struct tm timeinfo;
    if (getLocalTime(&timeinfo)) {
      auto indices = get_led_indices_for_time(&timeinfo);
      showLeds(indices);  // uses current color + new brightness
    }
  
    server.send(200, "text/plain", "OK");
  });

#if defined(PRODUCT_VARIANT_LOGO)
  server.on("/logo/state", HTTP_GET, []() {
    if (!ensureUiAuth()) return;
    sendLogoState();
  });

  server.on("/logo/state", HTTP_POST, []() {
    if (!ensureUiAuth()) return;
    if (!server.hasArg("plain")) {
      server.send(400, "text/plain", "Missing body");
      return;
    }
    JsonDocument doc;
    DeserializationError err = deserializeJson(doc, server.arg("plain"));
    if (err) {
      server.send(400, "text/plain", "Invalid JSON");
      return;
    }

    bool updated = false;
    if (doc["brightness"].is<int>()) {
      int br = doc["brightness"].as<int>();
      br = constrain(br, 0, 255);
      logoLeds.setBrightness(static_cast<uint8_t>(br));
      updated = true;
    }

    if (doc["all"].is<const char*>() || doc["all"].is<String>()) {
      String hex = doc["all"].as<String>();
      uint8_t r = 0, g = 0, b = 0;
      if (!parseHexColor(hex, r, g, b)) {
        server.send(400, "text/plain", "Invalid all-color value");
        return;
      }
      logoLeds.setAll(r, g, b);
      updated = true;
    }

    if (doc["colors"].is<JsonArray>()) {
      JsonArray arr = doc["colors"].as<JsonArray>();
      uint16_t logoCount = getLogoLedCount();
      if (!arr || arr.size() != logoCount) {
        server.send(400, "text/plain", String("colors array must contain ") + logoCount + " hex strings");
        return;
      }
      for (uint16_t i = 0; i < logoCount; ++i) {
        uint8_t r = 0, g = 0, b = 0;
        if (!parseHexColor(arr[i].as<String>(), r, g, b)) {
          server.send(400, "text/plain", "Invalid color entry");
          return;
        }
        logoLeds.setColor(i, r, g, b, false);
      }
      logoLeds.flushColors();
      updated = true;
    }

    if (updated) {
      refreshCurrentTimeDisplay();
    }
    sendLogoState();
  });
#endif

  // Expose firmware version
  server.on("/version", []() {
    if (!ensureUiAuth()) {
      logWarn("[API] /version: Auth failed");
      return;
    }
    server.send(200, "text/plain", FIRMWARE_VERSION);
  });

  // UI version from config
  server.on("/uiversion", []() {
    if (!ensureUiAuth()) {
      logWarn("[API] /uiversion: Auth failed");
      return;
    }
    server.send(200, "text/plain", getUiVersion());
  });

  // Sell mode endpoints (force SELL_MODE_HOUR:SELL_MODE_MINUTE display)
  server.on("/getSellMode", []() {
    if (!ensureUiAuth()) return;
    server.send(200, "text/plain", displaySettings.isSellMode() ? "on" : "off");
  });
  server.on("/setSellMode", []() {
    if (!ensureUiAuth()) return;
    if (!server.hasArg("state")) {
      server.send(400, "text/plain", "Missing state");
      return;
    }
    String st = server.arg("state");
    bool on = (st == "on" || st == "1" || st == "true");
    displaySettings.setSellMode(on);
    // Trigger animation to new effective time
    struct tm t = {};
    if (on) {
      t.tm_hour = SELL_MODE_HOUR;
      t.tm_min = SELL_MODE_MINUTE;
    } else {
      if (!getLocalTime(&t)) { server.send(200, "text/plain", "OK"); return; }
    }
    wordclock_force_animation_for_time(&t);
    char sellLabel[8];
    snprintf(sellLabel, sizeof(sellLabel), "%02d:%02d", SELL_MODE_HOUR, SELL_MODE_MINUTE);
    logInfo(String("🛒 Sell time ") + (on ? String("ON (") + sellLabel + ")" : String("OFF")));
    server.send(200, "text/plain", "OK");
  });

  // Word-by-word animation toggle
  server.on("/getAnimate", []() {
    if (!ensureUiAuth()) {
      logWarn("[API] /getAnimate: Auth failed");
      return;
    }
    bool animate = displaySettings.getAnimateWords();
    String result = animate ? "on" : "off";
    server.send(200, "text/plain", result);
  });
  server.on("/setAnimate", []() {
    if (!ensureUiAuth()) return;
    if (!server.hasArg("state")) {
      server.send(400, "text/plain", "Missing state");
      return;
    }
    String st = server.arg("state");
    bool on = (st == "on" || st == "1" || st == "true");
    displaySettings.setAnimateWords(on);
  logInfo(String("🎞️ Animation ") + (on ? "ON" : "OFF"));
    server.send(200, "text/plain", "OK");
  });


  // Night mode configuration
  server.on("/getNightModeConfig", HTTP_GET, []() {
    if (!ensureUiAuth()) {
      logWarn("[API] /getNightModeConfig: Auth failed");
      return;
    }
    sendNightModeConfig();
  });

  server.on("/setNightModeConfig", HTTP_POST, []() {
    if (!ensureUiAuth()) return;
    if (!server.hasArg("plain")) {
      server.send(400, "text/plain", "Missing body");
      return;
    }
    JsonDocument doc;
    DeserializationError err = deserializeJson(doc, server.arg("plain"));
    if (err) {
      server.send(400, "text/plain", "Invalid JSON");
      return;
    }

    JsonVariant enabledVar = doc["enabled"];
    if (!enabledVar.isNull()) {
      if (enabledVar.is<bool>()) {
        nightMode.setEnabled(enabledVar.as<bool>());
      } else if (enabledVar.is<int>()) {
        nightMode.setEnabled(enabledVar.as<int>() != 0);
      } else if (enabledVar.is<const char*>()) {
        String st = enabledVar.as<const char*>();
        st.toLowerCase();
        nightMode.setEnabled(st == "true" || st == "on" || st == "1");
      }
    }

    JsonVariant effectVar = doc["effect"];
    if (!effectVar.isNull()) {
      String eff = effectVar.as<String>();
      eff.toLowerCase();
      if (eff == "off") {
        nightMode.setEffect(NightModeEffect::Off);
      } else if (eff == "dim") {
        nightMode.setEffect(NightModeEffect::Dim);
      } else {
        server.send(400, "text/plain", "Invalid effect");
        return;
      }
    }

    JsonVariant dimVar = doc["dim_percent"];
    if (!dimVar.isNull()) {
      int pct = dimVar.as<int>();
      if (pct < 0) pct = 0;
      if (pct > 100) pct = 100;
      nightMode.setDimPercent((uint8_t)pct);
    }

    uint16_t startMin = nightMode.getStartMinutes();
    uint16_t endMin = nightMode.getEndMinutes();
    bool scheduleUpdate = false;

    JsonVariant startStrVar = doc["start"];
    if (!startStrVar.isNull()) {
      String startStr = startStrVar.as<String>();
      uint16_t parsed = 0;
      if (!NightMode::parseTimeString(startStr, parsed)) {
        server.send(400, "text/plain", "Invalid start time");
        return;
      }
      startMin = parsed;
      scheduleUpdate = true;
    } else {
      JsonVariant startMinVar = doc["start_minutes"];
      if (!startMinVar.isNull()) {
        int parsed = startMinVar.as<int>();
        if (parsed < 0 || parsed >= (24 * 60)) {
          server.send(400, "text/plain", "Invalid start minutes");
          return;
        }
        startMin = (uint16_t)parsed;
        scheduleUpdate = true;
      }
    }

    JsonVariant endStrVar = doc["end"];
    if (!endStrVar.isNull()) {
      String endStr = endStrVar.as<String>();
      uint16_t parsed = 0;
      if (!NightMode::parseTimeString(endStr, parsed)) {
        server.send(400, "text/plain", "Invalid end time");
        return;
      }
      endMin = parsed;
      scheduleUpdate = true;
    } else {
      JsonVariant endMinVar = doc["end_minutes"];
      if (!endMinVar.isNull()) {
        int parsed = endMinVar.as<int>();
        if (parsed < 0 || parsed >= (24 * 60)) {
          server.send(400, "text/plain", "Invalid end minutes");
          return;
        }
        endMin = (uint16_t)parsed;
        scheduleUpdate = true;
      }
    }

    if (scheduleUpdate) {
      nightMode.setSchedule(startMin, endMin);
    }

    JsonVariant overrideVar = doc["override"];
    if (!overrideVar.isNull()) {
      String ov = overrideVar.as<String>();
      ov.toLowerCase();
      if (ov == "auto") {
        nightMode.setOverride(NightModeOverride::Auto);
      } else if (ov == "force_on" || ov == "on") {
        nightMode.setOverride(NightModeOverride::ForceOn);
      } else if (ov == "force_off" || ov == "off") {
        nightMode.setOverride(NightModeOverride::ForceOff);
      } else {
        server.send(400, "text/plain", "Invalid override");
        return;
      }
    }

    sendNightModeConfig();
  });

  // Het Is duration (0..360 seconds; 0=never, 360=always)
  server.on("/getHetIsDuration", []() {
    if (!ensureUiAuth()) {
      logWarn("[API] /getHetIsDuration: Auth failed");
      return;
    }
#if defined(PRODUCT_VARIANT_MINI)
    server.send(404, "text/plain", "HET IS not supported on this product");
    return;
#endif
    uint16_t duration = displaySettings.getHetIsDurationSec();
    server.send(200, "text/plain", String(duration));
  });

  server.on("/setHetIsDuration", []() {
    if (!ensureUiAuth()) return;
#if defined(PRODUCT_VARIANT_MINI)
    server.send(404, "text/plain", "HET IS not supported on this product");
    return;
#endif
    if (!server.hasArg("seconds")) {
      server.send(400, "text/plain", "Missing seconds");
      return;
    }
    int val = server.arg("seconds").toInt();
    if (val < 0) val = 0; if (val > 360) val = 360;
    displaySettings.setHetIsDurationSec((uint16_t)val);
  logInfo("⏱️ HET IS duration set to " + String(val) + "s");
    server.send(200, "text/plain", "OK");
  });

  server.on("/setLogLevel", HTTP_ANY, []() {
    if (!ensureUiAuth()) return;
    if (!server.hasArg("level")) {
      server.send(400, "text/plain", "Missing log level");
      return;
    }

    String levelStr = server.arg("level");
    LogLevel level;

    if (levelStr == "DEBUG") level = LOG_LEVEL_DEBUG;
    else if (levelStr == "INFO") level = LOG_LEVEL_INFO;
    else if (levelStr == "WARN") level = LOG_LEVEL_WARN;
    else if (levelStr == "ERROR") level = LOG_LEVEL_ERROR;
    else {
      server.send(400, "text/plain", "Invalid log level");
      return;
    }


    setLogLevel(level);
  logInfo("🔧 Log level changed to: " + levelStr);
    server.send(200, "text/plain", "OK");
  });

  server.on("/getLogLevel", HTTP_GET, []() {
    if (!ensureUiAuth()) {
      logWarn("[API] /getLogLevel: Auth failed");
      return;
    }
    // Return current level as string
    String s = "INFO";
    extern LogLevel LOG_LEVEL; // declared in log.cpp
    switch (LOG_LEVEL) {
      case LOG_LEVEL_DEBUG: s = "DEBUG"; break;
      case LOG_LEVEL_INFO:  s = "INFO";  break;
      case LOG_LEVEL_WARN:  s = "WARN";  break;
      case LOG_LEVEL_ERROR: s = "ERROR"; break;
    }
    server.send(200, "text/plain", s);
  });

  
}
