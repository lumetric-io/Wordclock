#pragma once

// Decides whether an update manifest may be acted on. No network, no flash, no
// Arduino types: the caller hands in the bytes it downloaded and gets back
// either the fields it may use or a reason. That keeps the decision testable
// on a PC (test/test_ota_verify), where what runs is what runs on a clock.
//
// The rule the callers must keep: nothing from a manifest is read before
// verifyManifest() returned Ok, and nothing is read from anywhere but the
// Manifest it filled in.

#include <stddef.h>
#include <stdint.h>

namespace otaverify {

static const size_t kKeyLen = 32;
static const size_t kSigLen = 64;
static const size_t kDigestLen = 32;
static const size_t kMaxManifestLen = 2048;

enum class Result {
  Ok,
  ManifestTooLarge,
  SignatureMalformed,  // not base64 of exactly 64 bytes
  SignatureInvalid,    // well-formed, but no trusted key made it
  JsonInvalid,
  ProductMismatch,
  KindMismatch,        // a filesystem manifest offered as firmware, or the reverse
  FieldMissing,
  HashMalformed,
  SizeInvalid,
  UrlNotAllowed,
};

enum class Kind { Firmware, Filesystem };

struct Manifest {
  char version[64];
  char url[200];
  uint8_t sha256[kDigestLen];
  uint32_t size;
};

// Ed25519 detached verify. Injected so the tests can run without libsodium;
// on a clock it is sodiumVerify() from ota_verify_sodium.cpp.
typedef bool (*VerifyFn)(const uint8_t sig[kSigLen], const uint8_t* msg, size_t len,
                         const uint8_t key[kKeyLen]);

// `body` is the manifest exactly as downloaded, `sigText` the content of the
// .sig file next to it (base64, surrounding whitespace allowed). `urlPrefix`
// is what the binary's URL has to start with. `out` is only meaningful on Ok.
Result verifyManifest(const uint8_t* body, size_t len, const char* sigText,
                      const uint8_t (*keys)[kKeyLen], size_t keyCount, VerifyFn verify,
                      const char* expectedProduct, Kind kind, const char* urlPrefix,
                      Manifest& out);

// Strictly newer. Compared on the dated core of the version (YY.MM.DD, taken
// from the end so a product prefix like "nextgen-50x50-" does not matter), then
// on the pre-release tag: a release outranks its own pre-releases, tags order
// alphabetically (dev < early < rc) and then by number. A version that does not
// parse is never newer, and nothing is newer than a version that does not
// parse: the automatic path then installs nothing.
bool versionIsNewer(const char* remote, const char* current);

// The one place that decides whether an offered version gets installed by the
// update check. Normally only a strictly newer one. After a deliberate channel
// switch (`channelSwitch`), anything that parses and differs from what is
// running, so that going back to stable can mean going back in version.
bool shouldInstall(const char* offered, const char* current, bool channelSwitch);

bool digestEquals(const uint8_t a[kDigestLen], const uint8_t b[kDigestLen]);

// 64 hex characters to 32 bytes; false on anything else.
bool parseHex32(const char* hex, uint8_t out[32]);

const char* resultText(Result r);

}  // namespace otaverify
