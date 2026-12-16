#pragma once

#include <Arduino.h>
#include <string.h>
#include <time.h>

// The decisions behind pruning /logs, apart from the filesystem calls so the
// native tests run the same code as the clock.

// Before this (2022-01-01) the clock has not had NTP yet.
static const time_t LOG_TIME_VALID_AFTER = 1640995200;

// Full path of an entry in /logs. File::name() returns only the file name on
// this core, and FS::remove() refuses a path that does not start with '/'.
// Passing the one to the other made every delete fail without a trace.
inline String logFilePath(const String& entryName) {
  const char* name = entryName.c_str();
  const char* slash = strrchr(name, '/');  // /logs has no subdirectories
  return String("/logs/") + String(slash ? slash + 1 : name);
}

inline bool logFileExpired(bool unsynced, time_t lastWrite, time_t now, uint32_t retentionDays) {
  // Without a valid time on both sides there is no age. That matters most for
  // unsynced.log of this very boot: it carries a 1970 time stamp and still has
  // to be converted by logRewriteUnsynced(), which also removes it.
  if (now < LOG_TIME_VALID_AFTER || lastWrite < LOG_TIME_VALID_AFTER) return false;
  const uint32_t days = unsynced ? 1 : retentionDays;
  if (days == 0) return false;
  return lastWrite < now - static_cast<time_t>(days) * 86400;
}
