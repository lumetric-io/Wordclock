#pragma once

#include <Arduino.h>

// Decisions of the update flow that do not need hardware.

// What one attempt to download and write an image came to.
enum class FlashAttempt { Ok, DownloadFailed, WriteFailed };

// Transmit power during an update, in the units of wifi_power_t (0.25 dBm).
//
// At full power the transmitter pulls the 3.3 V rail below what the flash needs
// (2.7 V) while it is being written, and the brownout detector only reacts at
// 2.44 V. Measured on 2026-12-17 on a bare board: below 2.67 V in about 40% of
// the writes at 20 dBm, never below 2.84 V at 8.5 dBm, same download time.
static const int UPDATE_TX_POWER_START = 34;  // 8.5 dBm

// Only a failed download is a reason to transmit louder: a clock far from the
// access point may not be heard at 8.5 dBm. A failed write is a reason not to.
inline int nextUpdateTxPower(int current, FlashAttempt last) {
  if (last != FlashAttempt::DownloadFailed) return current;
  if (current < 52) return 52;  // 13 dBm
  return 78;                    // 19.5 dBm
}

// Resets or power cuts during the same update before a clock stops trying it at
// every startup.
static const int MAX_INTERRUPTED_UPDATES = 3;

// Which filesystem manifest this firmware follows.
//
// Firmware up to 26.08.27 writes the filesystem without reading it back and
// calls a damaged one installed. A channel can therefore keep fs_manifest_url on
// the filesystem those clocks already have, so they update only their firmware
// (which the chip does verify), and offer the new one in a field they ignore.
inline String chooseFsManifestUrl(const String& url, const String& verifiedUrl) {
  return verifiedUrl.length() ? verifiedUrl : url;
}
