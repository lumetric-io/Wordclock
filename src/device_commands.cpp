#include "device_commands.h"

#include <ArduinoJson.h>
#include <string.h>
#include <time.h>

#include "log.h"

#ifdef PIO_UNIT_TESTING

// Native stand-ins for the only two things this module does that a PC cannot:
// read the wall clock and restart the chip.
static bool s_testTimeValid = false;
static struct tm s_testTime = {};
static int s_testRestartCount = 0;

static bool readLocalTime(struct tm* out) {
  if (!s_testTimeValid) return false;
  *out = s_testTime;
  return true;
}

static void restartNow() { s_testRestartCount++; }

// The OTA channel reaches this module through two functions rather than
// through display_settings.h, and that indirection is the whole reason this
// file still compiles natively: that header is header-only and opens
// Preferences, so including it here would drag NVS into the test binary.
static String s_testChannel = "stable";
static String currentUpdateChannel() { return s_testChannel; }
static void applyUpdateChannel(const String& channel) { s_testChannel = channel; }

// Brightness, automatic updates and sell mode, for the same reason. The
// brightness stand-in clamps to the cap exactly as LedState::setBrightness()
// does, because that clamp is what a handler must not lean on.
static int s_testBrightness = 64;
static int s_testMaxBrightness = 255;
static bool s_testAutoUpdate = true;
static bool s_testSellMode = false;
static int currentBrightness() { return s_testBrightness; }
static int maxBrightness() { return s_testMaxBrightness; }
static void applyBrightness(int level) {
  s_testBrightness = level > s_testMaxBrightness ? s_testMaxBrightness : level;
}
static bool currentAutoUpdate() { return s_testAutoUpdate; }
static void applyAutoUpdate(bool on) { s_testAutoUpdate = on; }
static bool currentSellMode() { return s_testSellMode; }
static void applySellMode(bool on) { s_testSellMode = on; }

// The update check: whether this build has one that reports back, whether it
// can run right now, and the check itself. Only the last is out of reach on a
// PC; the first two are settable so the waiting and the refusal can be tested.
static bool s_testCheckSupported = true;
static bool s_testCheckPossible = true;
static int s_testCheckCount = 0;
static String s_testCheckChannel = "";
static bool updateCheckSupported() { return s_testCheckSupported; }
static bool updateCheckPossible() { return s_testCheckPossible; }
static void runUpdateCheck() {
  s_testCheckCount++;
  s_testCheckChannel = s_testChannel;
}

#else

#include "display_settings.h"
#include "led_state.h"
#include "mqtt_client.h"
#include "network_init.h"
#include "ota_updater.h"
#include "system_utils.h"
#include "update_status.h"

static String currentUpdateChannel() { return displaySettings.getUpdateChannel(); }
static void applyUpdateChannel(const String& channel) {
  displaySettings.setUpdateChannel(channel);
}

// None of the three needs a redraw from here: ClockDisplay::update() renders
// the effective time with the current brightness on every pass of loop(), so
// the face follows within one pass and fades as it does for the dashboard.
static int currentBrightness() { return ledState.getBrightness(); }
static int maxBrightness() { return MAX_BRIGHTNESS; }
static void applyBrightness(int level) { ledState.setBrightness(static_cast<uint8_t>(level)); }
static bool currentAutoUpdate() { return displaySettings.getAutoUpdate(); }
static void applyAutoUpdate(bool on) { displaySettings.setAutoUpdate(on); }
static bool currentSellMode() { return displaySettings.isSellMode(); }
static void applySellMode(bool on) { displaySettings.setSellMode(on); }

// Timeout 0: never block the render loop waiting for NTP. A clock whose time
// is not yet synced simply does not reboot, which is the intended behaviour
// and not a case worth waiting on.
static bool readLocalTime(struct tm* out) { return getLocalTime(out, 0); }

// safeRestart() flushes settings on the way out, as every other restart path
// in this firmware does.
static void restartNow() { safeRestart(); }

static bool updateCheckSupported() { return updateCheckReportsBack(); }

