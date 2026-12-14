#pragma once

#include <Arduino.h>

// Bounds how often a clock rewrites its filesystem for one and the same
// version on offer.
//
// The update check compares the version marker inside the filesystem with the
// version the channel offers, and installs when they differ. That is only
// self-limiting when a successful install makes them equal. When it does not
// (the partition cannot be mounted, the marker does not survive, the chip
// reads its own flash wrongly) the check sees "different" again on the next
// boot and installs again. A release up to 26.08.27 also restarted after every
// such install, which made it a loop of download, 3 MB rewrite and reboot
// every half minute, for as long as the clock had power. Seen on a chip with a
// defective flash interface (2026-12-13).
//
// So every install that touches the partition is counted against the version
// it was for, in NVS, because the count has to survive the reboot it guards
// against. After kMaxAttempts the clock leaves that version alone. It tries
// again when a different version is offered, or when somebody asks for an
// update by hand.
namespace FsUpdateGuard {

constexpr uint8_t kMaxAttempts = 3;

// May this version be installed automatically?
bool mayAttempt(const char* version);

// Call before the write starts, so a power cut or a crash during the write
// counts too. A different version than the one on record starts from one.
void recordAttempt(const char* version);

// The attempt never reached the partition (download refused, no connection):
// take it off again. Nothing was worn and nothing was learned.
void forgetAttempt(const char* version);

// The installed filesystem reads back as the version on offer. Clears the
// record; writes nothing when there is none, so an ordinary check costs no
// flash write.
void confirm();

// An operator asked for an update explicitly: start counting afresh.
void reset();

// For the log line and the tests.
uint8_t attempts(const char* version);

}  // namespace FsUpdateGuard
