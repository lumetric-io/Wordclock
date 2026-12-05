#include "ota_verify.h"

#include <ArduinoJson.h>
#include <string.h>

namespace otaverify {

namespace {

int hexNibble(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

int b64Value(char c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '+') return 62;
  if (c == '/') return 63;
  return -1;
}

bool isSpace(char c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t'; }

// Standard base64 of exactly 64 bytes: 88 characters ending in "==".
bool decodeSignature(const char* text, uint8_t out[kSigLen]) {
  if (!text) return false;
  while (isSpace(*text)) ++text;
  size_t n = strlen(text);
  while (n > 0 && isSpace(text[n - 1])) --n;
  if (n != 88 || text[86] != '=' || text[87] != '=') return false;

  uint32_t acc = 0;
  int bits = 0;
  size_t written = 0;
  for (size_t i = 0; i < 86; ++i) {
    const int v = b64Value(text[i]);
    if (v < 0) return false;
    acc = (acc << 6) | (uint32_t)v;
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      if (written >= kSigLen) return false;
      out[written++] = (uint8_t)((acc >> bits) & 0xFF);
    }
  }
  // 86 characters carry 516 bits: 64 bytes and four padding bits that a
  // canonical encoder leaves zero. Refusing anything else means one signature
  // has one spelling.
  return written == kSigLen && (acc & 0x0F) == 0;
}

bool copyField(const char* src, char* dst, size_t cap) {
  if (!src) return false;
  const size_t n = strlen(src);
  if (n == 0 || n >= cap) return false;
  memcpy(dst, src, n + 1);
  return true;
}

struct ParsedVersion {
  int core[3];
  bool release;   // no pre-release tag
  char tag[16];   // "rc", "dev", "early", "beta", ...
  int number;     // the N of "-rc.N"; 0 when the tag has none
};

bool readNumber(const char*& p, int& out) {
  if (*p < '0' || *p > '9') return false;
  long v = 0;
  int digits = 0;
  while (*p >= '0' && *p <= '9') {
    v = v * 10 + (*p - '0');
    if (++digits > 6) return false;
    ++p;
  }
  out = (int)v;
  return true;
}

bool isLetter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

// Matches N.N.N, optionally followed by -tag or -tag.N, optionally followed by
// +build (ignored), at `p` and through to the end of the string. These are the
// shapes release.sh and publish-ota.sh produce: 26.12.10, 26.12.10-rc.2,
// 26.8.20-dev.7, 26.12.10-early.
bool parseAt(const char* p, ParsedVersion& out) {
  if (!readNumber(p, out.core[0]) || *p++ != '.') return false;
  if (!readNumber(p, out.core[1]) || *p++ != '.') return false;
  if (!readNumber(p, out.core[2])) return false;
  out.release = true;
  out.tag[0] = '\0';
  out.number = 0;
  if (*p == '-') {
    ++p;
    size_t n = 0;
    while (isLetter(*p)) {
      if (n + 1 >= sizeof(out.tag)) return false;
      out.tag[n++] = *p++;
    }
    if (n == 0) return false;
    out.tag[n] = '\0';
    out.release = false;
    if (*p == '.') {
      ++p;
      if (!readNumber(p, out.number)) return false;
    }
  }
  return *p == '\0' || *p == '+';
}

bool parseVersion(const char* v, ParsedVersion& out) {
  if (!v) return false;
  // The version is the tail of the string. Try every start that begins a
  // number (start of string, or just after a '-' or 'v'); the first that
  // matches through to the end wins.
  for (const char* p = v; *p; ++p) {
    const bool boundary = (p == v) || p[-1] == '-' || p[-1] == 'v';
    if (boundary && parseAt(p, out)) return true;
  }
  return false;
}

}  // namespace

bool parseHex32(const char* hex, uint8_t out[32]) {
  if (!hex || strlen(hex) != 64) return false;
  for (size_t i = 0; i < 32; ++i) {
    const int hi = hexNibble(hex[2 * i]);
    const int lo = hexNibble(hex[2 * i + 1]);
    if (hi < 0 || lo < 0) return false;
    out[i] = (uint8_t)((hi << 4) | lo);
  }
  return true;
}

bool digestEquals(const uint8_t a[kDigestLen], const uint8_t b[kDigestLen]) {
  uint8_t diff = 0;
  for (size_t i = 0; i < kDigestLen; ++i) diff |= (uint8_t)(a[i] ^ b[i]);
  return diff == 0;
}

bool versionIsNewer(const char* remote, const char* current) {
  ParsedVersion r, c;
  if (!parseVersion(remote, r) || !parseVersion(current, c)) return false;
  for (int i = 0; i < 3; ++i) {
    if (r.core[i] != c.core[i]) return r.core[i] > c.core[i];
  }
  // Same date. A release outranks every pre-release of that date; among
  // pre-releases the tag orders alphabetically (dev < early < rc), then the
  // number.
  if (r.release != c.release) return r.release;
  if (r.release) return false;
  const int t = strcmp(r.tag, c.tag);
  if (t != 0) return t > 0;
  return r.number > c.number;
}

bool shouldInstall(const char* offered, const char* current, bool channelSwitch) {
  if (!channelSwitch) return versionIsNewer(offered, current);
  ParsedVersion v;
  if (!offered || !current || !parseVersion(offered, v)) return false;
  return strcmp(offered, current) != 0;
}

Result verifyManifest(const uint8_t* body, size_t len, const char* sigText,
                      const uint8_t (*keys)[kKeyLen], size_t keyCount, VerifyFn verify,
                      const char* expectedProduct, Kind kind, const char* urlPrefix,
                      Manifest& out) {
  memset(&out, 0, sizeof(out));
  if (!body || len == 0 || len > kMaxManifestLen) return Result::ManifestTooLarge;

  uint8_t sig[kSigLen];
  if (!decodeSignature(sigText, sig)) return Result::SignatureMalformed;

  bool trusted = false;
  for (size_t i = 0; i < keyCount && !trusted; ++i) {
    trusted = verify && verify(sig, body, len, keys[i]);
  }
  if (!trusted) return Result::SignatureInvalid;

  // Only now is the content looked at.
  JsonDocument doc;
  if (deserializeJson(doc, (const char*)body, len) || !doc.is<JsonObject>()) {
    return Result::JsonInvalid;
  }

  const char* product = doc["product"] | "";
  if (!expectedProduct || strcmp(product, expectedProduct) != 0) return Result::ProductMismatch;

  // Both kinds are signed with the same key, so the kind has to be checked or
  // a signed filesystem image could be offered as firmware.
  const bool hasFs = !doc["fs"].isNull();
  if (kind == Kind::Firmware && hasFs) return Result::KindMismatch;
  if (kind == Kind::Filesystem && strcmp(doc["fs"] | "", "littlefs") != 0) {
    return Result::KindMismatch;
  }

  Manifest m;
  memset(&m, 0, sizeof(m));
  if (!copyField(doc["version"] | "", m.version, sizeof(m.version))) return Result::FieldMissing;
  if (!copyField(doc["url"] | "", m.url, sizeof(m.url))) return Result::FieldMissing;
  if (!parseHex32(doc["sha256"] | "", m.sha256)) return Result::HashMalformed;

  if (!doc["filesize"].is<uint32_t>()) return Result::SizeInvalid;
  m.size = doc["filesize"].as<uint32_t>();
  if (m.size == 0) return Result::SizeInvalid;

  if (!urlPrefix || strncmp(m.url, urlPrefix, strlen(urlPrefix)) != 0) {
    return Result::UrlNotAllowed;
  }

  out = m;
  return Result::Ok;
}

const char* resultText(Result r) {
  switch (r) {
    case Result::Ok: return "ok";
    case Result::ManifestTooLarge: return "manifest empty or too large";
    case Result::SignatureMalformed: return "signature malformed";
    case Result::SignatureInvalid: return "signature not made by a trusted key";
    case Result::JsonInvalid: return "manifest is not valid JSON";
    case Result::ProductMismatch: return "manifest is for another product";
    case Result::KindMismatch: return "manifest is of the wrong kind";
    case Result::FieldMissing: return "manifest lacks version or url";
    case Result::HashMalformed: return "manifest sha256 malformed";
    case Result::SizeInvalid: return "manifest filesize invalid";
    case Result::UrlNotAllowed: return "manifest url outside the update host";
  }
  return "unknown";
}

}  // namespace otaverify
