#include "config.h"
#include "ota_updater.h"

#include "led_events.h"
#include "fs_compat.h"

// Bootstrap-only progress hooks. Per-device builds compile installProductFirmware
// (it's gated only on SUPPORT_OTA_V2, not WORDCLOCK_BOOTSTRAP) but never call it,
// so the macros expand to no-ops there to avoid pulling bootstrap_provision.h
// into per-device link.
#ifdef WORDCLOCK_BOOTSTRAP
#include "bootstrap_provision.h"
#define BOOT_EMIT_PHASE(id, msg) bootstrapEmitPhase((id), (msg))
#define BOOT_EMIT_PROGRESS(d, t) bootstrapEmitProgress((d), (t))
#else
#define BOOT_EMIT_PHASE(id, msg) ((void)0)
#define BOOT_EMIT_PROGRESS(d, t) ((void)0)
#endif

#if !OTA_ENABLED

String getUiVersion() {
  return UI_VERSION;
}

void checkForFirmwareUpdate(bool) {}
void checkForFirmwareUpdateRemote() {}
bool updateCheckReportsBack() { return false; }
void finishStagedFilesystem() {}
void updateQuietBegin() {}
void updateQuietEnd() {}

bool installProductFirmware(const String&, const String&) { return false; }
bool listAvailableChannels(const String&, std::vector<ChannelTarget>& out) { out.clear(); return false; }
bool checkForBootstrapSelfUpdate(bool& outUpToDate, String& outRemoteVersion) {
  outUpToDate = false; outRemoteVersion = ""; return false;
}

#if SUPPORT_OTA_V2 == 0
void syncFilesFromManifest() {}
void syncUiFilesFromConfiguredVersion() {}
#endif

#else

#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <Update.h>
#include <Preferences.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <hal/wdt_hal.h>
#include <soc/rtc.h>
#include <mbedtls/md.h>
#include <vector>
#include <algorithm>
#include <cstring>
#include <cctype>
#include <functional>
#include "fs_install_check.h"
#include "update_policy.h"
#include "log.h"
#include "secrets.h"
#include "display_settings.h"
#include "grid_layout.h"
#include "system_utils.h"
#ifndef WORDCLOCK_BOOTSTRAP
#include "network.h"
#include "update_status.h"
#endif

static const char* FS_IMAGE_VERSION_FILE = "/.fs_image_version";

// True while the littlefs partition is being rewritten raw by an fs update.
// Any FS_IMPL.begin() in that window would mount a half-written image (the
// superblocks land first, so a mid-write mount can succeed and then walk
// garbage). getUiVersion() runs on the main loop while the update task
// writes, hence volatile.
static volatile bool g_fsMountBlocked = false;

#if SUPPORT_OTA_V2 == 0
static const char* FS_VERSION_FILE = "/.fs_version"; // UI sync marker
static const char* UI_FILES[] = {
  "admin.html",
  "changepw.html",
  "dashboard.html",
  "logs.html",
  "mqtt.html",
  "update.html",
};

struct FileEntry {
  String path;
  String url;
  String sha256; // optioneel
};

static bool ensureDirs(const String& path) {
  for (size_t i = 1; i < path.length(); ++i) {
    if (path[i] == '/') {
      if (!FS_IMPL.mkdir(path.substring(0, i))) {
        // ok if exists
      }
    }
  }
  return true;
}

static bool verifySha256(const String& /*expected*/, File& /*f*/) {
  return true;
}

static bool downloadToFs(const String& url, const String& path, WiFiClientSecure& client) {
  HTTPClient http;
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  http.setTimeout(15000);
  if (!http.begin(client, url)) return false;

  int code = http.GET();
  if (code != 200) {
    logError("HTTP " + String(code) + " for " + url);
    http.end();
    return false;
  }

  int len = http.getSize();
  const int expectedLen = len;
  if (len == 0) { http.end(); return false; }

  String tmp = path + ".tmp";
  ensureDirs(path);
  File f = FS_IMPL.open(tmp, "w");
  if (!f) { http.end(); return false; }

  WiFiClient& s = http.getStream();
  uint8_t buf[2048];
  int written = 0;
  bool readTimedOut = false;
  while (http.connected() && (len > 0 || len == -1)) {
    size_t n = s.readBytes(buf, sizeof(buf));
    if (n == 0) {
      if (http.connected()) {
        readTimedOut = true;
      }
      break;
    }
    f.write(buf, n);
    written += n;
    if (len > 0) len -= n;
  }
  f.flush(); f.close();
  http.end();

  if (readTimedOut) {
    logError("HTTP read timeout for " + url);
    FS_IMPL.remove(tmp);
    return false;
  }
  if (expectedLen > 0 && written != expectedLen) {
    logError("HTTP short read for " + url + " (" + String(written) + "/" + String(expectedLen) + ")");
    FS_IMPL.remove(tmp);
    return false;
  }
  if (written == 0) {
    FS_IMPL.remove(tmp);
    return false;
  }

  FS_IMPL.remove(path);
  if (!FS_IMPL.rename(tmp, path)) {
    FS_IMPL.remove(tmp);
    return false;
  }
  logDebug("Wrote " + path + " (" + String(written) + " bytes)");
  return true;
}

static String readFsVersion() {
  File f = FS_IMPL.open(FS_VERSION_FILE, "r");
  if (!f) return "";
  String v = f.readString();
  f.close();
  v.trim();
  return v;
}

static void writeFsVersion(const String& v) {
  File f = FS_IMPL.open(FS_VERSION_FILE, "w");
  if (!f) return;
  f.print(v);
  f.close();
}
#endif

static String readFsImageVersion() {
  File f = FS_IMPL.open(FS_IMAGE_VERSION_FILE, "r");
  if (!f) return "";
  String v = f.readString();
  f.close();
  v.trim();
  return v;
}

static void writeFsImageVersion(const String& v) {
  File f = FS_IMPL.open(FS_IMAGE_VERSION_FILE, "w");
  if (!f) return;
  f.print(v);
  f.close();
}

String getUiVersion() {
#if SUPPORT_OTA_V2
  if (!g_fsMountBlocked && FS_IMPL.begin(false)) {
    String v = readFsImageVersion();
    if (v.length()) return v;
  }
  return UI_VERSION;
#else
  if (!g_fsMountBlocked && FS_IMPL.begin(false)) {
    String v = readFsVersion();
    if (v.length()) return v;
  }
  return UI_VERSION;
#endif
}

static String normalizeChannel(String ch) {
  ch.toLowerCase();
  if (ch != "stable" && ch != "early" && ch != "develop") {
    ch = "stable";
  }
  return ch;
}

#if SUPPORT_OTA_V2 == 0
static String buildManifestUrl(const String& channel) {
  String url = String(VERSION_URL_BASE);
  url += (url.indexOf('?') >= 0) ? "&channel=" : "?channel=";
  url += channel;
  return url;
}

static bool fetchManifest(JsonDocument& doc, WiFiClientSecure& client, const String& channel) {
  HTTPClient http;
  http.setTimeout(15000);
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  http.addHeader("Accept-Encoding", "identity");
  const String url = buildManifestUrl(channel);
  logDebug("OTA manifest URL: " + url);
  http.begin(client, url);
  int code = http.GET();
  if (code != 200) {
    logError("Failed to GET manifest: HTTP " + String(code));
    logError("Manifest URL: " + url);
    http.end();
    return false;
  }
  String payload = http.getString();
  http.end();
  if (payload.length() == 0) {
    logError("Manifest body is empty");
    return false;
  }
  DeserializationError err = deserializeJson(doc, payload);
  if (err) {
    logError(String("JSON parse error: ") + err.c_str());
    logError("Manifest size: " + String(payload.length()));
    // Log first 200 chars of payload for debugging
    String preview = payload.substring(0, 200);
    logError("Payload preview: " + preview);
    return false;
  }
  return true;
}

#endif

#ifndef OTA_CHANNEL_TRACK
#define OTA_CHANNEL_TRACK ""
#endif

