#include <gtest/gtest.h>

#include <cstring>
#include <string>

// The real decision code. Only the Ed25519 primitive is substituted: there is
// no libsodium on the test host, and what is under test here is everything
// around the primitive. The primitive itself is checked on the clock against a
// fixed known answer (sodiumSelfTest) and from the tooling side by
// tools/test-sign-artifact.sh.
#include "../../src/ota_verify.cpp"

using namespace otaverify;

namespace {

const uint8_t KEYS[2][kKeyLen] = {
    {1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1},
    {2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2},
};
const uint8_t STRANGER[kKeyLen] = {9, 9, 9};

int g_verifyCalls = 0;

// Stand-in signature: the key, then a digest of the message. Enough to tell
// "this key over these bytes" from everything else.
void fakeSign(const std::string& msg, const uint8_t key[kKeyLen], uint8_t sig[kSigLen]) {
  memcpy(sig, key, kKeyLen);
  uint32_t h = 2166136261u;
  for (unsigned char c : msg) h = (h ^ c) * 16777619u;
  for (size_t i = 0; i < 32; ++i) {
    h = (h ^ (uint32_t)i) * 16777619u;
    sig[32 + i] = (uint8_t)(h >> 24);
  }
}

bool fakeVerify(const uint8_t sig[kSigLen], const uint8_t* msg, size_t len,
                const uint8_t key[kKeyLen]) {
  ++g_verifyCalls;
  uint8_t expect[kSigLen];
  fakeSign(std::string((const char*)msg, len), key, expect);
  return memcmp(sig, expect, kSigLen) == 0;
}

std::string b64(const uint8_t* data, size_t n) {
  static const char* T = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  for (size_t i = 0; i < n; i += 3) {
    uint32_t v = data[i] << 16;
    if (i + 1 < n) v |= data[i + 1] << 8;
    if (i + 2 < n) v |= data[i + 2];
    out += T[(v >> 18) & 63];
    out += T[(v >> 12) & 63];
    out += (i + 1 < n) ? T[(v >> 6) & 63] : '=';
    out += (i + 2 < n) ? T[v & 63] : '=';
  }
  return out;
}

std::string sigFor(const std::string& body, const uint8_t key[kKeyLen]) {
  uint8_t sig[kSigLen];
  fakeSign(body, key, sig);
  return b64(sig, kSigLen);
}

const char* HASH = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
const char* PREFIX = "https://ota.chronolett.com/";

std::string firmwareManifest(const char* product = "nextgen-50x50",
                             const char* url = "https://ota.chronolett.com/nextgen-50x50/artifacts/x/firmware.bin") {
  return std::string("{\n  \"schema\": 1,\n  \"product\": \"") + product +
         "\",\n  \"version\": \"nextgen-50x50-26.12.10\",\n  \"filesize\": 1241085,\n"
         "  \"sha256\": \"" + HASH + "\",\n  \"url\": \"" + url + "\"\n}\n";
}

std::string fsManifest() {
  return std::string("{\"product\":\"nextgen-50x50\",\"fs\":\"littlefs\","
                     "\"version\":\"nextgen-50x50-26.12.10\",\"filesize\":3145728,"
                     "\"sha256\":\"") + HASH +
         "\",\"url\":\"https://ota.chronolett.com/nextgen-50x50/artifacts/x/fs.bin\"}";
}

Result run(const std::string& body, const std::string& sig, Manifest& m,
           Kind kind = Kind::Firmware, const char* product = "nextgen-50x50") {
  return verifyManifest((const uint8_t*)body.data(), body.size(), sig.c_str(), KEYS, 2,
                        fakeVerify, product, kind, PREFIX, m);
}

TEST(OtaVerify, AcceptsAManifestSignedByTheActiveKey) {
  const std::string body = firmwareManifest();
  Manifest m;
  ASSERT_EQ(Result::Ok, run(body, sigFor(body, KEYS[0]), m));
  EXPECT_STREQ("nextgen-50x50-26.12.10", m.version);
  EXPECT_STREQ("https://ota.chronolett.com/nextgen-50x50/artifacts/x/firmware.bin", m.url);
  EXPECT_EQ(1241085u, m.size);
  EXPECT_EQ(0x01, m.sha256[0]);
  EXPECT_EQ(0xef, m.sha256[31]);
}

// The reason there are two keys: losing the active one must not strand the fleet.
TEST(OtaVerify, AcceptsAManifestSignedByTheBackupKey) {
  const std::string body = firmwareManifest();
  Manifest m;
  EXPECT_EQ(Result::Ok, run(body, sigFor(body, KEYS[1]), m));
}

TEST(OtaVerify, AcceptsASignatureFileWithATrailingNewline) {
  const std::string body = firmwareManifest();
  Manifest m;
  EXPECT_EQ(Result::Ok, run(body, sigFor(body, KEYS[0]) + "\n", m));
}

TEST(OtaVerify, RefusesAKeyThatIsNotTrusted) {
  const std::string body = firmwareManifest();
  Manifest m;
  EXPECT_EQ(Result::SignatureInvalid, run(body, sigFor(body, STRANGER), m));
  EXPECT_EQ('\0', m.url[0]);
  EXPECT_EQ(0u, m.size);
}

// One changed byte anywhere in the signed bytes, including whitespace.
TEST(OtaVerify, RefusesAManifestChangedAfterSigning) {
  const std::string body = firmwareManifest();
  const std::string sig = sigFor(body, KEYS[0]);
  Manifest m;
  for (size_t i = 0; i < body.size(); ++i) {
    std::string tampered = body;
    tampered[i] = (char)(tampered[i] ^ 0x01);
    ASSERT_EQ(Result::SignatureInvalid, run(tampered, sig, m)) << "byte " << i;
  }
  EXPECT_EQ(Result::SignatureInvalid, run(body + " ", sig, m));
}

TEST(OtaVerify, RefusesASignatureForAnotherManifest) {
  const std::string body = firmwareManifest();
  const std::string other = fsManifest();
  Manifest m;
  EXPECT_EQ(Result::SignatureInvalid, run(body, sigFor(other, KEYS[0]), m));
}

TEST(OtaVerify, RefusesMalformedSignaturesWithoutAskingThePrimitive) {
  const std::string body = firmwareManifest();
  const std::string good = sigFor(body, KEYS[0]);
  Manifest m;
  g_verifyCalls = 0;
  EXPECT_EQ(Result::SignatureMalformed, run(body, "", m));
  EXPECT_EQ(Result::SignatureMalformed, run(body, good.substr(0, 87), m));
  EXPECT_EQ(Result::SignatureMalformed, run(body, good + "A", m));
  EXPECT_EQ(Result::SignatureMalformed, run(body, "<html>404 Not Found</html>", m));
  std::string bad = good;
  bad[10] = '*';
  EXPECT_EQ(Result::SignatureMalformed, run(body, bad, m));
  // Same 64 bytes, non-zero padding bits: a second spelling of one signature.
  // The last data character carries two signature bits and four padding bits;
  // 'A' 'Q' 'g' 'w' are the four with clean padding, the one after each is not.
  std::string padded = good;
  ASSERT_NE(std::string::npos, std::string("AQgw").find(padded[85]));
  padded[85] = (char)(padded[85] + 1);
  EXPECT_EQ(Result::SignatureMalformed, run(body, padded, m));
  EXPECT_EQ(Result::SignatureMalformed,
            verifyManifest((const uint8_t*)body.data(), body.size(), nullptr, KEYS, 2,
                           fakeVerify, "nextgen-50x50", Kind::Firmware, PREFIX, m));
  EXPECT_EQ(0, g_verifyCalls);
}

TEST(OtaVerify, RefusesWhenThereAreNoKeysOrNoPrimitive) {
  const std::string body = firmwareManifest();
  const std::string sig = sigFor(body, KEYS[0]);
  Manifest m;
  EXPECT_EQ(Result::SignatureInvalid,
            verifyManifest((const uint8_t*)body.data(), body.size(), sig.c_str(), KEYS, 0,
                           fakeVerify, "nextgen-50x50", Kind::Firmware, PREFIX, m));
  EXPECT_EQ(Result::SignatureInvalid,
            verifyManifest((const uint8_t*)body.data(), body.size(), sig.c_str(), KEYS, 2,
                           nullptr, "nextgen-50x50", Kind::Firmware, PREFIX, m));
}

TEST(OtaVerify, RefusesAnEmptyOrOversizedManifest) {
  Manifest m;
  EXPECT_EQ(Result::ManifestTooLarge, run("", "x", m));
  const std::string big(kMaxManifestLen + 1, ' ');
  EXPECT_EQ(Result::ManifestTooLarge, run(big, sigFor(big, KEYS[0]), m));
}

// Validly signed, but for a different clock: a 105x105 image on a 50x50.
TEST(OtaVerify, RefusesAManifestForAnotherProduct) {
  const std::string body = firmwareManifest("nextgen-logo-105x105");
  Manifest m;
  EXPECT_EQ(Result::ProductMismatch, run(body, sigFor(body, KEYS[0]), m));
  const std::string mine = firmwareManifest();
  EXPECT_EQ(Result::ProductMismatch,
            run(mine, sigFor(mine, KEYS[0]), m, Kind::Firmware, "nextgen-mini"));
}

TEST(OtaVerify, RefusesAFilesystemManifestOfferedAsFirmwareAndTheReverse) {
  const std::string fs = fsManifest();
  const std::string fw = firmwareManifest();
  Manifest m;
  EXPECT_EQ(Result::KindMismatch, run(fs, sigFor(fs, KEYS[0]), m, Kind::Firmware));
  EXPECT_EQ(Result::KindMismatch, run(fw, sigFor(fw, KEYS[0]), m, Kind::Filesystem));
  EXPECT_EQ(Result::Ok, run(fs, sigFor(fs, KEYS[0]), m, Kind::Filesystem));
  EXPECT_EQ(3145728u, m.size);
}

TEST(OtaVerify, RefusesAUrlOutsideTheUpdateHost) {
  Manifest m;
  for (const char* url : {"http://ota.chronolett.com/nextgen-50x50/firmware.bin",
                          "https://ota.chronolett.com.evil.example/firmware.bin",
                          "https://ota2.chronolett.com/firmware.bin"}) {
    const std::string body = firmwareManifest("nextgen-50x50", url);
    EXPECT_EQ(Result::UrlNotAllowed, run(body, sigFor(body, KEYS[0]), m)) << url;
    EXPECT_EQ('\0', m.url[0]);
  }
}

Result runJson(const std::string& body) {
  Manifest m;
  return run(body, sigFor(body, KEYS[0]), m);
}

TEST(OtaVerify, RefusesSignedManifestsWithUnusableContent) {
  const std::string url = "\"url\":\"https://ota.chronolett.com/f.bin\"";
  const std::string head = "{\"product\":\"nextgen-50x50\",";
  const std::string hash = std::string("\"sha256\":\"") + HASH + "\",";
  EXPECT_EQ(Result::JsonInvalid, runJson("not json"));
  EXPECT_EQ(Result::JsonInvalid, runJson("[1,2]"));
  EXPECT_EQ(Result::FieldMissing, runJson(head + hash + "\"filesize\":10," + url + "}"));
  EXPECT_EQ(Result::FieldMissing, runJson(head + "\"version\":\"1.2.3\"," + hash + "\"filesize\":10}"));
  EXPECT_EQ(Result::HashMalformed, runJson(head + "\"version\":\"1.2.3\",\"filesize\":10," + url + "}"));
  EXPECT_EQ(Result::HashMalformed,
            runJson(head + "\"version\":\"1.2.3\",\"sha256\":\"abc\",\"filesize\":10," + url + "}"));
  EXPECT_EQ(Result::SizeInvalid, runJson(head + "\"version\":\"1.2.3\"," + hash + url + "}"));
  EXPECT_EQ(Result::SizeInvalid,
            runJson(head + "\"version\":\"1.2.3\"," + hash + "\"filesize\":0," + url + "}"));
  EXPECT_EQ(Result::SizeInvalid,
            runJson(head + "\"version\":\"1.2.3\"," + hash + "\"filesize\":-5," + url + "}"));
  EXPECT_EQ(Result::SizeInvalid,
            runJson(head + "\"version\":\"1.2.3\"," + hash + "\"filesize\":\"10\"," + url + "}"));
  const std::string longVersion(80, '1');
  EXPECT_EQ(Result::FieldMissing,
            runJson(head + "\"version\":\"" + longVersion + "\"," + hash + "\"filesize\":10," + url + "}"));
}

TEST(OtaVersion, NewerByDate) {
  EXPECT_TRUE(versionIsNewer("nextgen-50x50-26.12.10", "nextgen-50x50-26.12.09"));
  EXPECT_TRUE(versionIsNewer("nextgen-50x50-27.01.01", "nextgen-50x50-26.12.31"));
  EXPECT_TRUE(versionIsNewer("nextgen-50x50-26.10.01", "nextgen-50x50-26.9.30"));
  EXPECT_TRUE(versionIsNewer("nextgen-logo-105x105-26.12.10", "nextgen-logo-105x105-26.08.27"));
}

// What the old comparison got wrong: with a product prefix it found no numbers
// at all and called any different string newer.
TEST(OtaVersion, OlderOrEqualIsNeverNewer) {
  EXPECT_FALSE(versionIsNewer("nextgen-50x50-26.08.27", "nextgen-50x50-26.12.10"));
  EXPECT_FALSE(versionIsNewer("nextgen-50x50-26.12.10", "nextgen-50x50-26.12.10"));
  EXPECT_FALSE(versionIsNewer("nextgen-50x50-26.08.27-rc.9", "nextgen-50x50-26.08.27"));
}

TEST(OtaVersion, ReleaseCandidatesOrderBelowTheirRelease) {
  EXPECT_TRUE(versionIsNewer("nextgen-50x50-26.09.01", "nextgen-50x50-26.09.01-rc.4"));
  EXPECT_TRUE(versionIsNewer("nextgen-50x50-26.09.01-rc.10", "nextgen-50x50-26.09.01-rc.9"));
  EXPECT_FALSE(versionIsNewer("nextgen-50x50-26.09.01-rc.4", "nextgen-50x50-26.09.01-rc.4"));
  EXPECT_TRUE(versionIsNewer("nextgen-50x50-26.09.02-rc.1", "nextgen-50x50-26.09.01"));
}

// The shapes on the live channels on 2026-12-05, and the suffixes
// publish-ota.sh adds for the develop and early channels.
TEST(OtaVersion, HandlesEveryShapeThePipelineProduces) {
  EXPECT_TRUE(versionIsNewer("nextgen-50x50-26.08.27", "nextgen-50x50-26.08.20-dev.7"));
  EXPECT_TRUE(versionIsNewer("nextgen-50x50-26.08.20-dev.8", "nextgen-50x50-26.08.20-dev.7"));
  EXPECT_FALSE(versionIsNewer("nextgen-50x50-26.08.20-dev.7", "nextgen-50x50-26.08.20-dev.7"));
  EXPECT_TRUE(versionIsNewer("nextgen-50x50-26.09.01-rc.1", "nextgen-50x50-26.09.01-dev.9"));
  EXPECT_FALSE(versionIsNewer("nextgen-50x50-26.09.01-dev.9", "nextgen-50x50-26.09.01-rc.1"));
  EXPECT_TRUE(versionIsNewer("nextgen-50x50-26.12.10-early", "nextgen-50x50-26.12.09"));
  EXPECT_TRUE(versionIsNewer("nextgen-50x50-26.12.10", "nextgen-50x50-26.12.10-early"));
  EXPECT_FALSE(versionIsNewer("nextgen-50x50-26.12.10-early", "nextgen-50x50-26.12.10"));
  EXPECT_TRUE(versionIsNewer("nextgen-50x50-26.12.10-dev", "nextgen-50x50-26.12.09-rc.3"));
  EXPECT_TRUE(versionIsNewer("nextgen-logo-105x105-26.12.1", "nextgen-logo-105x105-26.8.26"));
  EXPECT_TRUE(versionIsNewer("nextgen-50x50-26.12.10-rc.2+build5", "nextgen-50x50-26.12.10-rc.1"));
  EXPECT_TRUE(versionIsNewer("nextgen-50x50-26.12.10-beta.1", "nextgen-50x50-26.12.09"));
}

TEST(OtaVersion, UnparseableIsNeverNewer) {
  EXPECT_FALSE(versionIsNewer("", "nextgen-50x50-26.12.10"));
  EXPECT_FALSE(versionIsNewer("latest", "nextgen-50x50-26.12.10"));
  EXPECT_FALSE(versionIsNewer("nextgen-50x50-99.99", "nextgen-50x50-26.12.10"));
  EXPECT_FALSE(versionIsNewer("nextgen-50x50-99.99.99-", "nextgen-50x50-26.12.10"));
  EXPECT_FALSE(versionIsNewer("nextgen-50x50-99.99.99-rc.", "nextgen-50x50-26.12.10"));
  EXPECT_FALSE(versionIsNewer("nextgen-50x50-99.99.99-rc.1.2", "nextgen-50x50-26.12.10"));
  EXPECT_FALSE(versionIsNewer("nextgen-50x50-99.99.99 ", "nextgen-50x50-26.12.10"));
  EXPECT_FALSE(versionIsNewer("nextgen-50x50-99.99.99", "garbage"));
  EXPECT_FALSE(versionIsNewer(nullptr, "nextgen-50x50-26.12.10"));
  EXPECT_FALSE(versionIsNewer("nextgen-50x50-9999999.1.1", "nextgen-50x50-26.12.10"));
}

TEST(OtaVersion, HandlesTheOlderTagShapes) {
  EXPECT_TRUE(versionIsNewer("v26.2.2", "v26.2.2-rc.9"));
  EXPECT_TRUE(versionIsNewer("26.2.3", "26.2.2"));
  EXPECT_TRUE(versionIsNewer("mini-26.3.1", "mini-26.2.9"));
}

TEST(OtaInstallDecision, AutomaticCheckOnlyMovesForward) {
  EXPECT_TRUE(shouldInstall("nextgen-50x50-26.12.10", "nextgen-50x50-26.12.09", false));
  EXPECT_FALSE(shouldInstall("nextgen-50x50-26.08.27", "nextgen-50x50-26.09.01-rc.4", false));
  EXPECT_FALSE(shouldInstall("nextgen-50x50-26.12.10", "nextgen-50x50-26.12.10", false));
}

// Develop or early back to stable: stable is older, and has to be installed.
TEST(OtaInstallDecision, ChannelSwitchMayGoBackInVersion) {
  EXPECT_TRUE(shouldInstall("nextgen-50x50-26.08.27", "nextgen-50x50-26.09.01-rc.4", true));
  EXPECT_TRUE(shouldInstall("nextgen-50x50-26.08.27", "nextgen-50x50-26.08.20-dev.7", true));
  EXPECT_TRUE(shouldInstall("nextgen-50x50-26.12.10", "nextgen-50x50-26.12.09", true));
}

TEST(OtaInstallDecision, ChannelSwitchDoesNotReinstallTheSameOrInstallGarbage) {
  EXPECT_FALSE(shouldInstall("nextgen-50x50-26.12.10", "nextgen-50x50-26.12.10", true));
  EXPECT_FALSE(shouldInstall("latest", "nextgen-50x50-26.12.10", true));
  EXPECT_FALSE(shouldInstall("", "nextgen-50x50-26.12.10", true));
  EXPECT_FALSE(shouldInstall(nullptr, "nextgen-50x50-26.12.10", true));
}

TEST(OtaDigest, ComparesAllBytes) {
  uint8_t a[32], b[32];
  ASSERT_TRUE(parseHex32(HASH, a));
  memcpy(b, a, 32);
  EXPECT_TRUE(digestEquals(a, b));
  b[31] ^= 1;
  EXPECT_FALSE(digestEquals(a, b));
  b[31] ^= 1;
  b[0] ^= 0x80;
  EXPECT_FALSE(digestEquals(a, b));
  EXPECT_FALSE(parseHex32("zz23456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef", a));
  EXPECT_FALSE(parseHex32(nullptr, a));
}

}  // namespace

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
