#include "update_status.h"

#ifdef PIO_UNIT_TESTING

static uint32_t s_testUptimeSeconds = 0;
static uint32_t uptimeSeconds() { return s_testUptimeSeconds; }

#else

#include <esp_timer.h>

// esp_timer rather than millis(): millis() wraps after 49.7 days, and an age
// that jumps back to zero would tell the portal a check had just run.
static uint32_t uptimeSeconds() {
  return static_cast<uint32_t>(esp_timer_get_time() / 1000000LL);
}

#endif

static volatile bool g_updateRunning = false;

bool is_update_running() {
  return g_updateRunning;
}

void set_update_running(bool running) {
  g_updateRunning = running;
}

// Two single words, because the check started from the web UI runs in a task
// of its own while the heartbeat reads these from loop(). A reader can catch
// the new time with the old result for one beat; it can never read half a
// value.
static volatile uint8_t g_checkResult = static_cast<uint8_t>(UpdateCheckResult::None);
static volatile uint32_t g_checkDoneAtSeconds = 0;

void noteUpdateCheck(UpdateCheckResult result) {
  g_checkDoneAtSeconds = uptimeSeconds();
  g_checkResult = static_cast<uint8_t>(result);
}

const char* updateCheckResultName() {
  switch (static_cast<UpdateCheckResult>(g_checkResult)) {
    case UpdateCheckResult::Current: return "current";
    case UpdateCheckResult::Failed:  return "failed";
    case UpdateCheckResult::Blocked: return "blocked";
    case UpdateCheckResult::None:    break;
  }
  return "none";
}

long updateCheckAgeSeconds() {
  if (static_cast<UpdateCheckResult>(g_checkResult) == UpdateCheckResult::None) return -1;
  const uint32_t now = uptimeSeconds();
  const uint32_t done = g_checkDoneAtSeconds;
  return now >= done ? static_cast<long>(now - done) : 0;
}

#ifdef PIO_UNIT_TESTING

void updateStatusTestReset() {
  g_updateRunning = false;
  g_checkResult = static_cast<uint8_t>(UpdateCheckResult::None);
  g_checkDoneAtSeconds = 0;
  s_testUptimeSeconds = 0;
}

void updateStatusTestSetUptimeSeconds(uint32_t seconds) { s_testUptimeSeconds = seconds; }

#endif