static String buildOta2ChannelUrl(const String& productId, const String& channel) {
  String url = String(OTA_BASE_URL);
  if (!url.endsWith("/")) url += "/";
  url += channelFilePath(productId, channel, PRODUCT_ID, OTA_CHANNEL_TRACK);
  return url;
}

static bool fetchJsonByUrl(JsonDocument& doc, WiFiClient& client, const String& url, const char* label) {
  HTTPClient http;
  http.setTimeout(15000);
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  http.addHeader("Accept-Encoding", "identity");
#if SUPPORT_OTA_V2 && OTA2_NO_CACHE_HEADERS
  http.addHeader("Cache-Control", "no-cache, no-store, must-revalidate");
  http.addHeader("Pragma", "no-cache");
  http.addHeader("Expires", "0");
#endif
  if (!http.begin(client, url)) {
    logError(String("Failed to begin ") + label + " request");
    return false;
  }
  int code = http.GET();
  if (code != 200) {
    logError(String("Failed to GET ") + label + ": HTTP " + String(code));
    logError(String(label) + " URL: " + url);
    http.end();
    return false;
  }
  String payload = http.getString();
  http.end();
  if (payload.length() == 0) {
    logError(String(label) + " body is empty");
    return false;
  }
  DeserializationError err = deserializeJson(doc, payload);
  if (err) {
    logError(String(label) + " JSON parse error: " + err.c_str());
    logError(String(label) + " size: " + String(payload.length()));
    String preview = payload.substring(0, 200);
    logError(String(label) + " preview: " + preview);
    return false;
  }
  return true;
}

// Fetch the channel JSON for an arbitrary productId/channel. Used both by
// the device's per-product OTA loop (productId == PRODUCT_ID) and by the
// nextgen-bootstrap firmware (productId chosen by the operator at first
// flash). Caller is responsible for any product-specific logging since
// bootstrap has no grid/displaySettings to query.
static bool fetchOta2Channel(JsonDocument& doc, WiFiClient& client,
                             const String& productId, const String& channel) {
  const String url = buildOta2ChannelUrl(productId, channel);
  logDebug(String("OTA product: ") + productId);
  logDebug("OTA channel URL: " + url);
  return fetchJsonByUrl(doc, client, url, "channel info");
}

static bool fetchOta2Artifact(JsonDocument& doc, WiFiClient& client, const String& url) {
  logDebug("OTA artifact URL: " + url);
  return fetchJsonByUrl(doc, client, url, "artifact manifest");
}

static std::vector<int> parseVersionCore(const String& version) {
  std::vector<int> parts;
  int current = 0;
  bool inNumber = false;
  for (size_t i = 0; i < version.length(); ++i) {
    const char c = version[i];
    if (std::isdigit(static_cast<unsigned char>(c))) {
      current = (current * 10) + (c - '0');
      inNumber = true;
      continue;
    }
    if (c == '.') {
      if (inNumber) {
        parts.push_back(current);
        current = 0;
        inNumber = false;
      }
      continue;
    }
    break;
  }
  if (inNumber) parts.push_back(current);
  return parts;
}

static bool isVersionNewer(const String& remote, const String& current) {
  if (remote == current) return false;
  const std::vector<int> a = parseVersionCore(remote);
  const std::vector<int> b = parseVersionCore(current);
  const size_t n = std::max(a.size(), b.size());
  for (size_t i = 0; i < n; ++i) {
    const int av = (i < a.size()) ? a[i] : 0;
    const int bv = (i < b.size()) ? b[i] : 0;
    if (av != bv) return av > bv;
  }
  // Same numeric core but different full string (e.g. suffix change) -> update.
  return true;
}

#ifndef WORDCLOCK_BOOTSTRAP
#include "led_controller.h"
#endif

// Keeps the supply as steady as possible while flash is written: LEDs off and
// the transmitter turned down. Nested use is fine, the outermost one restores.
static int g_quietDepth = 0;
static wifi_power_t g_quietSavedPower = WIFI_POWER_19_5dBm;

static void setUpdateTxPower(int quarterDbm) {
  // Never louder than the clock was set to.
  WiFi.setTxPower((wifi_power_t)std::min(quarterDbm, (int)g_quietSavedPower));
}

// Emergency brake: the RTC watchdog resets the whole chip when an update makes no
// progress. It runs on its own clock, so it also works when both cores or the
// flash are stuck, and nobody has to pull the plug.
static const uint32_t UPDATE_BRAKE_MS = 120000;
static wdt_hal_context_t g_brake;

static void brakeStart() {
  wdt_hal_init(&g_brake, WDT_RWDT, 0, false);
  const uint32_t ticks = (uint32_t)((uint64_t)UPDATE_BRAKE_MS * rtc_clk_slow_freq_get_hz() / 1000);
  wdt_hal_write_protect_disable(&g_brake);
  wdt_hal_config_stage(&g_brake, WDT_STAGE0, ticks, WDT_STAGE_ACTION_RESET_RTC);
  wdt_hal_enable(&g_brake);
  wdt_hal_write_protect_enable(&g_brake);
}

static void brakeFeed() {
  if (g_quietDepth == 0) return;
  wdt_hal_write_protect_disable(&g_brake);
  wdt_hal_feed(&g_brake);
  wdt_hal_write_protect_enable(&g_brake);
}

static void brakeStop() {
  wdt_hal_write_protect_disable(&g_brake);
  wdt_hal_disable(&g_brake);
  wdt_hal_write_protect_enable(&g_brake);
}

static void flashProgress(size_t done, size_t total) {
  BOOT_EMIT_PROGRESS(done, total);
  brakeFeed();
  delay(1);
}

void updateQuietBegin() {
  if (g_quietDepth++ > 0) return;
  brakeStart();
#ifndef WORDCLOCK_BOOTSTRAP
  setLedsSuspended(true);
#endif
  g_quietSavedPower = WiFi.getTxPower();
  setUpdateTxPower(UPDATE_TX_POWER_START);
  // Runs after every 4 kB. The update task never blocks while the download is
  // faster than the flash, which starves the idle task, and on core 0 that
  // trips the 5 s watchdog halfway through the write.
  Update.onProgress(flashProgress);
}

void updateQuietEnd() {
  if (g_quietDepth == 0 || --g_quietDepth > 0) return;
  brakeStop();
  WiFi.setTxPower(g_quietSavedPower);
#ifndef WORDCLOCK_BOOTSTRAP
  setLedsSuspended(false);
#endif
}

struct UpdateQuiet {
  UpdateQuiet() { updateQuietBegin(); }
  ~UpdateQuiet() { updateQuietEnd(); }
};

// Between attempts: the link may have dropped, on a lower power in particular.
static void waitForWifi(uint32_t timeoutMs, bool reconnect = true) {
  const uint32_t start = millis();
  // The main loop may be the one waiting here, so nobody else reconnects.
  if (reconnect && WiFi.status() != WL_CONNECTED) WiFi.reconnect();
  while (WiFi.status() != WL_CONNECTED && millis() - start < timeoutMs) delay(100);
}

// Update.writeStream() only gives up on a silent connection after 300 reads that
// each wait out the 15 s stream timeout: 75 minutes with the LEDs off. Seen as a
// clock that stayed dark and off the network after an update (2026-12-17).
static const uint32_t DOWNLOAD_STALL_MS = 20000;
static const uint32_t DOWNLOAD_MAX_MS = 300000;

using ImageSink = std::function<size_t(uint8_t*, size_t)>;

