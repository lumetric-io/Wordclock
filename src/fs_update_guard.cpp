#include "fs_update_guard.h"

#include <Preferences.h>

namespace {

const char* kNamespace = "wc_ota";
const char* kKeyVersion = "fs_try_ver";
const char* kKeyCount = "fs_try_n";

struct Record {
  String version;
  uint8_t count = 0;
};

Record load() {
  Record r;
  Preferences prefs;
  // Read-write on purpose: a read-only begin() fails while the namespace does
  // not exist yet, and logs an error on every check of every healthy clock.
  if (!prefs.begin(kNamespace, false)) return r;
  if (prefs.isKey(kKeyVersion)) {
    r.version = prefs.getString(kKeyVersion, "");
    r.count = prefs.getUChar(kKeyCount, 0);
  }
  prefs.end();
  return r;
}

void store(const String& version, uint8_t count) {
  Preferences prefs;
  if (!prefs.begin(kNamespace, false)) return;
  prefs.putString(kKeyVersion, version);
  prefs.putUChar(kKeyCount, count);
  prefs.end();
}

void clear() {
  Preferences prefs;
  if (!prefs.begin(kNamespace, false)) return;
  if (prefs.isKey(kKeyVersion)) prefs.remove(kKeyVersion);
  if (prefs.isKey(kKeyCount)) prefs.remove(kKeyCount);
  prefs.end();
}

}  // namespace

namespace FsUpdateGuard {

uint8_t attempts(const char* version) {
  const Record r = load();
  return (version && r.version == version) ? r.count : 0;
}

bool mayAttempt(const char* version) {
  return attempts(version) < kMaxAttempts;
}

void recordAttempt(const char* version) {
  if (!version) return;
  const Record r = load();
  uint8_t next = 1;
  if (r.version == version && r.count < 255) next = r.count + 1;
  store(String(version), next);
}

void forgetAttempt(const char* version) {
  if (!version) return;
  const Record r = load();
  if (r.version != version || r.count == 0) return;
  if (r.count == 1) {
    clear();
  } else {
    store(r.version, r.count - 1);
  }
}

void confirm() {
  const Record r = load();
  if (r.version.length() || r.count) clear();
}

void reset() {
  confirm();
}

}  // namespace FsUpdateGuard