// Not while another check is under way: the one started from the web UI runs
// in a task of its own, and two of them writing the same slot is the one thing
// this must never cause. It waits its turn in deviceCommandsTick().
static bool updateCheckPossible() { return isWiFiConnected() && !is_update_running(); }

// The same wrapping the MQTT button gives its check, so the web UI answers
// "already running" meanwhile and Home Assistant shows the update state. What
// differs on purpose is the rule it runs under: the button's check tries a
// version whose update was interrupted too often, this one does not. It is the
// check from a distance, see ota_updater.h.
static void runUpdateCheck() {
  set_update_running(true);
  mqtt_publish_update_status(true);
  checkForFirmwareUpdateRemote();
  set_update_running(false);
  mqtt_publish_update_status(false);
}

#endif

// Caps, both firmware-side on purpose: a buggy or compromised portal must not
// be able to make a clock allocate its way into a reboot. The real portal
// hands over at most 4 commands and its bodies are a few hundred bytes.
static const size_t MAX_RESPONSE_BYTES = 4096;

// Raised from 4 to 6 when the whitelist grew to five kinds, to 9 when it grew
// to eight, and to 10 with the ninth. The table holds at most one pending
// command per kind, so one of each is a reachable state, and a cap below that
// would silently defer one of them to the next beat. Ten is the nine kinds
// plus the portal's noop. The portal's LIMIT mirrors it; both exist so a
// runaway issuer cannot make a clock parse an unbounded body. Firmware that
// still has the cap at six or nine reads that many and leaves the rest for the
// beat after.
static const int MAX_COMMANDS = 10;

// A reboot is refused below this uptime. This is what stops a clock whose RTC
// is stuck reading 04:00 from rebooting itself in a loop: each boot has to
// survive a quarter of an hour before the scheduled reboot can fire again.
static const unsigned long REBOOT_MIN_UPTIME_MS = 15UL * 60UL * 1000UL;

// The pending reboot lives in RAM only, deliberately. Losing it to a power cut
// is not a failure: the command is still pending server-side and comes back on
// the next beat.
static bool s_rebootArmed = false;
static bool s_rebootImmediate = false;
static int s_rebootHour = -1;
static int s_rebootMinute = -1;

// A requested update check waits here until deviceCommandsTick() can run it.
// RAM only, like the reboot and for the same reason. s_checkLastId is the
// command that asked last, kept after its check has run: that is what makes a
// command handed over again a no-op instead of a second check.
static bool s_checkRequested = false;
static bool s_checkAnySeen = false;
static int s_checkLastId = 0;

static bool parseLogLevel(const char* name, LogLevel& out) {
  if (strcmp(name, "debug") == 0) { out = LOG_LEVEL_DEBUG; return true; }
  if (strcmp(name, "info") == 0)  { out = LOG_LEVEL_INFO;  return true; }
  if (strcmp(name, "warn") == 0)  { out = LOG_LEVEL_WARN;  return true; }
  if (strcmp(name, "error") == 0) { out = LOG_LEVEL_ERROR; return true; }
  return false;
}

// Strict HH:MM, 24 hour. The portal validates this too; it is re-checked here
// because the whole point of a firmware-side whitelist is that it holds even
// when the other end is wrong.
static bool parseHourMinute(const char* at, int& hour, int& minute) {
  if (strlen(at) != 5) return false;
  if (at[2] != ':') return false;
  for (int i = 0; i < 5; i++) {
    if (i == 2) continue;
    if (at[i] < '0' || at[i] > '9') return false;
  }
  const int h = (at[0] - '0') * 10 + (at[1] - '0');
  const int m = (at[3] - '0') * 10 + (at[4] - '0');
  if (h > 23 || m > 59) return false;
  hour = h;
  minute = m;
  return true;
}

static void applySetLogLevel(JsonObjectConst args, int id) {
  const char* level = args["level"];
  if (!level) {
    logWarn("Fleet command set_log_level without a level, ignored");
    return;
  }

  LogLevel target;
  if (!parseLogLevel(level, target)) {
    logWarn(String("Fleet command set_log_level with unknown level: ") + level);
    return;
  }

  // Already there. This is the common case, not the exception: the command
  // stays pending until the portal sees the new level on a *subsequent* beat,
  // so it is handed over at least once more after it has taken. Returning
  // early keeps that from writing NVS every hour for no change.
  if (LOG_LEVEL == target) return;

  setLogLevel(target);
  logWarn(String("Log level set to ") + level + " by fleet command #" + id);
}