static size_t downloadTo(WiFiClient& stream, size_t total, const ImageSink& sink) {
  std::unique_ptr<uint8_t[]> buf(new (std::nothrow) uint8_t[4096]);
  if (!buf) {
    logError("❌ Update: out of memory");
    return 0;
  }
  size_t done = 0;
  const uint32_t start = millis();
  uint32_t lastData = start;
  while (done < total) {
    if (millis() - start > DOWNLOAD_MAX_MS) {
      logWarn("📶 Download too slow, stopped");
      break;
    }
    const int avail = stream.available();
    const int got = avail > 0 ? stream.read(buf.get(), std::min({(size_t)avail, (size_t)4096, total - done})) : 0;
    if (got > 0) {
      const size_t put = sink(buf.get(), got);
      done += put;
      if (put != (size_t)got) break;
      lastData = millis();
      continue;
    }
    if (!stream.connected()) {
      logWarn("📶 Connection lost during the download");
      break;
    }
    if (millis() - lastData > DOWNLOAD_STALL_MS) {
      logWarn("📶 No data for " + String(DOWNLOAD_STALL_MS / 1000) + " s, download stopped");
      break;
    }
    delay(5);
  }
  return done;
}

// Opens an image for download. Returns its size, or 0 after logging why not.
static int openImage(HTTPClient& http, WiFiClient& client, const String& url, int expectedSize, const char* what) {
  brakeFeed();
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  http.setTimeout(15000);
#if SUPPORT_OTA_V2 && OTA2_NO_CACHE_HEADERS
  http.addHeader("Cache-Control", "no-cache, no-store, must-revalidate");
  http.addHeader("Pragma", "no-cache");
  http.addHeader("Expires", "0");
#endif
  if (!http.begin(client, url)) {
    logError(String("❌ ") + what + ": http.begin failed");
    return 0;
  }
  const int code = http.GET();
  const int length = code == 200 ? http.getSize() : 0;
  if (code != 200) {
    logError(String("❌ ") + what + " download failed: HTTP " + code);
  } else if (length <= 0 || (expectedSize > 0 && length != expectedSize)) {
    logError(String("❌ ") + what + " has the wrong size: " + length + "/" + expectedSize);
  } else {
    return length;
  }
  http.end();
  return 0;
}

static size_t writeToUpdate(uint8_t* data, size_t len) { return Update.write(data, len); }

static FlashAttempt performHttpOtaOnce(const String& firmwareUrl, WiFiClient& client) {
  HTTPClient http;
  const int contentLength = openImage(http, client, firmwareUrl, 0, "Firmware");
  if (contentLength == 0) return FlashAttempt::DownloadFailed;

  if (!Update.begin(contentLength)) {
    logError("❌ Update.begin() failed");
    http.end();
    return FlashAttempt::WriteFailed;
  }

  const size_t written = downloadTo(http.getStream(), contentLength, writeToUpdate);
  http.end();

  // Read before abort() replaces it.
  const uint8_t err = Update.getError();
  const bool writeError = err == UPDATE_ERROR_WRITE || err == UPDATE_ERROR_ERASE;
  if (written != (size_t)contentLength) {
    logError("❌ Incomplete write: " + String(written) + "/" + String(contentLength));
    Update.abort();
    return writeError ? FlashAttempt::WriteFailed : FlashAttempt::DownloadFailed;
  }
  if (!Update.end()) {
    // The chip checks the checksum and hash of what is in flash here, so this is
    // where a bad write shows. The running firmware stays active.
    logError(String("❌ Update.end() failed: ") + Update.errorString());
    return FlashAttempt::WriteFailed;
  }
  if (!Update.isFinished()) {
    logError("❌ Update not finished");
    return FlashAttempt::WriteFailed;
  }
  return FlashAttempt::Ok;
}

// Writing flash can leave bytes unwritten, seen on clocks with a weak supply.
// Another attempt often gets it right.
static const int FLASH_WRITE_ATTEMPTS = 3;

static void logUpdateGaveUp(const char* what, FlashAttempt last) {
  if (last == FlashAttempt::DownloadFailed) {
    logError(String("❌ ") + what + " could not be downloaded in " + FLASH_WRITE_ATTEMPTS + " attempts");
    return;
  }
  logError(String("❌ ") + what + " could not be written correctly in " + FLASH_WRITE_ATTEMPTS +
           " attempts. Check the charger and use a short USB cable, then try again");
}

static void clearStageNote();

static bool performHttpOta(const String& firmwareUrl, WiFiClient& client) {
  clearStageNote();  // the firmware goes to the slot a staged filesystem sits in
  UpdateQuiet quiet;
  int txPower = UPDATE_TX_POWER_START;
  FlashAttempt last = FlashAttempt::Ok;
  for (int attempt = 1; attempt <= FLASH_WRITE_ATTEMPTS; ++attempt) {
    if (attempt > 1) {
      logWarn(String("🔁 Firmware update, attempt ") + attempt + "/" + FLASH_WRITE_ATTEMPTS);
      txPower = nextUpdateTxPower(txPower, last);
      setUpdateTxPower(txPower);
      delay(1000);
      waitForWifi(30000);
    }
    last = performHttpOtaOnce(firmwareUrl, client);
    if (last == FlashAttempt::Ok) return true;
  }
  logUpdateGaveUp("Firmware", last);
  return false;
}

static const esp_partition_t* filesystemPartition() {
  return esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, nullptr);
}

struct Sha256 {
  mbedtls_md_context_t ctx;
  bool ok;
  Sha256() {
    mbedtls_md_init(&ctx);
    ok = mbedtls_md_setup(&ctx, mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), 0) == 0 && mbedtls_md_starts(&ctx) == 0;
  }
  ~Sha256() { mbedtls_md_free(&ctx); }
  void add(const uint8_t* data, size_t len) { ok = ok && mbedtls_md_update(&ctx, data, len) == 0; }
  // Empty when anything went wrong.
  String hex() {
    uint8_t digest[32] = {};
    if (!ok || mbedtls_md_finish(&ctx, digest) != 0) return "";
    char out[65];
    for (int i = 0; i < 32; ++i) snprintf(out + i * 2, 3, "%02x", digest[i]);
    return out;
  }
};

// Reads a partition back and compares it with a hash. For the filesystem this is
// only meaningful before the new image is mounted: littlefs writes to it.
static bool partitionMatches(const esp_partition_t* part, size_t size, const String& sha256) {
  const size_t CHUNK = 4096;
  std::unique_ptr<uint8_t[]> buf(new (std::nothrow) uint8_t[CHUNK]);
  if (!part || !buf || size == 0 || size > part->size || sha256.isEmpty()) return false;
  Sha256 sha;
  for (size_t pos = 0; sha.ok && pos < size; pos += CHUNK) {
    const size_t len = std::min(CHUNK, size - pos);
    sha.ok = esp_partition_read(part, pos, buf.get(), len) == ESP_OK;
    sha.add(buf.get(), len);
    if (pos % (64 * CHUNK) == 0) {  // 3 MB: let the other tasks run
      brakeFeed();
      delay(1);
    }
  }
  return sha256.equalsIgnoreCase(sha.hex());
}

static const char* OTA_NVS_NAMESPACE = "wc_ota";
static const char* NVS_FS_VERIFIED = "fs_ok_ver";
static const char* NVS_FS_RETRIED = "fs_retry_ver";

static String readOtaNvs(const char* key) {
  Preferences prefs;
  // Read-write: a read-only begin() logs an error while the namespace is new.
  if (!prefs.begin(OTA_NVS_NAMESPACE, false)) return "";
  const String v = prefs.isKey(key) ? prefs.getString(key, "") : String("");
  prefs.end();
  return v;
}

static bool writeOtaNvs(const char* key, const String& value) {
  Preferences prefs;
  if (!prefs.begin(OTA_NVS_NAMESPACE, false)) return false;
  const bool ok = prefs.putString(key, value) == value.length();
  prefs.end();
  return ok && readOtaNvs(key) == value;
}

static void removeOtaNvs(const char* key) {
  Preferences prefs;
  if (!prefs.begin(OTA_NVS_NAMESPACE, false)) return;
  if (prefs.isKey(key)) prefs.remove(key);
  prefs.end();
}

#ifdef WORDCLOCK_BOOTSTRAP

// Bootstrap has nothing to lose in the filesystem and its page follows the
// install over Wi-Fi, so it writes straight into place.
static void clearStageNote() {}

