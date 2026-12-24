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

void checkForFirmwareUpdate() {}
void checkForFirmwareUpdateRemote() {}
bool updateCheckReportsBack() { return false; }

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
#include <vector>
#include <algorithm>
#include <cstring>
#include <cctype>
#include <memory>
#include <new>
#include "log.h"
#include "secrets.h"
#include "display_settings.h"
#include "grid_layout.h"
#include "system_utils.h"
#ifndef WORDCLOCK_BOOTSTRAP
#include "update_status.h"
#endif
#if SUPPORT_OTA_V2
#include <mbedtls/sha256.h>
#include "ota_pubkeys.h"
#include "ota_roots.h"
#include "fs_update_guard.h"
#include "ota_verify.h"
#include "ota_verify_sodium.h"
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

#if SUPPORT_OTA_V2 == 0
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
#endif

#if SUPPORT_OTA_V2
// ─────────────────────────────────────────────────────────────────────
// Signed updates.
//
// Three things have to hold before a byte from the network is trusted:
//   1. The connection is TLS to the update host, checked against the roots in
//      ota_roots.h. There is no fallback to http and no setInsecure().
//   2. The manifest carries an Ed25519 signature by a key in ota_pubkeys.h.
//      Nothing in a manifest is read before that (otaverify::verifyManifest).
//   3. The binary has the size and SHA-256 the signed manifest names. For
//      firmware that is checked before Update.end(), so a mismatch leaves the
//      boot partition where it was.
//
// The channel file is not signed. It is only a pointer, and all it can do is
// name a manifest on the update host; what that manifest may install is
// decided by its signature, its product and, on the automatic path, its
// version.
// ─────────────────────────────────────────────────────────────────────

static const char kOtaBase[] = OTA_SIGNED_BASE_URL "/";
static const size_t kMaxChannelLen = 2048;

static bool otaUrlAllowed(const String& url) {
  return url.startsWith(kOtaBase);
}

static std::unique_ptr<WiFiClientSecure> makeOtaClient() {
  std::unique_ptr<WiFiClientSecure> client(new WiFiClientSecure());
  client->setCACert(OTA_ROOT_CAS);
  return client;
}

// The two trusted keys as bytes, and proof that the primitive tells a good
// signature from a bad one. Without both, nothing is installed.
static bool otaTrustReady(uint8_t keys[2][otaverify::kKeyLen]) {
  if (!otaverify::parseHex32(OTA_PUBKEY_ACTIVE_HEX, keys[0]) ||
      !otaverify::parseHex32(OTA_PUBKEY_BACKUP_HEX, keys[1])) {
    logError("❌ OTA: built-in public keys are malformed");
    return false;
  }
  if (!otaverify::sodiumSelfTest()) {
    logError("❌ OTA: signature self-test failed, refusing to update");
    return false;
  }
  return true;
}

// GET a small text file from the update host. Redirects are not followed: a
// redirect is the one way a request could end up on another host.
static bool otaGetText(WiFiClientSecure& client, const String& url, const char* label,
                       size_t maxLen, String& out) {
  out = "";
  if (!otaUrlAllowed(url)) {
    logError(String("❌ OTA: ") + label + " URL is not on the update host: " + url);
    return false;
  }
  HTTPClient http;
  http.setTimeout(15000);
  http.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
  http.addHeader("Accept-Encoding", "identity");
#if OTA2_NO_CACHE_HEADERS
  http.addHeader("Cache-Control", "no-cache");
#endif
  if (!http.begin(client, url)) {
    logError(String("❌ OTA: could not start request for ") + label);
    return false;
  }
  const int code = http.GET();
  if (code != 200) {
    // A negative code is a transport failure, which includes a certificate
    // that does not chain to ota_roots.h.
    logError(String("❌ OTA: ") + label + " HTTP " + String(code) + " " + url);
    http.end();
    return false;
  }
  const int size = http.getSize();
  if (size > (int)maxLen) {
    logError(String("❌ OTA: ") + label + " too large (" + String(size) + ")");
    http.end();
    return false;
  }
  out = http.getString();
  http.end();
  if (out.length() == 0 || out.length() > maxLen) {
    logError(String("❌ OTA: ") + label + " empty or too large");
    out = "";
    return false;
  }
  return true;
}