// The counterpart to set_log_level, and only worth having alongside it. Turning
// a distant clock up to `debug` buys nothing if the fault shows during boot:
// delete-on-boot defaults to on, so the log describing the boot is wiped by the
// boot after it. This is the switch that makes remote diagnosis of a boot
// problem possible at all.
//
// Commandable in both directions on purpose. Off is not a safe resting state —
// the mini's 1.25 MB partition fills — so whoever turns it off must be able to
// turn it back on without a house call. The firmware is not defenceless if they
// forget: logEnableFileSink() wipes /logs unconditionally below 64 kB free, and
// LOG_RETENTION_DAYS still prunes at every file open.
static void applySetLogDeleteOnBoot(JsonObjectConst args, int id) {
  JsonVariantConst enabled = args["enabled"];
  if (!enabled.is<bool>()) {
    logWarn("Fleet command set_log_delete_on_boot without a boolean, ignored");
    return;
  }

  const bool target = enabled.as<bool>();

  // Same reason as set_log_level: the command is handed over at least once more
  // after it has taken, because the portal only learns it took from a later
  // beat. Returning early keeps that from writing NVS every hour for no change.
  if (getLogDeleteOnBoot() == target) return;

  setLogDeleteOnBoot(target);
  logWarn(String("Log delete-on-boot set to ") + (target ? "on" : "off") +
          " by fleet command #" + id);
}

// The third leg of the same triangle: how much is logged (set_log_level),
// whether it survives a boot (set_log_delete_on_boot), and how long it is
// kept. The three are not interchangeable. Retention pruning runs only when
// the log file is opened, which is at boot and at midnight, so a clock with
// delete-on-boot off but retention at the default 1 day still loses yesterday
// at the first midnight. That is enough to read one boot and not enough to
// catch anything intermittent.
//
// Range is 1 to 10, and out of range is REFUSED rather than clamped. The
// setter clamps, which would be the friendly thing to do everywhere else and
// is exactly wrong here: a portal asking for 30 and a device reporting 10
// means the completion test can never match, so the command would be re-sent
// until it expired and then be reported as stuck having worked perfectly.
static void applySetLogRetentionDays(JsonObjectConst args, int id) {
  JsonVariantConst days = args["days"];
  if (!days.is<int>()) {
    logWarn("Fleet command set_log_retention_days without a number, ignored");
    return;
  }

  const int target = days.as<int>();
  if (target < 1 || target > 10) {
    logWarn(String("Fleet command set_log_retention_days out of range: ") + target);
    return;
  }

  if ((int)getLogRetentionDays() == target) return;

  setLogRetentionDays((uint32_t)target);
  logWarn(String("Log retention set to ") + target + " days by fleet command #" + id);
}

// The one command here that costs no heartbeat field at all: the beat has
// reported `channel` since long before P4.10, so the completion test was
// already in the data.
//
// It sits just inside the policy line rather than comfortably inside it. The
// customer cannot see the channel from the clock face, but it does decide
// which firmware they receive, so this is for moving one unit to `early` for a
// release test and moving it back, not for steering the fleet. Anything that
// changes what a customer's clock looks like stays out.
//
// Validated here even though the portal validates too, and for a sharper
// reason than the usual belt and braces: setUpdateChannel() silently falls
// back to "stable" on an unknown value, so passing a typo straight through
// would quietly move a clock to a channel nobody asked for, and the command
// asking for it could never close.
static void applySetUpdateChannel(JsonObjectConst args, int id) {
  const char* channel = args["channel"];
  if (!channel) {
    logWarn("Fleet command set_update_channel without a channel, ignored");
    return;
  }

  if (strcmp(channel, "stable") != 0 &&
      strcmp(channel, "early") != 0 &&
      strcmp(channel, "develop") != 0) {
    logWarn(String("Fleet command set_update_channel with unknown channel: ") + channel);
    return;
  }

  if (currentUpdateChannel() == channel) return;

  applyUpdateChannel(String(channel));
  logWarn(String("Update channel set to ") + channel + " by fleet command #" + id);
}