static FlashAttempt performFilesystemUpdate(const String& fsUrl, int expectedSize, WiFiClient& client) {
  HTTPClient http;
  const int contentLength = openImage(http, client, fsUrl, expectedSize, "Filesystem");
  if (contentLength == 0) return FlashAttempt::DownloadFailed;

  if (!Update.begin(contentLength, U_SPIFFS)) {
    logError("❌ Update.begin(U_SPIFFS) failed");
    http.end();
    return FlashAttempt::WriteFailed;
  }
  const size_t written = downloadTo(http.getStream(), contentLength, writeToUpdate);
  http.end();

  // Read before abort() replaces it.
  const uint8_t err = Update.getError();
  const bool writeError = err == UPDATE_ERROR_WRITE || err == UPDATE_ERROR_ERASE;
  if (written != (size_t)contentLength) {
    logError("❌ Filesystem write incomplete: " + String(written) + "/" + String(contentLength));
    Update.abort();
    return writeError ? FlashAttempt::WriteFailed : FlashAttempt::DownloadFailed;
  }
  if (!Update.end(true)) {
    logError(String("❌ Filesystem Update.end() failed: ") + Update.errorString());
    return FlashAttempt::WriteFailed;
  }
  return Update.isFinished() ? FlashAttempt::Ok : FlashAttempt::WriteFailed;
}

static bool putFilesystem(const String& url, int size, const String& sha256, const String&, WiFiClient& client) {
  FS_IMPL.end();
  UpdateQuiet quiet;
  int txPower = UPDATE_TX_POWER_START;
  FlashAttempt last = FlashAttempt::Ok;
  for (int attempt = 1; attempt <= FLASH_WRITE_ATTEMPTS; ++attempt) {
    if (attempt > 1) {
      logWarn(String("🔁 Filesystem update, attempt ") + attempt + "/" + FLASH_WRITE_ATTEMPTS);
      txPower = nextUpdateTxPower(txPower, last);
      setUpdateTxPower(txPower);
      delay(1000);
      waitForWifi(30000);
    }
    last = performFilesystemUpdate(url, size, client);
    if (last != FlashAttempt::Ok) continue;
    if (sha256.isEmpty() || partitionMatches(filesystemPartition(), size, sha256)) return true;
    last = FlashAttempt::WriteFailed;
    logError("❌ Filesystem in flash differs from the published one");
  }
  logUpdateGaveUp("Filesystem", last);
  return false;
}

#else

// A new filesystem first goes to the app slot that is not running (4 MB, the
// image is 3 MB) and is checked there. Until that is done the pages in use are
// not touched, so a lost connection costs nothing. Only then is it copied into
// place, with Wi-Fi off. The note in NVS lets the next boot finish a copy that
// was interrupted, without downloading again.
static const char* NVS_STAGE_SHA = "st_sha";
static const char* NVS_STAGE_VERSION = "st_ver";
static const char* NVS_STAGE_SIZE = "st_size";
static const char* NVS_STAGE_TRIES = "st_try";

static void clearStageNote() { removeOtaNvs(NVS_STAGE_SHA); }

// The hash goes last: without it there is no note.
static bool writeStageNote(const String& version, size_t size, const String& sha256) {
  clearStageNote();
  return writeOtaNvs(NVS_STAGE_VERSION, version) && writeOtaNvs(NVS_STAGE_SIZE, String(size)) &&
         writeOtaNvs(NVS_STAGE_TRIES, "0") && writeOtaNvs(NVS_STAGE_SHA, sha256);
}

static FlashAttempt stageFilesystemOnce(const String& url, int expectedSize, const String& expectedSha,
                                        const esp_partition_t* slot, String& stagedSha, WiFiClient& client) {
  std::unique_ptr<uint8_t[]> page(new (std::nothrow) uint8_t[SPI_FLASH_SEC_SIZE]);
  if (!page) {
    logError("❌ Update: out of memory");
    return FlashAttempt::WriteFailed;
  }
  HTTPClient http;
  const int size = openImage(http, client, url, expectedSize, "Filesystem");
  if (size == 0) return FlashAttempt::DownloadFailed;

  Sha256 sha;
  size_t pos = 0, fill = 0;
  bool writeError = false;
  const size_t got = downloadTo(http.getStream(), size, [&](uint8_t* data, size_t len) -> size_t {
    sha.add(data, len);
    for (size_t used = 0; used < len;) {
      const size_t n = std::min(len - used, (size_t)SPI_FLASH_SEC_SIZE - fill);
      memcpy(page.get() + fill, data + used, n);
      fill += n;
      used += n;
      if (fill < SPI_FLASH_SEC_SIZE && pos + fill < (size_t)size) continue;
      if ((pos % SPI_FLASH_BLOCK_SIZE == 0 &&
           esp_partition_erase_range(slot, pos, SPI_FLASH_BLOCK_SIZE) != ESP_OK) ||
          esp_partition_write(slot, pos, page.get(), fill) != ESP_OK) {
        writeError = true;
        return 0;
      }
      pos += fill;
      fill = 0;
      flashProgress(pos, size);
    }
    return len;
  });
  http.end();

  if (got != (size_t)size) {
    logError("❌ Filesystem download incomplete: " + String(got) + "/" + String(size));
    return writeError ? FlashAttempt::WriteFailed : FlashAttempt::DownloadFailed;
  }
  stagedSha = sha.hex();
  if (expectedSha.length() && !expectedSha.equalsIgnoreCase(stagedSha)) {
    logError("❌ Filesystem download differs from the published one");
    return FlashAttempt::DownloadFailed;
  }
  if (!partitionMatches(slot, size, stagedSha)) {
    logError("❌ Filesystem was not stored correctly");
    return FlashAttempt::WriteFailed;
  }
  return FlashAttempt::Ok;
}

static bool copyStagedOnce(const esp_partition_t* slot, const esp_partition_t* fs, size_t size, const String& sha256) {
  const size_t CHUNK = SPI_FLASH_SEC_SIZE;
  std::unique_ptr<uint8_t[]> from(new (std::nothrow) uint8_t[CHUNK]);
  std::unique_ptr<uint8_t[]> have(new (std::nothrow) uint8_t[CHUNK]);
  if (!from || !have) return false;
  for (size_t block = 0; block < size; block += SPI_FLASH_BLOCK_SIZE) {
    const size_t end = std::min(size, block + SPI_FLASH_BLOCK_SIZE);
    // Blocks that are right already stay as they are: after an interruption, or
    // on another attempt, only the rest is written.
    bool same = true;
    for (size_t pos = block; same && pos < end; pos += CHUNK) {
      const size_t len = std::min(CHUNK, end - pos);
      if (esp_partition_read(slot, pos, from.get(), len) != ESP_OK ||
          esp_partition_read(fs, pos, have.get(), len) != ESP_OK) {
        return false;
      }
      same = memcmp(from.get(), have.get(), len) == 0;
    }
    if (!same) {
      if (esp_partition_erase_range(fs, block, SPI_FLASH_BLOCK_SIZE) != ESP_OK) return false;
      for (size_t pos = block; pos < end; pos += CHUNK) {
        const size_t len = std::min(CHUNK, end - pos);
        if (esp_partition_read(slot, pos, from.get(), len) != ESP_OK ||
            esp_partition_write(fs, pos, from.get(), len) != ESP_OK) {
          return false;
        }
        flashProgress(pos + len, size);
      }
    }
    brakeFeed();
    delay(1);
  }
  return partitionMatches(fs, size, sha256);
}

static bool copyStaged(const esp_partition_t* slot, size_t size, const String& sha256) {
  for (int attempt = 1; attempt <= FLASH_WRITE_ATTEMPTS; ++attempt) {
    if (attempt > 1) logWarn(String("🔁 Filesystem copy, attempt ") + attempt + "/" + FLASH_WRITE_ATTEMPTS);
    if (copyStagedOnce(slot, filesystemPartition(), size, sha256)) return true;
  }
  return false;
}