static String otaChannelUrl(const String& productId, const String& channel) {
  return String(kOtaBase) + productId + "/channels/" + channel + ".json";
}

static bool otaFetchChannel(JsonDocument& doc, WiFiClientSecure& client,
                            const String& productId, const String& channel) {
  String body;
  if (!otaGetText(client, otaChannelUrl(productId, channel), "channel", kMaxChannelLen, body)) {
    return false;
  }
  if (deserializeJson(doc, body)) {
    logError("❌ OTA: channel file is not valid JSON");
    return false;
  }
  return true;
}

// Download a manifest and its signature and hand back only what the signature
// covers. `out` is untouched garbage unless this returns true.
static bool otaFetchManifest(WiFiClientSecure& client, const String& url,
                             const String& expectedProduct, otaverify::Kind kind,
                             otaverify::Manifest& out) {
  uint8_t keys[2][otaverify::kKeyLen];
  if (!otaTrustReady(keys)) return false;

  String body, sig;
  if (!otaGetText(client, url, "manifest", otaverify::kMaxManifestLen, body)) return false;
  if (!otaGetText(client, url + ".sig", "manifest signature", 128, sig)) return false;

  const otaverify::Result r = otaverify::verifyManifest(
      (const uint8_t*)body.c_str(), body.length(), sig.c_str(), keys, 2,
      otaverify::sodiumVerify, expectedProduct.c_str(), kind, kOtaBase, out);
  if (r != otaverify::Result::Ok) {
    logError(String("❌ OTA: manifest refused: ") + otaverify::resultText(r) + " (" + url + ")");
    return false;
  }
  return true;
}

enum class OtaWrite {
  Ok,
  Failed,       // nothing usable was written; the target is as it was
  FailedDirty,  // filesystem only: the partition was overwritten with bytes
                // that did not pass, and must not be mounted as it is
};

// Stream a binary into the Update partition, hashing as it goes. `command` is
// U_FLASH or U_SPIFFS.
//
// Firmware is written to the inactive app slot, so any failure up to and
// including the hash check leaves the running firmware in charge. There is
// only one filesystem partition: it is overwritten in place, so a failure
// after the first block has landed is FailedDirty.
static OtaWrite otaWriteVerified(WiFiClientSecure& client, const otaverify::Manifest& m,
                                 int command) {
  const bool isFs = (command == U_SPIFFS);
  const OtaWrite failedAfterBegin = isFs ? OtaWrite::FailedDirty : OtaWrite::Failed;

  HTTPClient http;
  http.setTimeout(15000);
  http.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
  if (!http.begin(client, String(m.url))) {
    logError("❌ OTA: could not start download");
    return OtaWrite::Failed;
  }
  const int code = http.GET();
  if (code != 200) {
    logError("❌ OTA: download HTTP " + String(code));
    http.end();
    return OtaWrite::Failed;
  }
  const int contentLength = http.getSize();
  if (contentLength <= 0 || (uint32_t)contentLength != m.size) {
    logError("❌ OTA: size " + String(contentLength) + " is not the signed " + String(m.size));
    http.end();
    return OtaWrite::Failed;
  }

  static const size_t kChunk = 4096;
  std::unique_ptr<uint8_t[]> buf(new (std::nothrow) uint8_t[kChunk]);
  if (!buf) {
    logError("❌ OTA: out of memory for the download buffer");
    http.end();
    return OtaWrite::Failed;
  }

  if (!Update.begin(m.size, command)) {
    logError("❌ OTA: Update.begin() failed");
    http.end();
    return OtaWrite::Failed;
  }

  mbedtls_sha256_context sha;
  mbedtls_sha256_init(&sha);
  mbedtls_sha256_starts_ret(&sha, 0);

  WiFiClient& stream = http.getStream();
  size_t done = 0;
  uint32_t lastData = millis();
  bool writeOk = true;
  while (done < m.size) {
    const size_t want = std::min(kChunk, (size_t)(m.size - done));
    const size_t got = stream.readBytes(buf.get(), want);
    if (got == 0) {
      if (!stream.connected() || millis() - lastData > 20000UL) break;
      delay(1);
      continue;
    }
    lastData = millis();
    mbedtls_sha256_update_ret(&sha, buf.get(), got);
    if (Update.write(buf.get(), got) != got) {
      writeOk = false;
      break;
    }
    done += got;
  }
  http.end();

  uint8_t digest[otaverify::kDigestLen];
  mbedtls_sha256_finish_ret(&sha, digest);
  mbedtls_sha256_free(&sha);

  if (!writeOk || done != m.size) {
    logError("❌ OTA: incomplete write " + String(done) + "/" + String(m.size));
    Update.abort();
    return failedAfterBegin;
  }
  if (!otaverify::digestEquals(digest, m.sha256)) {
    logError("❌ OTA: SHA-256 of the download does not match the signed manifest");
    Update.abort();
    return failedAfterBegin;
  }
  // Only a binary that passed gets this far. For firmware, this is the call
  // that switches the boot partition.
  if (!Update.end() || !Update.isFinished()) {
    logError("❌ OTA: Update.end() failed");
    return failedAfterBegin;
  }
  return OtaWrite::Ok;
}