// The first of the two kinds that change what the customer sees, see the
// header for why the line moved. The beat has carried `brightness` for as long
// as there has been a beat, so this one costs no heartbeat field.
//
// 0 to the product's cap, and out of range is REFUSED rather than clamped, for
// the same reason as the retention window: LedState::setBrightness() clamps to
// MAX_BRIGHTNESS, so a portal asking for 255 on a product capped lower would
// wait for a value the beat never reports. A number with a fraction is not a
// level either. 0 is accepted because the dashboard accepts it too; it is the
// operator who has to mean it.
//
// The customer's own setting is overwritten, which is the point and also the
// cost: there is no record on the clock of what it was before. The write to NVS
// is the deferred one every other brightness change gets.
static void applySetBrightness(JsonObjectConst args, int id) {
  JsonVariantConst level = args["level"];
  if (!level.is<int>()) {
    logWarn("Fleet command set_brightness without a whole number, ignored");
    return;
  }

  const int target = level.as<int>();
  if (target < 0 || target > maxBrightness()) {
    logWarn(String("Fleet command set_brightness out of range: ") + target);
    return;
  }

  if (currentBrightness() == target) return;

  applyBrightness(target);
  logWarn(String("Brightness set to ") + target + " by fleet command #" + id);
}

// Closes against `autoUpdate`, on the beat since long before this kind existed.
//
// It exists to undo a trap. Moving a clock to the develop channel switches
// automatic updates off and stores that, and moving it back to stable does not
// switch them on again, so a unit that was borrowed for one test stopped
// updating for good and only somebody at the clock could change that.
//
// On is refused while the unit follows develop. DisplaySettings forces the
// setting off there at every start, and the update check ignores it on that
// channel anyway, so applying it would report "on" for the rest of this boot,
// close the command, and mean nothing. Move the channel first; the portal hands
// commands over in the order they were issued and they are applied in order.
static void applySetAutoUpdate(JsonObjectConst args, int id) {
  JsonVariantConst enabled = args["enabled"];
  if (!enabled.is<bool>()) {
    logWarn("Fleet command set_auto_update without a boolean, ignored");
    return;
  }

  const bool target = enabled.as<bool>();
  if (target && currentUpdateChannel() == "develop") {
    logWarn("Fleet command set_auto_update on refused: the develop channel never updates by itself");
    return;
  }

  if (currentAutoUpdate() == target) return;

  applyAutoUpdate(target);
  logWarn(String("Automatic updates set to ") + (target ? "on" : "off") +
          " by fleet command #" + id);
}

// The second kind that changes what the customer sees: the fixed showroom time.
// It needs the `sellMode` heartbeat field to close, so unlike the two above it
// is a server-first change, and that field is worth having for its own sake: a
// clock was shipped with sell mode on and nothing in the fleet could tell.
//
// Sell mode lives in RAM only (display_settings.h), so "on" holds until the
// next start and "off" is also what any restart does. A command that is still
// pending after such a restart is simply applied again.
static void applySetSellMode(JsonObjectConst args, int id) {
  JsonVariantConst enabled = args["enabled"];
  if (!enabled.is<bool>()) {
    logWarn("Fleet command set_sell_mode without a boolean, ignored");
    return;
  }

  const bool target = enabled.as<bool>();
  if (currentSellMode() == target) return;

  applySellMode(target);
  logWarn(String("Sell time set to ") + (target ? "on" : "off") +
          " by fleet command #" + id);
}