// Downloads and checks the image, then copies it. False leaves either the old
// filesystem in use, or a note for the next boot.
static bool putFilesystem(const String& url, int size, const String& sha256, const String& version,
                          WiFiClient& client) {
  const esp_partition_t* slot = esp_ota_get_next_update_partition(nullptr);
  const esp_partition_t* fs = filesystemPartition();
  if (!slot || !fs || size <= 0 || (size_t)size > slot->size || (size_t)size > fs->size) {
    logError("❌ Filesystem does not fit: " + String(size));
    return false;
  }
  UpdateQuiet quiet;
  clearStageNote();
  String stagedSha;
  int txPower = UPDATE_TX_POWER_START;
  FlashAttempt last = FlashAttempt::WriteFailed;
  for (int attempt = 1; attempt <= FLASH_WRITE_ATTEMPTS; ++attempt) {
    if (attempt > 1) {
      logWarn(String("🔁 Filesystem update, attempt ") + attempt + "/" + FLASH_WRITE_ATTEMPTS);
      txPower = nextUpdateTxPower(txPower, last);
      setUpdateTxPower(txPower);
      delay(1000);
      waitForWifi(30000);
    }
    last = stageFilesystemOnce(url, size, sha256, slot, stagedSha, client);
    if (last == FlashAttempt::Ok) break;
  }
  if (last != FlashAttempt::Ok) {
    logUpdateGaveUp("Filesystem", last);
    logInfo("ℹ️ The current web pages stay in use");
    return false;
  }
  if (!writeStageNote(version, size, stagedSha)) logWarn("⚠️ Could not note the staged filesystem");
  logInfo("📦 Filesystem downloaded and checked, copying it into place");

  // From here the old filesystem is gone.
  logPauseFileSink();
  g_fsMountBlocked = true;
  FS_IMPL.end();
  client.stop();
  pauseWifiForUpdate();
  const bool copied = copyStaged(slot, size, stagedSha);
  resumeWifiAfterUpdate();
  waitForWifi(30000, false);
  if (!copied) logUpdateGaveUp("Filesystem", FlashAttempt::WriteFailed);
  return copied;
}

void finishStagedFilesystem() {
  const String sha256 = readOtaNvs(NVS_STAGE_SHA);
  if (sha256.isEmpty()) return;
  const String version = readOtaNvs(NVS_STAGE_VERSION);
  const size_t size = readOtaNvs(NVS_STAGE_SIZE).toInt();
  const int tries = readOtaNvs(NVS_STAGE_TRIES).toInt();
  const esp_partition_t* slot = esp_ota_get_next_update_partition(nullptr);
  UpdateQuiet quiet;
  // Counted before the copy, so a copy that keeps crashing ends as well.
  if (tries >= MAX_INTERRUPTED_UPDATES || !writeOtaNvs(NVS_STAGE_TRIES, String(tries + 1)) ||
      !partitionMatches(slot, size, sha256)) {
    logWarn("⚠️ Staged filesystem cannot be used, it will be downloaded again");
    clearStageNote();
    return;
  }
  logWarn("📦 Finishing the filesystem update that was interrupted");
  if (!copyStaged(slot, size, sha256)) return;
  if (FS_IMPL.begin(false) && version.length()) {
    writeFsImageVersion(version);
    writeOtaNvs(NVS_FS_VERIFIED, version);
  }
  clearStageNote();
  logInfo("✅ Filesystem updated and verified");
}

#endif

// Writes the filesystem, reads it back, and only then mounts and marks it.
// Returns true when the new filesystem is verified and in use.
static bool installFilesystem(const String& url, int size, const String& sha256,
                              const String& version, WiFiClient& client) {
  const bool written = putFilesystem(url, size, sha256, version, client);
  // The raw write replaces the littlefs partition underneath any live mount.
  // Writing through that stale mount afterwards (the version marker, the log
  // file sink) corrupted the fresh image and wedged littlefs on a field clock
  // (2026-08-25). So the mount is dropped and the file sink silenced before the
  // write, and the new image is mounted fresh before anything touches it again.
  const bool mounted = FS_IMPL.begin(false);
  g_fsMountBlocked = false;
  logResumeFileSink();

  if (!written) return false;  // no marker, so the next check tries again
  if (!mounted) {
    logError("❌ Filesystem written but remount failed");
    return false;
  }
  if (version.length()) {
    writeFsImageVersion(version);
    if (sha256.length()) writeOtaNvs(NVS_FS_VERIFIED, version);
  }
  clearStageNote();
  logInfo(sha256.isEmpty() ? "✅ Filesystem updated" : "✅ Filesystem updated and verified");
  return true;
}

#if SUPPORT_OTA_V2 == 0
static JsonVariant selectChannelBlock(JsonDocument& doc, const String& requested, String& selected) {
  selected = requested;
  JsonVariant channels = doc["channels"];
  if (channels.is<JsonObject>()) {
    JsonVariant blk = channels[requested];
    if (!blk.isNull()) return blk;
    blk = channels["stable"];
    if (!blk.isNull()) {
      selected = "stable";
      return blk;
    }
  }
  return JsonVariant(); // empty -> legacy/top-level (keep selected as requested)
}

static bool parseFiles(JsonVariantConst jfiles, std::vector<FileEntry>& out) {
  JsonArrayConst arr = jfiles.as<JsonArrayConst>();
  if (arr.isNull()) return false;
  for (JsonObjectConst v : arr) {
    FileEntry e;
    e.path = v["path"] | "";
    e.url  = v["url"]  | "";
    e.sha256 = v["sha256"] | "";
    if (e.path.length() && e.url.length()) out.push_back(e);
  }
  return true;
}

static bool isHtmlFileHealthy(const char* path) {
  File f = FS_IMPL.open(path, "r");
  if (!f) return false;
  size_t size = f.size();
  if (size < 64) { f.close(); return false; }

  const size_t headLen = std::min<size_t>(256, size);
  char headBuf[257] = {0};
  size_t headRead = f.readBytes(headBuf, headLen);
  headBuf[headRead] = '\0';
  if (std::strstr(headBuf, "<!DOCTYPE html") == nullptr) {
    f.close();
    return false;
  }

  const size_t tailLen = std::min<size_t>(256, size);
  if (size > tailLen) {
    f.seek(size - tailLen, SeekSet);
  } else {
    f.seek(0, SeekSet);
  }
  char tailBuf[257] = {0};
  size_t tailRead = f.readBytes(tailBuf, tailLen);
  tailBuf[tailRead] = '\0';
  f.close();
  return std::strstr(tailBuf, "</html>") != nullptr;
}

static bool areUiFilesHealthy() {
  for (const char* name : UI_FILES) {
    String path = "/" + String(name);
    if (!isHtmlFileHealthy(path.c_str())) return false;
  }
  return true;
}

void syncUiFilesFromConfiguredVersion() {
#if SUPPORT_OTA_V2
  logInfo("UI sync is legacy-only; skipping (OTA2 enabled).");
  return;
#endif
  logInfo("🔍 Checking UI files (configured version)...");
  if (!FS_IMPL.begin(true)) {
    logError("FS mount failed");
    return;
  }

  const String targetVersion = UI_VERSION;
  if (targetVersion.isEmpty()) {
    logError("UI_VERSION is empty; skipping UI sync.");
    return;
  }
  const String currentVersion = readFsVersion();
  if (currentVersion == targetVersion) {
    if (areUiFilesHealthy()) {
      logInfo("UI up-to-date (configured version match).");
      return;
    }
    logWarn("UI version matches but files look invalid; re-syncing.");
  }

  std::unique_ptr<WiFiClientSecure> client(new WiFiClientSecure());
  client->setInsecure();

  bool ok = true;
  for (const char* name : UI_FILES) {
    const String url = String("https://raw.githubusercontent.com/lumetric-io/Wordclock/v") + targetVersion + "/data/" + name;
    const String path = "/" + String(name);
    if (!downloadToFs(url, path, *client)) {
      ok = false;
    }
  }

  if (ok) {
    writeFsVersion(targetVersion);
    logInfo("✅ UI files synced from configured version.");
  } else {
    logError("⚠️ Some UI files failed (configured version).");
  }
}