// Replace the filesystem with a verified image. The raw write goes underneath
// any live mount, and writing through that stale mount afterwards (the version
// marker, the log file sink) corrupted the fresh image and wedged littlefs on
// a field clock (2026-08-25). So: silence the file sink, block remounts,
// unmount, write, and mount the new image fresh before anything touches it.
//
// An image that was written but did not pass is erased by formatting: an empty
// filesystem costs the web UI until the next successful check, an unverified
// one would be served to every browser that opens the clock.
//
// `touched`, when given, says whether the partition was written to at all. A
// download that never started leaves it false; the retry guard needs to tell
// the two apart.
static bool otaInstallFilesystem(WiFiClientSecure& client, const otaverify::Manifest& m,
                                 bool* touched = nullptr) {
  logPauseFileSink();
  g_fsMountBlocked = true;
  FS_IMPL.end();
  const OtaWrite w = otaWriteVerified(client, m, U_SPIFFS);
  if (touched) *touched = (w != OtaWrite::Failed);
  if (w == OtaWrite::FailedDirty) {
    logError("❌ OTA: filesystem image failed verification, erasing it");
    FS_IMPL.format();
  }
  const bool mounted = FS_IMPL.begin(false);
  g_fsMountBlocked = false;
  logResumeFileSink();

  if (w != OtaWrite::Ok) {
    logError(String("❌ Filesystem update failed") + (mounted ? "" : " (remount failed too)"));
    return false;
  }
  if (!mounted) {
    // Marker stays unwritten on purpose: the next check retries the fs, and
    // boot mounts format-on-fail as the last resort.
    logError("❌ Filesystem written but remount failed");
    return false;
  }
  writeFsImageVersion(String(m.version));
  logInfo("✅ Filesystem updated");
  return true;
}
#endif  // SUPPORT_OTA_V2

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
#if SUPPORT_OTA_V2
// How the check that is running ends, for update_status.h. It starts as Failed
// in checkForFirmwareUpdate() and only the ways out that reached a verdict say
// otherwise, so a return added later reports a failure until somebody decides
// what it is, never a clean bill.
static UpdateCheckResult g_checkResult = UpdateCheckResult::Failed;