// The one kind that is an action: run the update check now. No arguments, and
// any that come along are ignored, because there is nothing to choose: the
// clock checks the channel it follows and installs what the check at startup
// would install. It runs whether or not automatic updates are on, see the
// header.
//
// Idempotent by the command id. The portal closes this command on the first
// beat that reports a check finished after the handover, or a restart after
// it, so in the ordinary course it is handed over exactly once. Should it come
// again all the same, before the check could run or after it has, the id is
// the one this clock already acted on and nothing happens: one command is one
// check for as long as the clock stays up. After a restart the id is forgotten,
// and that is safe only because the portal closes the command on that restart
// and never hands it over again; without that rule a check that resets the
// chip would be repeated on every start until the command expired.
//
// Not run from here but from deviceCommandsTick(). This is still inside
// sendHeartbeat(), which has the rest of this response to read and its own
// bookkeeping to finish, and a check can take minutes and end in a restart.
// It also means a channel change handed over in the same response has been
// applied by the time the check looks at the channel, whatever order the two
// arrived in.
static void applyCheckUpdate(int id) {
  if (!updateCheckSupported()) {
    logWarn("Fleet command check_update ignored: this build has no update check that reports back");
    return;
  }

  if (s_checkAnySeen && s_checkLastId == id) return;

  s_checkAnySeen = true;
  s_checkLastId = id;
  s_checkRequested = true;
  logWarn(String("Update check requested by fleet command #") + id);
}

static void applyReboot(JsonObjectConst args, int id) {
  const char* at = args["at"];
  if (!at) at = "now";

  if (strcmp(at, "now") == 0) {
    if (!s_rebootArmed || !s_rebootImmediate) {
      logWarn(String("Reboot armed by fleet command #") + id);
    }
    s_rebootArmed = true;
    s_rebootImmediate = true;
    return;
  }

  int hour = 0;
  int minute = 0;
  if (!parseHourMinute(at, hour, minute)) {
    logWarn(String("Fleet command reboot with unusable time: ") + at);
    return;
  }

  // Re-arming the same target is what happens on every beat between issuing
  // and 04:00, up to eighteen times. It is harmless and must be silent.
  if (s_rebootArmed && !s_rebootImmediate &&
      s_rebootHour == hour && s_rebootMinute == minute) {
    return;
  }

  s_rebootArmed = true;
  s_rebootImmediate = false;
  s_rebootHour = hour;
  s_rebootMinute = minute;
  logWarn(String("Reboot scheduled for ") + at + " local time by fleet command #" + id);
}

void deviceCommandsHandleResponse(const String& body) {
  if (body.length() == 0 || body.length() > MAX_RESPONSE_BYTES) return;

  // Filtered parse: everything outside `commands[].{id,kind,args}` is dropped
  // during deserialization rather than after, so an unexpected field on the
  // response costs no heap at all.
  JsonDocument filter;
  filter["commands"][0]["id"] = true;
  filter["commands"][0]["kind"] = true;
  filter["commands"][0]["args"] = true;

  JsonDocument doc;
  if (deserializeJson(doc, body.c_str(), body.length(),
                      DeserializationOption::Filter(filter))) {
    return;  // silent: the beat itself already succeeded
  }

  JsonArrayConst commands = doc["commands"].as<JsonArrayConst>();
  if (commands.isNull()) return;

  int seen = 0;
  for (JsonObjectConst command : commands) {
    if (++seen > MAX_COMMANDS) break;

    const char* kind = command["kind"];
    if (!kind) continue;
    const int id = command["id"] | 0;
    JsonObjectConst args = command["args"].as<JsonObjectConst>();

    // The whitelist. An unknown kind is dropped, and dropping it silently
    // server-side is the design: the command stays pending, expires, and turns
    // up in the daily fleet brief. There is no protocol-level error path
    // because that would mean two failure channels to read instead of one.
    if (strcmp(kind, "set_log_level") == 0) {
      applySetLogLevel(args, id);
    } else if (strcmp(kind, "set_log_delete_on_boot") == 0) {
      applySetLogDeleteOnBoot(args, id);
    } else if (strcmp(kind, "set_log_retention_days") == 0) {
      applySetLogRetentionDays(args, id);
    } else if (strcmp(kind, "set_update_channel") == 0) {
      applySetUpdateChannel(args, id);
    } else if (strcmp(kind, "reboot") == 0) {
      applyReboot(args, id);
    } else if (strcmp(kind, "set_brightness") == 0) {
      applySetBrightness(args, id);
    } else if (strcmp(kind, "set_auto_update") == 0) {
      applySetAutoUpdate(args, id);
    } else if (strcmp(kind, "set_sell_mode") == 0) {
      applySetSellMode(args, id);
    } else if (strcmp(kind, "check_update") == 0) {
      applyCheckUpdate(id);
    } else {
      logWarn(String("Ignoring unknown fleet command: ") + kind);
    }
  }
}

