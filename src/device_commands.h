#pragma once

#include <Arduino.h>

// Commands handed down by the fleet portal (P4.10).
//
// There is no second connection and no broker. The heartbeat response body has
// always been {"ok": true} and this firmware has always read it into a String
// and thrown it away; the portal now puts an optional `commands` array in that
// same body. So the downlink costs one authenticated TLS round trip that the
// clock was already making once an hour, and latency is up to an hour.
//
//   { "ok": true,
//     "commands": [ { "id": 41, "kind": "set_log_level",
//                     "args": { "level": "error" } } ] }
//
// Nothing is acknowledged. The portal decides a command is done by looking at
// what the next beat reports anyway (`logLevel` for set_log_level,
// `logDeleteOnBoot` for set_log_delete_on_boot, `logRetentionDays` for
// set_log_retention_days, `channel` for set_update_channel, `uptime` for
// reboot, `brightness` for set_brightness, `autoUpdate` for set_auto_update,
// `sellMode` for set_sell_mode, `updateCheckAge` or `uptime` for
// check_update), which is why every command must be idempotent: a pending one
// is handed over again on every single beat until the portal sees it took, or
// it expires. Applying the same command twenty times must be indistinguishable
// from applying it once.
//
// That is also the admission test for a new kind. A kind whose effect no
// heartbeat field reports can never close: it would be re-sent on every beat
// until it expired and then surface as a false `command_stuck` finding about a
// command that had worked. So a new kind either changes something the beat
// already carries, or it ships its reporting field in the same migration.
//
// The whitelist in the .cpp is the blast radius. Five kinds are diagnostic and
// operational: how much is logged, whether logs survive a boot, how long they
// are kept, which OTA channel the unit follows, and a restart. A sixth,
// set_auto_update, is operational too: it undoes the trap in which a clock that
// was once moved to the develop channel keeps automatic updates off for good.
//
// check_update is the first kind that is an action and not a setting: it makes
// the clock run its update check now instead of at 02:00 or at its next start.
// It reaches nothing the other kinds could not already reach, since moving the
// channel and restarting made a clock check too, and that restart is exactly
// what it saves: on 2026-12-24 a clock moved to `early` kept its old firmware
// until somebody sent it a reboot. The check runs whether or not automatic
// updates are on, as the button in the web UI does, because on develop they
// are never on and that is where a check on request is wanted most. An action
// leaves no setting behind to compare, so it closes on a report of its own:
// the beat carries how long ago the last check finished (`updateCheckAge`)
// and how it ended (`updateCheck`), see update_status.h.
//
// Until 2026-12-23 the line stopped there: nothing the customer can see was
// commandable, because those settings belong to the person who bought the
// clock. Ron moved that line for two settings, brightness and sell mode, after
// a clock reached a customer with sell mode still on and another sat at
// brightness 3 of 255 with nobody able to do anything about it from a distance.
// They are support levers for one clock at a time, issued by hand, and the
// device logs each one with the command id. Colour, language, dialect and night
// mode stay out, for the old reason.
//
// The portal offers set_brightness, set_auto_update and set_sell_mode only to
// a clock whose beat carries `sellMode` (heartbeat.cpp): that field is how it
// knows the firmware has them. The field and the three kinds ship together or
// not at all. check_update has the same arrangement with `updateCheck`.
//
// Design: lumetric/docs/clock-commands.md.

/**
 * Parse the heartbeat response body and apply any commands it carries.
 * Called from sendHeartbeat() on the success path, with the body that was
 * already read and discarded before.
 *
 * Silent about anything it does not like. The beat itself has already
 * succeeded by the time this runs, so a malformed or oversized body is not a
 * reason to report the heartbeat as failed.
 */
void deviceCommandsHandleResponse(const String& body);

/**
 * Drive anything a command left for later: the reboot and the update check.
 *
 * Belongs near the top of loop(), NOT in runtimeHandleOnlineServices(), which
 * returns early when Wi-Fi is down: a reboot that was accepted at 22:00 must
 * still happen at 04:00 if the network dropped in between. The update check
 * needs the network and waits for it here.
 *
 * @param nowMs current millis(), which doubles as the uptime guard
 */
void deviceCommandsTick(unsigned long nowMs);

#ifdef PIO_UNIT_TESTING
// Test seams. The two things this module does that a native build cannot are
// read the wall clock and restart the chip, so both are substituted rather
// than mocked out of existence: the scheduling decision is the part worth
// testing and it is made entirely from these two.
void deviceCommandsTestReset();
void deviceCommandsTestSetLocalTime(bool valid, int hour, int minute);
int deviceCommandsTestRestartCount();
bool deviceCommandsTestRebootArmed();
// The OTA channel is the third: display_settings.h is header-only and opens
// Preferences, so it cannot be reached from a native binary at all.
String deviceCommandsTestUpdateChannel();
// Brightness, automatic updates and sell mode live in the same two headers and
// are substituted the same way. The brightness stand-in keeps the real setter's
// clamp to the product cap, so a handler that passes a value through instead of
// refusing it is caught here.
int deviceCommandsTestBrightness();
void deviceCommandsTestSetBrightness(int level);
void deviceCommandsTestSetMaxBrightness(int cap);
bool deviceCommandsTestAutoUpdate();
void deviceCommandsTestSetAutoUpdate(bool on);
bool deviceCommandsTestSellMode();
void deviceCommandsTestSetSellMode(bool on);
// The update check is the last: it needs Wi-Fi and the OTA host. The stand-in
// counts the checks that were started and remembers which channel the clock
// was on when the last one ran, which is how the order within one beat is
// tested.
int deviceCommandsTestUpdateCheckCount();
bool deviceCommandsTestUpdateCheckPending();
String deviceCommandsTestUpdateCheckChannel();
void deviceCommandsTestSetUpdateCheckPossible(bool possible);
void deviceCommandsTestSetUpdateCheckSupported(bool supported);
#endif
