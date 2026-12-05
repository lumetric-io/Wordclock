#pragma once

// The Ed25519 primitive behind otaverify::verifyManifest() on a clock.
// Device-only: the native tests inject their own.

#include <stddef.h>
#include <stdint.h>

namespace otaverify {

bool sodiumVerify(const uint8_t sig[64], const uint8_t* msg, size_t len, const uint8_t key[32]);

// Checks the primitive against a fixed known answer: a good signature has to
// pass and the same signature over a changed message has to fail. Call it
// before trusting a verdict; a library that says yes to everything, or one
// that failed to initialise, is found here and not by accepting an update.
// The key pair behind the vector was made for this purpose and thrown away.
bool sodiumSelfTest();

}  // namespace otaverify