static void checkForFirmwareUpdateV2() {
  logInfo("🔍 Checking for new firmware...");
  ledEventPulse(LedEvent::FirmwareCheck);

  std::unique_ptr<WiFiClientSecure> client = makeOtaClient();

  String requestedChannel = normalizeChannel(displaySettings.getUpdateChannel());

  const GridVariantInfo* info = getGridVariantInfo(getActiveGridVariant());
  logDebug(String("OTA grid: ") + (info ? info->key : "unknown"));

  JsonDocument channelDoc;
  if (!otaFetchChannel(channelDoc, *client, PRODUCT_ID, requestedChannel)) return;

  // A deliberate channel change that has not been acted on yet. It lifts the
  // only-forward rule for this check, see DisplaySettings::channelSwitchPending.
  const bool channelSwitch = displaySettings.channelSwitchPending();
  if (channelSwitch) logInfo("🔀 Channel was changed: installing what " + requestedChannel + " ships");

  JsonVariant target = channelDoc["target"];
  if (target.isNull()) {
    logInfo("✅ No firmware update available.");
    ledEventStop(LedEvent::FirmwareAvailable);
    displaySettings.clearChannelSwitch();
    displaySettings.flush();
    g_checkResult = UpdateCheckResult::Current;
    return;
  }

  // Unsigned hints. They decide which manifests get fetched, nothing more.
  const String hintedVersion = target["version"] | "";
  const String manifestUrl = target["manifest_url"] | "";
  const String fsManifestUrl = target["fs_manifest_url"] | "";
  if (manifestUrl.isEmpty()) {
    logError("❌ OTA manifest_url missing");
    return;
  }

  // Filesystem first, as before: new firmware should not come up on an old UI.
  // fsResult is what this half amounts to when the firmware half turns out to
  // have nothing to do: an unreadable manifest or a failed install must not be
  // reported as "current" because the firmware happened to be up to date.
  UpdateCheckResult fsResult = UpdateCheckResult::Current;
  bool fsUpdated = false;
  if (!fsManifestUrl.isEmpty()) {
    otaverify::Manifest fs;
    if (!otaFetchManifest(*client, fsManifestUrl, PRODUCT_ID, otaverify::Kind::Filesystem, fs)) {
      fsResult = UpdateCheckResult::Failed;
    } else {
      const String currentFsVersion = readFsImageVersion();
      if (currentFsVersion == fs.version) {
        logInfo("✅ Filesystem already latest (" + currentFsVersion + ")");
        FsUpdateGuard::confirm();
      } else if (!channelSwitch && currentFsVersion.length() &&
                 otaverify::versionIsNewer(currentFsVersion.c_str(), fs.version)) {
        // A validly signed but older image. Never taken automatically, or a
        // replayed old manifest would walk the UI backwards.
        logWarn(String("⚠️ Filesystem on offer (") + fs.version + ") is older than installed (" +
                currentFsVersion + "), skipping");
      } else if (!FsUpdateGuard::mayAttempt(fs.version)) {
        // Installed this version kMaxAttempts times and it still does not
        // read back. Another rewrite would only wear the flash, and on older
        // firmware it was a reboot loop. See fs_update_guard.h.
        logError(String("❌ Filesystem ") + fs.version + " was installed " +
                 String(FsUpdateGuard::attempts(fs.version)) +
                 " times and still does not read back. Not trying again until a new "
                 "version is published or an update is requested by hand.");
        fsResult = UpdateCheckResult::Blocked;
      } else {
        logInfo(String("⬇️ Updating filesystem (") + fs.version + ")...");
        FsUpdateGuard::recordAttempt(fs.version);
        bool touched = true;
        fsUpdated = otaInstallFilesystem(*client, fs, &touched);
        if (!touched) FsUpdateGuard::forgetAttempt(fs.version);
        if (!fsUpdated) fsResult = UpdateCheckResult::Failed;
      }
    }
  }

  logInfo("ℹ️ Remote version: " + hintedVersion);
  // On an ordinary check the hint saves two downloads when there is nothing
  // new. After a channel switch the signed manifest is always fetched, so the
  // switch is settled on signed data.
  if (!channelSwitch && !otaverify::versionIsNewer(hintedVersion.c_str(), FIRMWARE_VERSION)) {
    logInfo("✅ Firmware already latest (" + String(FIRMWARE_VERSION) + ")");
    ledEventStop(LedEvent::FirmwareAvailable);
    if (fsUpdated) {
      logInfo("🔁 Restarting to apply filesystem update...");
      delay(500);
      safeRestart();
    }
    g_checkResult = fsResult;
    return;
  }

  ledEventStart(LedEvent::FirmwareAvailable);

  otaverify::Manifest fw;
  if (!otaFetchManifest(*client, manifestUrl, PRODUCT_ID, otaverify::Kind::Firmware, fw)) {
    // The switch stays pending: the next check tries again.
    ledEventStop(LedEvent::FirmwareAvailable);
    return;
  }
  // The decision that counts is taken on the signed version, not the hint.
  if (!otaverify::shouldInstall(fw.version, FIRMWARE_VERSION, channelSwitch)) {
    logInfo(String("✅ Not installing ") + fw.version + " over " + FIRMWARE_VERSION +
            (channelSwitch ? " (same version)" : " (not newer)"));
    ledEventStop(LedEvent::FirmwareAvailable);
    displaySettings.clearChannelSwitch();
    displaySettings.flush();
    if (fsUpdated) {
      logInfo("🔁 Restarting to apply filesystem update...");
      delay(500);
      safeRestart();
    }
    g_checkResult = fsResult;
    return;
  }

  logInfo(String("⬇️ Starting firmware update to ") + fw.version + "...");
  ledEventStop(LedEvent::FirmwareAvailable);
  ledEventStart(LedEvent::FirmwareDownloading);
  if (otaWriteVerified(*client, fw, U_FLASH) != OtaWrite::Ok) {
    ledEventStop(LedEvent::FirmwareDownloading);
    return;
  }

  // Settled. Without this the clock would come up on the new firmware still
  // allowed to move backwards.
  displaySettings.clearChannelSwitch();
  displaySettings.flush();

  logInfo("✅ Firmware updated, rebooting...");
  ledEventStop(LedEvent::FirmwareDownloading);
  ledEventStart(LedEvent::FirmwareApplying);
  delay(500);
  safeRestart();
}
#endif  // SUPPORT_OTA_V2

