#pragma once

#include <Arduino.h>

// Why the update check should write the filesystem, or not.
//
// The version marker inside the filesystem only says that an install ran, not
// that the flash holds what was sent: firmware up to 26.12.16-dev.4 never read
// it back. A clock was found with the marker in place and a damaged stylesheet,
// and every later check answered "already latest". So a filesystem that was not
// verified is written again, once per version.
enum class FsInstall { UpToDate, NewVersion, Unverified };

// offered:  version in the manifest
// marker:   version in the filesystem itself
// verified: version this clock last read back and found right (NVS)
// retried:  version that already had its one extra install (NVS)
inline FsInstall fsInstallNeeded(const String& offered, const String& marker,
                                 const String& verified, const String& retried) {
  if (offered.length() == 0 || !(offered == marker)) return FsInstall::NewVersion;
  if (offered == verified || offered == retried) return FsInstall::UpToDate;
  return FsInstall::Unverified;
}