void syncFilesFromManifest() {
#if SUPPORT_OTA_V2
  logInfo("UI sync is legacy-only; skipping (OTA2 enabled).");
  return;
#endif
  logInfo("🔍 Checking UI files…");
  if (!FS_IMPL.begin(true)) {
    logError("FS mount failed");
    return;
  }

  std::unique_ptr<WiFiClientSecure> client(new WiFiClientSecure());
  client->setInsecure();

  String requestedChannel = normalizeChannel(displaySettings.getUpdateChannel());

  JsonDocument doc;
  if (!fetchManifest(doc, *client, requestedChannel)) return;
  String selectedChannel;
  JsonVariant channelBlock = selectChannelBlock(doc, requestedChannel, selectedChannel);
  if (requestedChannel != selectedChannel) {
    logDebug(String("Manifest channel fallback: requested ") + requestedChannel + " -> using " + selectedChannel);
  } else {
    logDebug(String("Manifest channel: ") + selectedChannel);
  }
  if (!channelBlock.isNull() && channelBlock["release_notes"].is<const char*>()) {
    logDebug(String("Release notes (") + selectedChannel + "): " + channelBlock["release_notes"].as<const char*>());
  }

  String manifestVersion;
  if (!channelBlock.isNull()) {
    if (channelBlock["ui_version"].is<const char*>()) manifestVersion = channelBlock["ui_version"].as<const char*>();
    else if (channelBlock["version"].is<const char*>()) manifestVersion = channelBlock["version"].as<const char*>();
  }
  if (manifestVersion.isEmpty()) {
    manifestVersion = doc["ui_version"].is<const char*>() ? String(doc["ui_version"].as<const char*>())
                       : (doc["version"].is<const char*>() ? String(doc["version"].as<const char*>()) : String(""));
  }
  const String currentFsVer = readFsVersion();

  if (manifestVersion.length() && manifestVersion == currentFsVer) {
    if (areUiFilesHealthy()) {
      logInfo("UI up-to-date (version match).");
      return;
    }
    logWarn("UI version matches but files look invalid; re-syncing.");
  }

  std::vector<FileEntry> files;
  JsonVariantConst fileList;
  if (!channelBlock.isNull() && channelBlock["files"].is<JsonArray>()) {
    fileList = channelBlock["files"];
  } else if (doc["files"].is<JsonArray>()) {
    fileList = doc["files"];
  }

  if (!fileList.isNull() && parseFiles(fileList, files) && !files.empty()) {
    bool ok = true;
    for (const auto& e : files) {
      if (!downloadToFs(e.url, e.path, *client)) { ok = false; }
    }
    if (ok && manifestVersion.length()) writeFsVersion(manifestVersion);
    logInfo(ok ? "✅ UI files synced." : "⚠️ Some UI files failed.");
  } else {
    logInfo("No file list in manifest; skipping UI sync.");
  }
}

static void checkForFirmwareUpdateLegacy() {
  logInfo("🔍 Checking for new firmware...");
  ledEventPulse(LedEvent::FirmwareCheck);

  std::unique_ptr<WiFiClientSecure> client(new WiFiClientSecure());
  client->setInsecure();

  String requestedChannel = normalizeChannel(displaySettings.getUpdateChannel());

  JsonDocument doc;
  if (!fetchManifest(doc, *client, requestedChannel)) return;
  String selectedChannel;
  JsonVariant channelBlock = selectChannelBlock(doc, requestedChannel, selectedChannel);
  if (requestedChannel != selectedChannel) {
    logDebug(String("Manifest channel fallback: requested ") + requestedChannel + " -> using " + selectedChannel);
  } else {
    logDebug(String("Manifest channel: ") + selectedChannel);
  }

  JsonVariant firmwareBlock;
  if (!channelBlock.isNull()) {
    firmwareBlock = channelBlock["firmware"];
  }

  String remoteVersion;
  if (!firmwareBlock.isNull()) {
    if (firmwareBlock["version"].is<const char*>()) {
      remoteVersion = firmwareBlock["version"].as<const char*>();
    }
  }
  if (remoteVersion.isEmpty() && !channelBlock.isNull() && channelBlock["version"].is<const char*>()) {
    remoteVersion = channelBlock["version"].as<const char*>();
  }
  if (remoteVersion.isEmpty()) {
    remoteVersion = doc["firmware"]["version"].is<const char*>() ? String(doc["firmware"]["version"].as<const char*>())
                   : (doc["version"].is<const char*>() ? String(doc["version"].as<const char*>()) : String(""));
  }

  String fwUrl;
  if (!firmwareBlock.isNull()) {
    if (firmwareBlock.is<const char*>()) fwUrl = firmwareBlock.as<const char*>();
    else if (firmwareBlock["url"].is<const char*>()) fwUrl = firmwareBlock["url"].as<const char*>();
  }
  if (fwUrl.isEmpty()) {
    fwUrl = doc["firmware"].is<const char*>() ? String(doc["firmware"].as<const char*>())
           : (doc["firmware"]["url"].is<const char*>() ? String(doc["firmware"]["url"].as<const char*>())
           : "");
  }

  if (!fwUrl.length()) {
    logError("❌ Firmware URL missing");
    return;
  }

  logInfo("ℹ️ Remote version: " + remoteVersion);
  if (remoteVersion == FIRMWARE_VERSION) {
    logInfo("✅ Firmware already latest (" + String(FIRMWARE_VERSION) + ")");
    ledEventStop(LedEvent::FirmwareAvailable);
    syncFilesFromManifest();
    return;
  }
  ledEventStart(LedEvent::FirmwareAvailable);

  HTTPClient http;
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  http.setTimeout(15000);
  if (!http.begin(*client, fwUrl)) {
    logError("❌ http.begin failed");
    ledEventStop(LedEvent::FirmwareAvailable);
    return;
  }
  int code = http.GET();
  if (code != 200) {
    logError("❌ Firmware download failed: HTTP " + String(code));
    http.end();
    ledEventStop(LedEvent::FirmwareAvailable);
    return;
  }

  int contentLength = http.getSize();
  if (contentLength <= 0) {
    logError("❌ Invalid firmware size");
    http.end();
    ledEventStop(LedEvent::FirmwareAvailable);
    return;
  }

  if (!Update.begin(contentLength)) {
    logError("❌ Update.begin() failed");
    http.end();
    ledEventStop(LedEvent::FirmwareAvailable);
    return;
  }

  ledEventStop(LedEvent::FirmwareAvailable);
  ledEventStart(LedEvent::FirmwareDownloading);

  WiFiClient& stream = http.getStream();
  size_t written = Update.writeStream(stream);
  http.end();

  if (written != (size_t)contentLength) {
    logError("❌ Incomplete write: " + String(written) + "/" + String(contentLength));
    Update.abort();
    ledEventStop(LedEvent::FirmwareDownloading);
    return;
  }
  if (!Update.end()) {
    logError("❌ Update.end() failed");
    ledEventStop(LedEvent::FirmwareDownloading);
    return;
  }
  if (Update.isFinished()) {
    logInfo("✅ Firmware updated, rebooting...");
    ledEventStop(LedEvent::FirmwareDownloading);
    ledEventStart(LedEvent::FirmwareApplying);
    delay(500);
    safeRestart();
  } else {
    logError("❌ Update not finished");
    ledEventStop(LedEvent::FirmwareDownloading);
  }
}

#endif

#ifndef WORDCLOCK_BOOTSTRAP
// Per-device OTA loop: depends on displaySettings (channel selection) and
// grid_layout (debug log only). Excluded from the bootstrap build because
// bootstrap doesn't link those singletons.
static const char* NVS_TRY_VERSION = "try_ver";
static const char* NVS_TRY_COUNT = "try_n";

// Counts updates that did not get to an end, good or bad.
struct InterruptedUpdateCount {
  const String version;
  const int before;
  bool started = false;
  InterruptedUpdateCount(const String& v, int n) : version(v), before(n) {}
  ~InterruptedUpdateCount() { end(); }
  void begin() {
    if (started) return;
    started = writeOtaNvs(NVS_TRY_VERSION, version) && writeOtaNvs(NVS_TRY_COUNT, String(before + 1));
  }
  void end() {
    if (started) removeOtaNvs(NVS_TRY_COUNT);
    started = false;
  }
};