#endif  // !WORDCLOCK_BOOTSTRAP — close gate around checkForFirmwareUpdateV2

#ifdef WORDCLOCK_BOOTSTRAP
// Bootstrap firmware never auto-checks for updates; provisioning is driven
// by installProductFirmware() called from the operator's product picker.
void checkForFirmwareUpdate() {}
void checkForFirmwareUpdateRemote() {}
bool updateCheckReportsBack() { return false; }
#else
void checkForFirmwareUpdate() {
#if SUPPORT_OTA_V2
  // Reported however it was started, see update_status.h. A check that
  // installs something restarts from inside and never gets here, which is
  // right: the next beat then shows the new version instead.
  g_checkResult = UpdateCheckResult::Failed;
  checkForFirmwareUpdateV2();
  noteUpdateCheck(g_checkResult);
#else
  checkForFirmwareUpdateLegacy();
#endif
}

// See ota_updater.h. On this line the only give-up rule is the one for the
// filesystem, and it is the callers asking at the clock that lift it, so the
// check from a distance is simply the check.
void checkForFirmwareUpdateRemote() { checkForFirmwareUpdate(); }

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

  // Update is a global singleton: registering once here means the same
  // callback fires for both the fs and firmware writes, with `total` tracking
  // whichever Update.begin() is currently in flight.
  Update.onProgress([](size_t done, size_t total) {
    BOOT_EMIT_PROGRESS(done, total);
  });

  BOOT_EMIT_PHASE("fetching-channels", "Fetching manifest…");

  std::unique_ptr<WiFiClientSecure> client = makeOtaClient();

  JsonDocument channelDoc;
  if (!otaFetchChannel(channelDoc, *client, productId, channel)) {
    logError("❌ Bootstrap: failed to fetch channel manifest");
    return false;
  }

  JsonVariant target = channelDoc["target"];
  if (target.isNull()) {
    logError(String("❌ Bootstrap: channel '") + channel + "' has no target for " + productId);
    return false;
  }

  const String manifestUrl = target["manifest_url"] | "";
  const String fsManifestUrl = target["fs_manifest_url"] | "";
  if (manifestUrl.isEmpty()) {
    logError("❌ Bootstrap: manifest_url missing");
    return false;
  }

  // Both manifests are verified before anything is written. This path installs
  // whatever version the channel names, older ones included (it is how a bad
  // release is rolled back), but only for the product that was asked for and
  // only if signed.
  otaverify::Manifest fw;
  if (!otaFetchManifest(*client, manifestUrl, productId, otaverify::Kind::Firmware, fw)) {
    logError("❌ Bootstrap: firmware manifest refused");
    return false;
  }
  otaverify::Manifest fs;
  const bool hasFs = !fsManifestUrl.isEmpty();
  if (hasFs &&
      !otaFetchManifest(*client, fsManifestUrl, productId, otaverify::Kind::Filesystem, fs)) {
    logError("❌ Bootstrap: fs manifest refused");
    return false;
  }

  // Filesystem first. If firmware succeeds but fs fails, the new product
  // firmware would boot without its UI, a worse failure mode than the
  // reverse (bootstrap survives if fs OTA fails before firmware OTA starts).
  if (hasFs) {
    {
      String fsMsg = String("Downloading littlefs.bin · ") + String(fs.size) + " bytes";
      BOOT_EMIT_PHASE("downloading-fs", fsMsg.c_str());
    }
    BOOT_EMIT_PROGRESS(0, (size_t)fs.size);
    logInfo(String("⬇️ Bootstrap: downloading fs (") + fs.version + ", " + String(fs.size) + " bytes)…");
    if (!otaInstallFilesystem(*client, fs)) {
      logError("❌ Bootstrap: fs update failed");
      return false;
    }
    // The progress callback does not reliably fire for the final chunk; force
    // a 100% emit so the bar visibly fills before the firmware phase.
    BOOT_EMIT_PROGRESS((size_t)fs.size, (size_t)fs.size);
    logInfo("✅ Bootstrap: fs updated");
  }

  {
    String fwMsg = String("Downloading firmware.bin · ") + String(fw.size) + " bytes";
    BOOT_EMIT_PHASE("downloading-firmware", fwMsg.c_str());
  }
  BOOT_EMIT_PROGRESS(0, (size_t)fw.size);
  logInfo(String("⬇️ Bootstrap: downloading firmware ") + fw.version);
  if (otaWriteVerified(*client, fw, U_FLASH) != OtaWrite::Ok) {
    logError("❌ Bootstrap: firmware update failed");
    return false;
  }
  BOOT_EMIT_PROGRESS((size_t)fw.size, (size_t)fw.size);

  BOOT_EMIT_PHASE("applying", "Applying & rebooting…");
  logInfo("✅ Bootstrap: firmware applied; rebooting into product…");
  delay(500);
  safeRestart();
  return true;  // not reached
}

bool listAvailableChannels(const String& productId, std::vector<ChannelTarget>& out) {
  out.clear();
  std::unique_ptr<WiFiClientSecure> client = makeOtaClient();
  static const char* kCandidates[] = { "stable", "early", "develop" };
  for (const char* ch : kCandidates) {
    JsonDocument doc;
    if (!otaFetchChannel(doc, *client, productId, String(ch))) continue;
    // Channel exists if the JSON has a non-null "target". The version shown
    // here is the unsigned hint; installing goes through the signed manifest.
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

  std::unique_ptr<WiFiClientSecure> client = makeOtaClient();

  JsonDocument channelDoc;
  if (!otaFetchChannel(channelDoc, *client, "nextgen-bootstrap", "stable")) {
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
  if (!otaverify::versionIsNewer(outRemoteVersion.c_str(), FIRMWARE_VERSION)) {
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
