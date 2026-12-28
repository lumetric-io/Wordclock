#pragma once

#include <stdint.h>

// How long a client on the config portal's access point holds off the
// reconnect attempts. An attempt makes the radio leave the portal's channel to
// scan, which a person filling in the form notices as a page that stalls. The
// hold has an end because a phone that joined the portal by itself and stays
// there must not keep the clock offline for good.
static const unsigned long PORTAL_CLIENT_HOLD_MS = 10UL * 60UL * 1000UL;

// Decides whether the clock may look for its own network while the config
// portal is open. No hardware in here, so the native tests run the real thing.
struct PortalReconnectGate {
  bool clientPresent = false;
  unsigned long clientSinceMs = 0;

  bool allows(uint8_t clients, unsigned long nowMs) {
    if (clients == 0) {
      clientPresent = false;
      return true;
    }
    if (!clientPresent) {
      clientPresent = true;
      clientSinceMs = nowMs;
    }
    // Subtraction, not a deadline: millis() wraps after 49.7 days.
    return nowMs - clientSinceMs >= PORTAL_CLIENT_HOLD_MS;
  }

  void reset() { clientPresent = false; }
};