// How the check that is running ends, for update_status.h. It starts as Failed
// in checkForFirmwareUpdate() and only the ways out that reached a verdict say
// otherwise, so a return added later reports a failure until somebody decides
// what it is, never a clean bill.
static UpdateCheckResult g_checkResult = UpdateCheckResult::Failed;

static void checkForFirmwareUpdateV2(bool atBoot) {
  logInfo("🔍 Checking for new firmware...");
  ledEventPulse(LedEvent::FirmwareCheck);

  std::unique_ptr<WiFiClient> client(new WiFiClient());

  String requestedChannel = normalizeChannel(displaySettings.getUpdateChannel());

  const GridVariantInfo* info = getGridVariantInfo(getActiveGridVariant());
  logDebug(String("OTA grid: ") + (info ? info->key : "unknown"));

  JsonDocument channelDoc;
  if (!fetchOta2Channel(channelDoc, *client, PRODUCT_ID, requestedChannel)) return;

  JsonVariant target = channelDoc["target"];
  if (target.isNull()) {
    logInfo("✅ No firmware update available.");
    ledEventStop(LedEvent::FirmwareAvailable);
#if SUPPORT_OTA_V2 == 0
    syncFilesFromManifest();
#endif
    g_checkResult = UpdateCheckResult::Current;
    return;
  }

  const String remoteVersion = target["version"] | "";
  const String manifestUrl = target["manifest_url"] | "";
  const String fsManifestUrl = chooseFsManifestUrl(target["fs_manifest_url"] | "",
                                                   target["fs_manifest_url_verified"] | "");
  if (manifestUrl.isEmpty()) {
    logError("❌ OTA manifest_url missing");
    return;
  }

  // An update that ends in a reset or a power cut never gets to clear this.
  const bool sameVersion = readOtaNvs(NVS_TRY_VERSION) == remoteVersion;
  const int interrupted = sameVersion ? readOtaNvs(NVS_TRY_COUNT).toInt() : 0;
  if (atBoot && interrupted >= MAX_INTERRUPTED_UPDATES) {
    logError(String("❌ Update to ") + remoteVersion + " was interrupted " + interrupted +
             " times, not trying again at startup. Check the charger and use a short USB cable");
    g_checkResult = UpdateCheckResult::Blocked;
    return;
  }
  InterruptedUpdateCount count(remoteVersion, interrupted);

  // fsResult is what the filesystem half amounts to when the firmware half
  // turns out to have nothing to do: an unreadable manifest or a failed install
  // must not be reported as "current" because the firmware happened to be up
  // to date.
  UpdateCheckResult fsResult = UpdateCheckResult::Current;
  bool fsUpdated = false;
  if (!fsManifestUrl.isEmpty()) {
    JsonDocument fsDoc;
    if (!fetchOta2Artifact(fsDoc, *client, fsManifestUrl)) {
      fsResult = UpdateCheckResult::Failed;
    } else {
      const String fsType = fsDoc["fs"] | "";
      const String fsVersion = fsDoc["version"] | "";
      const int fsSize = fsDoc["filesize"] | 0;
      const String fsUrl = fsDoc["url"] | "";

      if (fsType != "littlefs") {
        logWarn("⚠️ FS manifest fs type not supported: " + fsType);
        fsResult = UpdateCheckResult::Failed;
      } else if (fsUrl.isEmpty()) {
        logError("❌ FS manifest URL missing");
        fsResult = UpdateCheckResult::Failed;
      } else {
        const FsInstall need =
            fsInstallNeeded(fsVersion, readFsImageVersion(), readOtaNvs(NVS_FS_VERIFIED),
                            readOtaNvs(NVS_FS_RETRIED));
        // Recorded before the write, and no write when it cannot be recorded:
        // otherwise a clock with bad NVS would reinstall on every check.
        if (need == FsInstall::UpToDate ||
            (need == FsInstall::Unverified && !writeOtaNvs(NVS_FS_RETRIED, fsVersion))) {
          logInfo("✅ Filesystem already latest (" + fsVersion + ")");
        } else {
          logInfo(String(need == FsInstall::Unverified ? "⬇️ Filesystem was never verified, installing again ("
                                                       : "⬇️ Updating filesystem (") +
                  fsVersion + ")...");
          count.begin();
          fsUpdated = installFilesystem(fsUrl, fsSize, fsDoc["sha256"] | "", fsVersion, *client);
          if (!fsUpdated) fsResult = UpdateCheckResult::Failed;
        }
      }
    }
  }

  logInfo("ℹ️ Remote version: " + remoteVersion);
  if (!isVersionNewer(remoteVersion, FIRMWARE_VERSION)) {
    logInfo("✅ Firmware already latest (" + String(FIRMWARE_VERSION) + ")");
    ledEventStop(LedEvent::FirmwareAvailable);
    if (fsUpdated) {
      logInfo("🔁 Restarting to apply filesystem update...");
      delay(500);
      count.end();
      safeRestart();
    } else {
#if SUPPORT_OTA_V2 == 0
      syncFilesFromManifest();
#endif
    }
    g_checkResult = fsResult;
    return;
  }

  ledEventStart(LedEvent::FirmwareAvailable);

  JsonDocument artifactDoc;
  if (!fetchOta2Artifact(artifactDoc, *client, manifestUrl)) {
    ledEventStop(LedEvent::FirmwareAvailable);
    return;
  }

  const String fwUrl = artifactDoc["url"] | "";
  const String sha256 = artifactDoc["sha256"] | "";
  if (fwUrl.isEmpty()) {
    logError("❌ Firmware URL missing from artifact manifest");
    return;
  }
  if (sha256.length()) {
    logDebug("ℹ️ OTA SHA256: " + sha256);
  }

  logInfo("⬇️ Starting firmware update...");
  count.begin();
  ledEventStop(LedEvent::FirmwareAvailable);
  ledEventStart(LedEvent::FirmwareDownloading);
  if (!performHttpOta(fwUrl, *client)) {
    ledEventStop(LedEvent::FirmwareDownloading);
    return;
  }

  logInfo("✅ Firmware updated, rebooting...");
  ledEventStop(LedEvent::FirmwareDownloading);
  ledEventStart(LedEvent::FirmwareApplying);
  delay(500);
  count.end();
  safeRestart();
}

#endif  // !WORDCLOCK_BOOTSTRAP — close gate around checkForFirmwareUpdateV2

#ifdef WORDCLOCK_BOOTSTRAP
// Bootstrap firmware never auto-checks for updates; provisioning is driven
// by installProductFirmware() called from the operator's product picker.
void checkForFirmwareUpdate(bool) {}
void checkForFirmwareUpdateRemote() {}
bool updateCheckReportsBack() { return false; }
void finishStagedFilesystem() {}
#else
void checkForFirmwareUpdate(bool atBoot) {
#if SUPPORT_OTA_V2
  // Reported however it was started, see update_status.h. A check that
  // installs something restarts from inside and never gets here, which is
  // right: the next beat then shows the new version instead.
  g_checkResult = UpdateCheckResult::Failed;
  checkForFirmwareUpdateV2(atBoot);
  noteUpdateCheck(g_checkResult);
#else
  checkForFirmwareUpdateLegacy();
#endif
}

// See ota_updater.h. The check from a distance runs under the rule of the
// check at startup: a version whose update was interrupted too often is not
// tried again, and the check then ends as Blocked.
void checkForFirmwareUpdateRemote() { checkForFirmwareUpdate(true); }

bool updateCheckReportsBack() { return SUPPORT_OTA_V2 != 0; }
#endif

// ─────────────────────────────────────────────────────────────────────
// Bootstrap-only OTA: install firmware + fs for an explicitly chosen
// product/channel, ignoring any per-device state (no FIRMWARE_VERSION
// comparison, no grid/displaySettings dependencies). Used by the
// nextgen-bootstrap firmware on first-flash provisioning.
// ─────────────────────────────────────────────────────────────────────

