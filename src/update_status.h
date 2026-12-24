#pragma once

#include <stdint.h>

bool is_update_running();
void set_update_running(bool running);

// How the last update check ended, and how long ago.
//
// Every check passes through here, whoever started it: the one at startup, the
// one at 02:00, the button in the web UI, MQTT, and the fleet command
// check_update (device_commands.h). The heartbeat reports both values, which
// does two things. It is what lets the portal close a check_update command,
// since nothing in that protocol is acknowledged. And it answers, for any clock
// and without a command, the question the fleet could not answer before: is
// this clock not updating because there is nothing for it, or because it cannot
// get there?
//
// Kept in RAM. After a restart the answer is None until the next check, and a
// check that installs something always ends in a restart, so "installed" is
// not a value: the new firmware version on the next beat says that.
enum class UpdateCheckResult : uint8_t {
  None = 0,  // no check has finished since this start
  Current,   // the channel was read and offers nothing this clock should install
  Failed,    // the channel or an image could not be fetched, checked or written
  Blocked,   // there is something to install, but the firmware has given up on
             // it after repeated attempts and this check may not try it again
};

// Called once at the end of every update check that returns.
void noteUpdateCheck(UpdateCheckResult result);

// "none", "current", "failed" or "blocked": the heartbeat field `updateCheck`.
const char* updateCheckResultName();

// Whole seconds since the last check finished, or -1 while the result is None:
// the heartbeat field `updateCheckAge`, left out when negative.
long updateCheckAgeSeconds();

#ifdef PIO_UNIT_TESTING
// The one thing this file does that a native build cannot is read the time
// since start, so that is substituted and the arithmetic stays the real one.
void updateStatusTestReset();
void updateStatusTestSetUptimeSeconds(uint32_t seconds);
#endif