void deviceCommandsTick(unsigned long nowMs) {
  // The update check first. If it installs something the clock restarts from
  // inside it, and a reboot due on this same pass would only have cost the
  // check its turn. The request is cleared before the check starts, not after,
  // for the reason given at the reboot below. No uptime guard here: the loop a
  // guard would have to break is broken by the portal, see applyCheckUpdate().
  if (s_checkRequested && updateCheckPossible()) {
    s_checkRequested = false;
    logWarn(String("Update check started by fleet command #") + s_checkLastId);
    runUpdateCheck();
  }

  if (!s_rebootArmed) return;

  // Also covers "now": a command that arrives during the first quarter hour
  // waits, which is the same loop guard seen from the other side.
  if (nowMs < REBOOT_MIN_UPTIME_MS) return;

  if (!s_rebootImmediate) {
    struct tm local = {};
    // An unsynced clock never reboots on a schedule it cannot read.
    if (!readLocalTime(&local)) return;
    if (local.tm_hour != s_rebootHour || local.tm_min != s_rebootMinute) return;
  }

  // Cleared before restarting, not after, so a restart that somehow returns
  // cannot re-enter here. No OTA guard is needed: an update runs synchronously
  // inside loop() and this tick cannot interleave with it.
  s_rebootArmed = false;
  s_rebootImmediate = false;
  logWarn("Rebooting on fleet command");
  restartNow();
}

#ifdef PIO_UNIT_TESTING

void deviceCommandsTestReset() {
  s_rebootArmed = false;
  s_rebootImmediate = false;
  s_rebootHour = -1;
  s_rebootMinute = -1;
  s_testTimeValid = false;
  s_testTime = {};
  s_testRestartCount = 0;
  s_testChannel = "stable";
  s_testBrightness = 64;
  s_testMaxBrightness = 255;
  s_testAutoUpdate = true;
  s_testSellMode = false;
  s_checkRequested = false;
  s_checkAnySeen = false;
  s_checkLastId = 0;
  s_testCheckSupported = true;
  s_testCheckPossible = true;
  s_testCheckCount = 0;
  s_testCheckChannel = "";
}

void deviceCommandsTestSetLocalTime(bool valid, int hour, int minute) {
  s_testTimeValid = valid;
  s_testTime = {};
  s_testTime.tm_hour = hour;
  s_testTime.tm_min = minute;
}

int deviceCommandsTestRestartCount() { return s_testRestartCount; }

bool deviceCommandsTestRebootArmed() { return s_rebootArmed; }

String deviceCommandsTestUpdateChannel() { return s_testChannel; }

int deviceCommandsTestBrightness() { return s_testBrightness; }
void deviceCommandsTestSetBrightness(int level) { s_testBrightness = level; }
void deviceCommandsTestSetMaxBrightness(int cap) { s_testMaxBrightness = cap; }
bool deviceCommandsTestAutoUpdate() { return s_testAutoUpdate; }
void deviceCommandsTestSetAutoUpdate(bool on) { s_testAutoUpdate = on; }
bool deviceCommandsTestSellMode() { return s_testSellMode; }
void deviceCommandsTestSetSellMode(bool on) { s_testSellMode = on; }

int deviceCommandsTestUpdateCheckCount() { return s_testCheckCount; }
bool deviceCommandsTestUpdateCheckPending() { return s_checkRequested; }
String deviceCommandsTestUpdateCheckChannel() { return s_testCheckChannel; }
void deviceCommandsTestSetUpdateCheckPossible(bool possible) { s_testCheckPossible = possible; }
void deviceCommandsTestSetUpdateCheckSupported(bool supported) { s_testCheckSupported = supported; }

#endif