#if SUPPORT_OTA_V2
bool installProductFirmware(const String& productId, const String& channel) {
  logInfo(String("🔧 Bootstrap provisioning ") + productId + " (" + channel + ")");

  // Progress reaches the bootstrap page through the callback updateQuietBegin()
  // registers; its `total` follows whichever of the two writes is in flight.
  BOOT_EMIT_PHASE("fetching-channels", "Fetching manifest…");

  std::unique_ptr<WiFiClient> client(new WiFiClient());

  JsonDocument channelDoc;
  if (!fetchOta2Channel(channelDoc, *client, productId, channel)) {
    logError("❌ Bootstrap: failed to fetch channel manifest");
    return false;
  }

  JsonVariant target = channelDoc["target"];
  if (target.isNull()) {
    logError(String("❌ Bootstrap: channel '") + channel + "' has no target for " + productId);
    return false;
  }

  const String manifestUrl = target["manifest_url"] | "";
  const String fsManifestUrl = chooseFsManifestUrl(target["fs_manifest_url"] | "",
                                                   target["fs_manifest_url_verified"] | "");
  if (manifestUrl.isEmpty()) {
    logError("❌ Bootstrap: manifest_url missing");
    return false;
  }

  // Filesystem first. If firmware succeeds but fs fails, the new product
  // firmware would boot without its UI — a worse failure mode than the
  // reverse (bootstrap survives if fs OTA fails before firmware OTA starts).
  if (!fsManifestUrl.isEmpty()) {
    JsonDocument fsDoc;
    if (!fetchOta2Artifact(fsDoc, *client, fsManifestUrl)) {
      logError("❌ Bootstrap: failed to fetch fs manifest");
      return false;
    }
    const String fsType = fsDoc["fs"] | "";
    const int fsSize = fsDoc["filesize"] | 0;
    const String fsUrl = fsDoc["url"] | "";
    const String fsVersion = fsDoc["version"] | "";
    if (fsType != "littlefs") {
      logError(String("❌ Bootstrap: unsupported fs type: ") + fsType);
      return false;
    }
    if (fsUrl.isEmpty()) {
      logError("❌ Bootstrap: fs URL missing");
      return false;
    }
    {
      // Build a phase message that includes the file name and exact byte
      // count so the operator can tell at a glance which of the two
      // downloads is currently running.
      String fsMsg = String("Downloading littlefs.bin · ") + String(fsSize) + " bytes";
      BOOT_EMIT_PHASE("downloading-fs", fsMsg.c_str());
    }
    BOOT_EMIT_PROGRESS(0, (size_t)fsSize);
    logInfo(String("⬇️ Bootstrap: downloading fs (") + fsVersion + ", " + String(fsSize) + " bytes)…");
    if (!installFilesystem(fsUrl, fsSize, fsDoc["sha256"] | "", fsVersion, *client)) {
      logError("❌ Bootstrap: fs update failed");
      return false;
    }
    // Update.onProgress doesn't reliably fire for the final chunk
    // (writeStream returns before the last _progress_callback). Force a
    // 100% emit so the UI's progress bar visibly fills before we move on
    // to the firmware phase.
    BOOT_EMIT_PROGRESS((size_t)fsSize, (size_t)fsSize);
    logInfo("✅ Bootstrap: fs updated");
  }

  // Firmware
  JsonDocument artifactDoc;
  if (!fetchOta2Artifact(artifactDoc, *client, manifestUrl)) {
    logError("❌ Bootstrap: failed to fetch firmware manifest");
    return false;
  }
  const String fwUrl = artifactDoc["url"] | "";
  const int fwSize = artifactDoc["filesize"] | 0;
  if (fwUrl.isEmpty()) {
    logError("❌ Bootstrap: firmware URL missing");
    return false;
  }
  {
    String fwMsg = String("Downloading firmware.bin · ") + String(fwSize) + " bytes";
    BOOT_EMIT_PHASE("downloading-firmware", fwMsg.c_str());
  }
  BOOT_EMIT_PROGRESS(0, (size_t)fwSize);
  logInfo(String("⬇️ Bootstrap: downloading firmware from ") + fwUrl);
  if (!performHttpOta(fwUrl, *client)) {
    logError("❌ Bootstrap: firmware update failed");
    return false;
  }
  // Final-chunk progress emit — see the matching note for fs above.
  BOOT_EMIT_PROGRESS((size_t)fwSize, (size_t)fwSize);

  BOOT_EMIT_PHASE("applying", "Applying & rebooting…");
  logInfo("✅ Bootstrap: firmware applied; rebooting into product…");
  delay(500);
  safeRestart();
  return true;  // not reached
}

bool listAvailableChannels(const String& productId, std::vector<ChannelTarget>& out) {
  out.clear();
  std::unique_ptr<WiFiClient> client(new WiFiClient());
  static const char* kCandidates[] = { "stable", "early", "develop" };
  for (const char* ch : kCandidates) {
    JsonDocument doc;
    if (!fetchOta2Channel(doc, *client, productId, String(ch))) continue;
    // Channel exists if the JSON has a non-null "target".
    JsonVariant target = doc["target"];
    if (!target.isNull()) {
      ChannelTarget entry;
      entry.name = String(ch);
      entry.fwVersion = String(target["version"] | "");
      out.push_back(entry);
    }
  }
  return !out.empty();
}

#ifdef WORDCLOCK_BOOTSTRAP
// Bootstrap self-update. Mirrors checkForFirmwareUpdateV2() but with the
// bootstrap product id and a fixed channel — bootstrap intentionally has no
// displaySettings/grid_layout to query, so this is a deliberate trim of that
// flow. On a newer remote version, hands off to installProductFirmware()
// which reboots and never returns.
bool checkForBootstrapSelfUpdate(bool& outUpToDate, String& outRemoteVersion) {
  outUpToDate = false;
  outRemoteVersion = "";
  logInfo("🔍 Bootstrap: checking for self-update…");

  std::unique_ptr<WiFiClient> client(new WiFiClient());

  JsonDocument channelDoc;
  if (!fetchOta2Channel(channelDoc, *client, "nextgen-bootstrap", "stable")) {
    logError("❌ Bootstrap self-update: channel manifest fetch failed");
    return false;
  }

  JsonVariant target = channelDoc["target"];
  if (target.isNull()) {
    logInfo("✅ Bootstrap self-update: no target published on stable.");
    outUpToDate = true;
    return false;
  }

  outRemoteVersion = String(target["version"] | "");
  logInfo(String("ℹ️ Bootstrap remote version: ") + outRemoteVersion);
  if (outRemoteVersion.isEmpty()) {
    logError("❌ Bootstrap self-update: remote version missing from manifest");
    return false;
  }
  if (!isVersionNewer(outRemoteVersion, FIRMWARE_VERSION)) {
    logInfo(String("✅ Bootstrap already latest (") + FIRMWARE_VERSION + ")");
    outUpToDate = true;
    return false;
  }

  // Newer build available — installProductFirmware does its own
  // re-fetching of the same channel manifest and emits its own phase
  // transitions through bootstrapEmitPhase. On success it reboots and
  // never returns.
  logInfo(String("⬇️ Bootstrap self-update: installing ") + outRemoteVersion);
  if (!installProductFirmware("nextgen-bootstrap", "stable")) {
    logError("❌ Bootstrap self-update: install failed");
    return false;
  }
  return true;  // not reached on success (reboot)
}
#endif

#else
bool installProductFirmware(const String&, const String&) { return false; }
bool listAvailableChannels(const String&, std::vector<ChannelTarget>& out) { out.clear(); return false; }
#endif

#ifndef WORDCLOCK_BOOTSTRAP
bool checkForBootstrapSelfUpdate(bool& outUpToDate, String& outRemoteVersion) {
  outUpToDate = false;
  outRemoteVersion = "";
  return false;
}
#endif

#endif // OTA_ENABLED
