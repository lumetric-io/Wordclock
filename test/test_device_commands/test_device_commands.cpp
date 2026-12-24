#include <gtest/gtest.h>

#include "../mocks/mock_arduino.h"
#include "../mocks/mock_log.h"

// Deliberately not mocks/mock_log.cpp: its setLogLevel() is a no-op, and
// whether the threshold actually moved is the whole assertion for the
// set_log_level command. This stands in for the real one minus the NVS write.
LogLevel LOG_LEVEL = LOG_LEVEL_ERROR;
void log(String, int) {}
void logln(String, int) {}
void setLogLevel(LogLevel level) { LOG_LEVEL = level; }

// Same again for delete-on-boot. The real pair lives behind the non-test half
// of log.cpp because it touches Preferences; this is that pair minus the NVS
// write, so "did the flag actually move" stays a real question here.
bool LOG_DELETE_ON_BOOT = true;
void setLogDeleteOnBoot(bool enabled) { LOG_DELETE_ON_BOOT = enabled; }
bool getLogDeleteOnBoot() { return LOG_DELETE_ON_BOOT; }

// Retention, with the real setter's clamp deliberately reproduced. The handler
// is supposed to refuse an out-of-range value rather than let it be clamped, so
// a stub that stored 30 verbatim would let a broken handler pass: it is the
// clamp that makes "asked for 30, reports 10" possible, and that mismatch is
// exactly what would keep a command from ever closing.
uint32_t LOG_RETENTION_DAYS = 1;
void setLogRetentionDays(uint32_t days) {
    if (days < 1) days = 1;
    if (days > 10) days = 10;
    LOG_RETENTION_DAYS = days;
}
uint32_t getLogRetentionDays() { return LOG_RETENTION_DAYS; }

// The real command handler, compiled natively. Its two hardware dependencies
// (the wall clock and ESP.restart()) are substituted inside the .cpp under
// PIO_UNIT_TESTING, so what runs here is the same parsing and the same
// scheduling decision that runs on a clock.
#include "../../src/device_commands.cpp"

namespace {

class DeviceCommandsTest : public ::testing::Test {
protected:
    void SetUp() override {
        deviceCommandsTestReset();
        LOG_LEVEL = LOG_LEVEL_ERROR;
        LOG_DELETE_ON_BOOT = true;
        LOG_RETENTION_DAYS = 1;
    }
    void TearDown() override { deviceCommandsTestReset(); }

    // Past the 15 minute uptime guard.
    static const unsigned long UP = 20UL * 60UL * 1000UL;
};

// ---------------------------------------------------------------- envelope

TEST_F(DeviceCommandsTest, PlainOkBodyDoesNothing) {
    deviceCommandsHandleResponse("{\"ok\":true}");
    EXPECT_EQ(LOG_LEVEL, LOG_LEVEL_ERROR);
    EXPECT_FALSE(deviceCommandsTestRebootArmed());
}

TEST_F(DeviceCommandsTest, EmptyCommandsArrayDoesNothing) {
    deviceCommandsHandleResponse("{\"ok\":true,\"commands\":[]}");
    EXPECT_EQ(LOG_LEVEL, LOG_LEVEL_ERROR);
    EXPECT_FALSE(deviceCommandsTestRebootArmed());
}

// A malformed body must be survivable in silence: the beat that carried it has
// already been recorded server-side by the time this runs.
TEST_F(DeviceCommandsTest, MalformedBodyIsIgnored) {
    deviceCommandsHandleResponse("{\"ok\":true,\"commands\":[{\"kind\":");
    deviceCommandsHandleResponse("");
    deviceCommandsHandleResponse("not json at all");
    EXPECT_EQ(LOG_LEVEL, LOG_LEVEL_ERROR);
    EXPECT_FALSE(deviceCommandsTestRebootArmed());
}

// The 4 kB cap is a guard against the portal, not against reality. A body over
// it is refused whole rather than truncated.
TEST_F(DeviceCommandsTest, OversizedBodyIsRefused) {
    String body = "{\"ok\":true,\"commands\":[{\"id\":1,\"kind\":\"set_log_level\","
                  "\"args\":{\"level\":\"debug\"}}],\"pad\":\"";
    for (int i = 0; i < 4200; i++) body = body + "x";
    body = body + "\"}";

    deviceCommandsHandleResponse(body);
    EXPECT_EQ(LOG_LEVEL, LOG_LEVEL_ERROR);
}

// The whitelist is the blast radius: a kind this firmware does not implement
// does nothing at all, however well formed it is.
TEST_F(DeviceCommandsTest, UnknownKindIsIgnored) {
    deviceCommandsHandleResponse(
        "{\"commands\":[{\"id\":9,\"kind\":\"set_colour\",\"args\":{\"value\":255}}]}");
    EXPECT_EQ(LOG_LEVEL, LOG_LEVEL_ERROR);
    EXPECT_FALSE(deviceCommandsTestRebootArmed());
}

// Brightness and sell mode became commandable on 2026-12-23. Everything else
// the customer can see did not, and a well-formed command for it must stay a
// no-op however plausible the name.
TEST_F(DeviceCommandsTest, TheRestOfTheFaceIsStillNotCommandable) {
    const char* kinds[] = {"set_colour", "set_color", "set_language", "set_dialect",
                           "set_night_mode", "set_animation"};
    for (const char* kind : kinds) {
        String body = String("{\"commands\":[{\"id\":9,\"kind\":\"") + kind +
                      "\",\"args\":{\"level\":200,\"enabled\":true,\"value\":\"x\"}}]}";
        deviceCommandsHandleResponse(body);
        EXPECT_EQ(deviceCommandsTestBrightness(), 64) << kind;
        EXPECT_FALSE(deviceCommandsTestSellMode()) << kind;
        EXPECT_TRUE(deviceCommandsTestAutoUpdate()) << kind;
        EXPECT_EQ(LOG_LEVEL, LOG_LEVEL_ERROR) << kind;
    }
}

TEST_F(DeviceCommandsTest, AtMostTenCommandsAreApplied) {
    // Eleven commands, the eleventh of which would arm a reboot. The portal
    // hands over at most ten, so the eleventh must never be reached.
    deviceCommandsHandleResponse(
        "{\"commands\":["
        "{\"id\":1,\"kind\":\"nop_a\",\"args\":{}},"
        "{\"id\":2,\"kind\":\"nop_b\",\"args\":{}},"
        "{\"id\":3,\"kind\":\"nop_c\",\"args\":{}},"
        "{\"id\":4,\"kind\":\"nop_d\",\"args\":{}},"
        "{\"id\":5,\"kind\":\"nop_e\",\"args\":{}},"
        "{\"id\":6,\"kind\":\"nop_f\",\"args\":{}},"
        "{\"id\":7,\"kind\":\"nop_g\",\"args\":{}},"
        "{\"id\":8,\"kind\":\"nop_h\",\"args\":{}},"
        "{\"id\":9,\"kind\":\"nop_i\",\"args\":{}},"
        "{\"id\":10,\"kind\":\"nop_j\",\"args\":{}},"
        "{\"id\":11,\"kind\":\"reboot\",\"args\":{\"at\":\"now\"}}]}");
    EXPECT_FALSE(deviceCommandsTestRebootArmed());
}

// And the tenth is still reached: the cap is ten, not nine.
TEST_F(DeviceCommandsTest, TheTenthCommandIsStillApplied) {
    deviceCommandsHandleResponse(
        "{\"commands\":["
        "{\"id\":1,\"kind\":\"nop_a\",\"args\":{}},"
        "{\"id\":2,\"kind\":\"nop_b\",\"args\":{}},"
        "{\"id\":3,\"kind\":\"nop_c\",\"args\":{}},"
        "{\"id\":4,\"kind\":\"nop_d\",\"args\":{}},"
        "{\"id\":5,\"kind\":\"nop_e\",\"args\":{}},"
        "{\"id\":6,\"kind\":\"nop_f\",\"args\":{}},"
        "{\"id\":7,\"kind\":\"nop_g\",\"args\":{}},"
        "{\"id\":8,\"kind\":\"nop_h\",\"args\":{}},"
        "{\"id\":9,\"kind\":\"nop_i\",\"args\":{}},"
        "{\"id\":10,\"kind\":\"reboot\",\"args\":{\"at\":\"now\"}}]}");
    EXPECT_TRUE(deviceCommandsTestRebootArmed());
}

// The cap has to clear the whitelist, or a clock with one pending command of
// every kind would silently defer one of them to the next beat an hour later.
TEST_F(DeviceCommandsTest, OneOfEveryKindFitsInOneBeat) {
    deviceCommandsHandleResponse(
        "{\"commands\":["
        "{\"id\":1,\"kind\":\"set_log_level\",\"args\":{\"level\":\"debug\"}},"
        "{\"id\":2,\"kind\":\"set_log_delete_on_boot\",\"args\":{\"enabled\":false}},"
        "{\"id\":3,\"kind\":\"set_log_retention_days\",\"args\":{\"days\":7}},"
        "{\"id\":4,\"kind\":\"set_update_channel\",\"args\":{\"channel\":\"early\"}},"
        "{\"id\":5,\"kind\":\"reboot\",\"args\":{\"at\":\"04:00\"}},"
        "{\"id\":6,\"kind\":\"set_brightness\",\"args\":{\"level\":120}},"
        "{\"id\":7,\"kind\":\"set_auto_update\",\"args\":{\"enabled\":false}},"
        "{\"id\":8,\"kind\":\"set_sell_mode\",\"args\":{\"enabled\":true}},"
        "{\"id\":9,\"kind\":\"check_update\",\"args\":{}},"
        "{\"id\":10,\"kind\":\"noop\",\"args\":{}}]}");

    EXPECT_EQ(LOG_LEVEL, LOG_LEVEL_DEBUG);
    EXPECT_FALSE(getLogDeleteOnBoot());
    EXPECT_EQ(getLogRetentionDays(), 7u);
    EXPECT_EQ(deviceCommandsTestUpdateChannel(), String("early"));
    EXPECT_TRUE(deviceCommandsTestRebootArmed());
    EXPECT_EQ(deviceCommandsTestBrightness(), 120);
    EXPECT_FALSE(deviceCommandsTestAutoUpdate());
    EXPECT_TRUE(deviceCommandsTestSellMode());
    EXPECT_TRUE(deviceCommandsTestUpdateCheckPending());
}

// --------------------------------------------------------- set_log_level

TEST_F(DeviceCommandsTest, SetLogLevelApplies) {
    deviceCommandsHandleResponse(
        "{\"commands\":[{\"id\":41,\"kind\":\"set_log_level\","
        "\"args\":{\"level\":\"debug\"}}]}");
    EXPECT_EQ(LOG_LEVEL, LOG_LEVEL_DEBUG);
}

TEST_F(DeviceCommandsTest, EveryLevelNameIsUnderstood) {
    struct { const char* name; LogLevel expected; } cases[] = {
        {"debug", LOG_LEVEL_DEBUG},
        {"info",  LOG_LEVEL_INFO},
        {"warn",  LOG_LEVEL_WARN},
        {"error", LOG_LEVEL_ERROR},
    };
    for (const auto& c : cases) {
        LOG_LEVEL = LOG_LEVEL_INFO;
        String body = String("{\"commands\":[{\"id\":1,\"kind\":\"set_log_level\","
                             "\"args\":{\"level\":\"") + c.name + "\"}}]}";
        deviceCommandsHandleResponse(body);
        EXPECT_EQ(LOG_LEVEL, c.expected) << c.name;
    }
}

// The command is re-sent on every beat until the portal sees the new level on
// a later beat, so applying it repeatedly has to be indistinguishable from
// applying it once.
TEST_F(DeviceCommandsTest, SetLogLevelIsIdempotent) {
    const char* body = "{\"commands\":[{\"id\":41,\"kind\":\"set_log_level\","
                       "\"args\":{\"level\":\"warn\"}}]}";
    for (int i = 0; i < 20; i++) deviceCommandsHandleResponse(body);
    EXPECT_EQ(LOG_LEVEL, LOG_LEVEL_WARN);
}

TEST_F(DeviceCommandsTest, UnknownLevelLeavesTheThresholdAlone) {
    LOG_LEVEL = LOG_LEVEL_INFO;
    deviceCommandsHandleResponse(
        "{\"commands\":[{\"id\":1,\"kind\":\"set_log_level\","
        "\"args\":{\"level\":\"verbose\"}}]}");
    EXPECT_EQ(LOG_LEVEL, LOG_LEVEL_INFO);

    deviceCommandsHandleResponse(
        "{\"commands\":[{\"id\":2,\"kind\":\"set_log_level\",\"args\":{}}]}");
    EXPECT_EQ(LOG_LEVEL, LOG_LEVEL_INFO);
}

// -------------------------------------------- set_log_delete_on_boot

TEST_F(DeviceCommandsTest, SetLogDeleteOnBootTurnsItOff) {
    deviceCommandsHandleResponse(
        "{\"commands\":[{\"id\":51,\"kind\":\"set_log_delete_on_boot\","
        "\"args\":{\"enabled\":false}}]}");
    EXPECT_FALSE(getLogDeleteOnBoot());
}

// And back on again. The point of the command is that off is recoverable from
// a distance, so the on direction is not an afterthought.
TEST_F(DeviceCommandsTest, SetLogDeleteOnBootTurnsItBackOn) {
    LOG_DELETE_ON_BOOT = false;
    deviceCommandsHandleResponse(
        "{\"commands\":[{\"id\":52,\"kind\":\"set_log_delete_on_boot\","
        "\"args\":{\"enabled\":true}}]}");
    EXPECT_TRUE(getLogDeleteOnBoot());
}

TEST_F(DeviceCommandsTest, SetLogDeleteOnBootIsIdempotent) {
    const char* body = "{\"commands\":[{\"id\":51,\"kind\":\"set_log_delete_on_boot\","
                       "\"args\":{\"enabled\":false}}]}";
    for (int i = 0; i < 20; i++) deviceCommandsHandleResponse(body);
    EXPECT_FALSE(getLogDeleteOnBoot());
}

// A missing or non-boolean `enabled` must not be read as false. Guessing here
// would silently disable log rotation on a mini over a typo in the portal.
TEST_F(DeviceCommandsTest, SetLogDeleteOnBootNeedsARealBoolean) {
    const char* bad[] = {"{}",
                         "{\"enabled\":\"false\"}",
                         "{\"enabled\":0}",
                         "{\"enabled\":null}",
                         "{\"value\":false}"};
    for (const char* args : bad) {
        LOG_DELETE_ON_BOOT = true;
        String body = String("{\"commands\":[{\"id\":51,"
                             "\"kind\":\"set_log_delete_on_boot\",\"args\":")
                      + args + "}]}";
        deviceCommandsHandleResponse(body);
        EXPECT_TRUE(getLogDeleteOnBoot()) << args;
    }
}

// ------------------------------------------- set_log_retention_days

TEST_F(DeviceCommandsTest, SetLogRetentionDaysApplies) {
    deviceCommandsHandleResponse(
        "{\"commands\":[{\"id\":61,\"kind\":\"set_log_retention_days\","
        "\"args\":{\"days\":7}}]}");
    EXPECT_EQ(getLogRetentionDays(), 7u);
}

TEST_F(DeviceCommandsTest, EveryDayInRangeIsAccepted) {
    for (uint32_t d = 1; d <= 10; d++) {
        LOG_RETENTION_DAYS = 99;
        String body = String("{\"commands\":[{\"id\":61,"
                             "\"kind\":\"set_log_retention_days\",\"args\":{\"days\":")
                      + (int)d + "}}]}";
        deviceCommandsHandleResponse(body);
        EXPECT_EQ(getLogRetentionDays(), d) << d;
    }
}

TEST_F(DeviceCommandsTest, SetLogRetentionDaysIsIdempotent) {
    const char* body = "{\"commands\":[{\"id\":61,\"kind\":\"set_log_retention_days\","
                       "\"args\":{\"days\":5}}]}";
    for (int i = 0; i < 20; i++) deviceCommandsHandleResponse(body);
    EXPECT_EQ(getLogRetentionDays(), 5u);
}

// The one that would be easy to get wrong by being helpful. setLogRetentionDays()
// clamps to 1..10, so passing 30 straight through would store 10, the beat would
// report 10, the portal would keep looking for 30, and the command would be
// re-sent until it expired and then be reported stuck. Refusing leaves the
// device where it was, which is the state the portal can actually reason about.
TEST_F(DeviceCommandsTest, OutOfRangeRetentionIsRefusedNotClamped) {
    const char* bad[] = {"{\"days\":0}",
                         "{\"days\":-1}",
                         "{\"days\":11}",
                         "{\"days\":30}",
                         "{\"days\":\"7\"}",
                         "{\"days\":null}",
                         "{}",
                         "{\"value\":7}"};
    for (const char* args : bad) {
        LOG_RETENTION_DAYS = 3;
        String body = String("{\"commands\":[{\"id\":61,"
                             "\"kind\":\"set_log_retention_days\",\"args\":")
                      + args + "}]}";
        deviceCommandsHandleResponse(body);
        EXPECT_EQ(getLogRetentionDays(), 3u) << args;
    }
}

// ------------------------------------------------ set_update_channel

TEST_F(DeviceCommandsTest, SetUpdateChannelApplies) {
    deviceCommandsHandleResponse(
        "{\"commands\":[{\"id\":71,\"kind\":\"set_update_channel\","
        "\"args\":{\"channel\":\"early\"}}]}");
    EXPECT_EQ(deviceCommandsTestUpdateChannel(), String("early"));
}

TEST_F(DeviceCommandsTest, EveryChannelNameIsUnderstood) {
    const char* channels[] = {"stable", "early", "develop"};
    for (const char* c : channels) {
        String body = String("{\"commands\":[{\"id\":71,"
                             "\"kind\":\"set_update_channel\",\"args\":{\"channel\":\"")
                      + c + "\"}}]}";
        deviceCommandsHandleResponse(body);
        EXPECT_EQ(deviceCommandsTestUpdateChannel(), String(c)) << c;
    }
}

TEST_F(DeviceCommandsTest, SetUpdateChannelIsIdempotent) {
    const char* body = "{\"commands\":[{\"id\":71,\"kind\":\"set_update_channel\","
                       "\"args\":{\"channel\":\"develop\"}}]}";
    for (int i = 0; i < 20; i++) deviceCommandsHandleResponse(body);
    EXPECT_EQ(deviceCommandsTestUpdateChannel(), String("develop"));
}

// setUpdateChannel() falls back to "stable" on anything it does not recognise,
// so an unvalidated typo would move a clock to a channel nobody asked for and
// the command asking for it could never close. Refuse instead.
TEST_F(DeviceCommandsTest, UnknownChannelLeavesTheClockWhereItWas) {
    const char* bad[] = {"{\"channel\":\"beta\"}",
                         "{\"channel\":\"Stable\"}",
                         "{\"channel\":\"\"}",
                         "{\"channel\":null}",
                         "{}",
                         "{\"value\":\"early\"}"};
    for (const char* args : bad) {
        deviceCommandsTestReset();
        String body = String("{\"commands\":[{\"id\":71,"
                             "\"kind\":\"set_update_channel\",\"args\":")
                      + args + "}]}";
        deviceCommandsHandleResponse(body);
        EXPECT_EQ(deviceCommandsTestUpdateChannel(), String("stable")) << args;
    }
}

// ----------------------------------------------------------------- reboot

TEST_F(DeviceCommandsTest, ScheduledRebootFiresOnlyAtTheTargetMinute) {
    deviceCommandsHandleResponse(
        "{\"commands\":[{\"id\":7,\"kind\":\"reboot\",\"args\":{\"at\":\"04:00\"}}]}");
    ASSERT_TRUE(deviceCommandsTestRebootArmed());

    deviceCommandsTestSetLocalTime(true, 3, 59);
    deviceCommandsTick(UP);
    EXPECT_EQ(deviceCommandsTestRestartCount(), 0);

    deviceCommandsTestSetLocalTime(true, 4, 1);
    deviceCommandsTick(UP);
    EXPECT_EQ(deviceCommandsTestRestartCount(), 0);

    deviceCommandsTestSetLocalTime(true, 4, 0);
    deviceCommandsTick(UP);
    EXPECT_EQ(deviceCommandsTestRestartCount(), 1);
    EXPECT_FALSE(deviceCommandsTestRebootArmed());
}

// Eighteen beats between issuing and 04:00 each re-arm the same target. That
// must stay one reboot, not eighteen.
TEST_F(DeviceCommandsTest, ReArmingTheSameTargetStillFiresOnce) {
    const char* body = "{\"commands\":[{\"id\":7,\"kind\":\"reboot\","
                       "\"args\":{\"at\":\"04:00\"}}]}";
    deviceCommandsTestSetLocalTime(true, 22, 30);
    for (int i = 0; i < 18; i++) {
        deviceCommandsHandleResponse(body);
        deviceCommandsTick(UP);
    }
    EXPECT_EQ(deviceCommandsTestRestartCount(), 0);

    deviceCommandsTestSetLocalTime(true, 4, 0);
    deviceCommandsTick(UP);
    deviceCommandsTick(UP);
    EXPECT_EQ(deviceCommandsTestRestartCount(), 1);
}

TEST_F(DeviceCommandsTest, RebootNowFiresOnTheNextTick) {
    deviceCommandsHandleResponse(
        "{\"commands\":[{\"id\":8,\"kind\":\"reboot\",\"args\":{\"at\":\"now\"}}]}");
    deviceCommandsTick(UP);
    EXPECT_EQ(deviceCommandsTestRestartCount(), 1);
}

// Missing args at all is "now": the portal defaults it, and so does this.
TEST_F(DeviceCommandsTest, RebootWithoutArgsMeansNow) {
    deviceCommandsHandleResponse("{\"commands\":[{\"id\":8,\"kind\":\"reboot\"}]}");
    deviceCommandsTick(UP);
    EXPECT_EQ(deviceCommandsTestRestartCount(), 1);
}

// A clock whose RTC is stuck at the target time would otherwise reboot on
// every boot forever. Fifteen minutes of uptime is the price of one reboot.
TEST_F(DeviceCommandsTest, RebootWaitsForFifteenMinutesOfUptime) {
    deviceCommandsHandleResponse(
        "{\"commands\":[{\"id\":8,\"kind\":\"reboot\",\"args\":{\"at\":\"now\"}}]}");

    deviceCommandsTick(0);
    deviceCommandsTick(14UL * 60UL * 1000UL);
    EXPECT_EQ(deviceCommandsTestRestartCount(), 0);

    deviceCommandsTick(15UL * 60UL * 1000UL);
    EXPECT_EQ(deviceCommandsTestRestartCount(), 1);
}

TEST_F(DeviceCommandsTest, UnsyncedClockNeverRebootsOnSchedule) {
    deviceCommandsHandleResponse(
        "{\"commands\":[{\"id\":7,\"kind\":\"reboot\",\"args\":{\"at\":\"04:00\"}}]}");
    deviceCommandsTestSetLocalTime(false, 4, 0);
    for (int i = 0; i < 100; i++) deviceCommandsTick(UP);
    EXPECT_EQ(deviceCommandsTestRestartCount(), 0);
    EXPECT_TRUE(deviceCommandsTestRebootArmed());
}

TEST_F(DeviceCommandsTest, UnusableTimeArmsNothing) {
    const char* bad[] = {"4:00", "04-00", "24:00", "04:60", "0a:00", "", "04:0"};
    for (const char* at : bad) {
        String body = String("{\"commands\":[{\"id\":7,\"kind\":\"reboot\","
                             "\"args\":{\"at\":\"") + at + "\"}}]}";
        deviceCommandsHandleResponse(body);
        EXPECT_FALSE(deviceCommandsTestRebootArmed()) << at;
    }

    deviceCommandsTestSetLocalTime(true, 4, 0);
    deviceCommandsTick(UP);
    EXPECT_EQ(deviceCommandsTestRestartCount(), 0);
}

TEST_F(DeviceCommandsTest, MidnightAndEndOfDayAreValidTargets) {
    deviceCommandsHandleResponse(
        "{\"commands\":[{\"id\":7,\"kind\":\"reboot\",\"args\":{\"at\":\"00:00\"}}]}");
    deviceCommandsTestSetLocalTime(true, 0, 0);
    deviceCommandsTick(UP);
    EXPECT_EQ(deviceCommandsTestRestartCount(), 1);

    deviceCommandsTestReset();
    deviceCommandsHandleResponse(
        "{\"commands\":[{\"id\":7,\"kind\":\"reboot\",\"args\":{\"at\":\"23:59\"}}]}");
    deviceCommandsTestSetLocalTime(true, 23, 59);
    deviceCommandsTick(UP);
    EXPECT_EQ(deviceCommandsTestRestartCount(), 1);
}

// A later command of the same kind replaces the earlier one server-side (the
// partial unique index), so the device must follow the newest target it was
// handed rather than keeping the first.
TEST_F(DeviceCommandsTest, ANewTargetReplacesTheOldOne) {
    deviceCommandsHandleResponse(
        "{\"commands\":[{\"id\":7,\"kind\":\"reboot\",\"args\":{\"at\":\"04:00\"}}]}");
    deviceCommandsHandleResponse(
        "{\"commands\":[{\"id\":8,\"kind\":\"reboot\",\"args\":{\"at\":\"05:30\"}}]}");

    deviceCommandsTestSetLocalTime(true, 4, 0);
    deviceCommandsTick(UP);
    EXPECT_EQ(deviceCommandsTestRestartCount(), 0);

    deviceCommandsTestSetLocalTime(true, 5, 30);
    deviceCommandsTick(UP);
    EXPECT_EQ(deviceCommandsTestRestartCount(), 1);
}

// --------------------------------------------------------------- together

TEST_F(DeviceCommandsTest, BothKindsInOneResponse) {
    deviceCommandsHandleResponse(
        "{\"ok\":true,\"commands\":["
        "{\"id\":41,\"kind\":\"set_log_level\",\"args\":{\"level\":\"error\"}},"
        "{\"id\":42,\"kind\":\"reboot\",\"args\":{\"at\":\"04:00\"}}]}");

    EXPECT_EQ(LOG_LEVEL, LOG_LEVEL_ERROR);
    EXPECT_TRUE(deviceCommandsTestRebootArmed());

    deviceCommandsTestSetLocalTime(true, 4, 0);
    deviceCommandsTick(UP);
    EXPECT_EQ(deviceCommandsTestRestartCount(), 1);
}

// The whole reason those three kinds exist together: turn the clock up to debug,
// stop it eating its own logs, restart it, and read what the boot did. Applied
// in array order within one beat, so the logs are already spared before the
// reboot is even armed, let alone fired.
TEST_F(DeviceCommandsTest, DiagnoseABootProblemInOneBeat) {
    deviceCommandsHandleResponse(
        "{\"ok\":true,\"commands\":["
        "{\"id\":41,\"kind\":\"set_log_level\",\"args\":{\"level\":\"debug\"}},"
        "{\"id\":51,\"kind\":\"set_log_delete_on_boot\",\"args\":{\"enabled\":false}},"
        "{\"id\":42,\"kind\":\"reboot\",\"args\":{\"at\":\"now\"}}]}");

    EXPECT_EQ(LOG_LEVEL, LOG_LEVEL_DEBUG);
    EXPECT_FALSE(getLogDeleteOnBoot());

    deviceCommandsTick(UP);
    EXPECT_EQ(deviceCommandsTestRestartCount(), 1);
}

// ---------------------------------------------------- set_brightness

TEST_F(DeviceCommandsTest, SetBrightnessApplies) {
    deviceCommandsHandleResponse(
        "{\"commands\":[{\"id\":81,\"kind\":\"set_brightness\","
        "\"args\":{\"level\":150}}]}");
    EXPECT_EQ(deviceCommandsTestBrightness(), 150);
}

// The case this kind was added for: a clock left at 3 of 255, so dark that it
// looks broken, raised again from a distance.
TEST_F(DeviceCommandsTest, SetBrightnessRaisesAClockThatWasLeftNearlyDark) {
    deviceCommandsTestSetBrightness(3);
    deviceCommandsHandleResponse(
        "{\"commands\":[{\"id\":82,\"kind\":\"set_brightness\","
        "\"args\":{\"level\":96}}]}");
    EXPECT_EQ(deviceCommandsTestBrightness(), 96);
}

TEST_F(DeviceCommandsTest, EveryLevelInRangeIsAccepted) {
    const int levels[] = {0, 1, 3, 64, 127, 128, 254, 255};
    for (int level : levels) {
        deviceCommandsTestSetBrightness(77);
        String body = String("{\"commands\":[{\"id\":81,"
                             "\"kind\":\"set_brightness\",\"args\":{\"level\":")
                      + level + "}}]}";
        deviceCommandsHandleResponse(body);
        EXPECT_EQ(deviceCommandsTestBrightness(), level) << level;
    }
}

TEST_F(DeviceCommandsTest, SetBrightnessIsIdempotent) {
    const char* body = "{\"commands\":[{\"id\":81,\"kind\":\"set_brightness\","
                       "\"args\":{\"level\":200}}]}";
    for (int i = 0; i < 20; i++) deviceCommandsHandleResponse(body);
    EXPECT_EQ(deviceCommandsTestBrightness(), 200);
}

// Refused, not clamped and not guessed. A level the clock cannot show exactly
// would never be reported back, so the command asking for it could never close.
TEST_F(DeviceCommandsTest, UnusableBrightnessIsRefused) {
    const char* bad[] = {"{\"level\":-1}",
                         "{\"level\":256}",
                         "{\"level\":1000}",
                         "{\"level\":64.5}",
                         "{\"level\":\"64\"}",
                         "{\"level\":true}",
                         "{\"level\":null}",
                         "{}",
                         "{\"value\":64}",
                         "{\"brightness\":64}"};
    for (const char* args : bad) {
        deviceCommandsTestSetBrightness(40);
        String body = String("{\"commands\":[{\"id\":81,"
                             "\"kind\":\"set_brightness\",\"args\":")
                      + args + "}]}";
        deviceCommandsHandleResponse(body);
        EXPECT_EQ(deviceCommandsTestBrightness(), 40) << args;
    }
}

// A product may cap its brightness below 255 (MAX_BRIGHTNESS). The setter
// clamps to that cap, which is exactly what must not happen here: asked for
// 255, reporting 180, the command would wait for a value that never comes.
TEST_F(DeviceCommandsTest, BrightnessAboveTheProductCapIsRefusedNotClamped) {
    deviceCommandsTestSetMaxBrightness(180);
    deviceCommandsTestSetBrightness(40);

    deviceCommandsHandleResponse(
        "{\"commands\":[{\"id\":81,\"kind\":\"set_brightness\","
        "\"args\":{\"level\":255}}]}");
    EXPECT_EQ(deviceCommandsTestBrightness(), 40);

    deviceCommandsHandleResponse(
        "{\"commands\":[{\"id\":81,\"kind\":\"set_brightness\","
        "\"args\":{\"level\":181}}]}");
    EXPECT_EQ(deviceCommandsTestBrightness(), 40);

    deviceCommandsHandleResponse(
        "{\"commands\":[{\"id\":81,\"kind\":\"set_brightness\","
        "\"args\":{\"level\":180}}]}");
    EXPECT_EQ(deviceCommandsTestBrightness(), 180);
}

// --------------------------------------------------- set_auto_update

TEST_F(DeviceCommandsTest, SetAutoUpdateTurnsItOff) {
    deviceCommandsHandleResponse(
        "{\"commands\":[{\"id\":91,\"kind\":\"set_auto_update\","
        "\"args\":{\"enabled\":false}}]}");
    EXPECT_FALSE(deviceCommandsTestAutoUpdate());
}

// The direction the kind exists for: a unit that came back from the develop
// channel with automatic updates switched off for good.
TEST_F(DeviceCommandsTest, SetAutoUpdateTurnsItBackOn) {
    deviceCommandsTestSetAutoUpdate(false);
    deviceCommandsHandleResponse(
        "{\"commands\":[{\"id\":92,\"kind\":\"set_auto_update\","
        "\"args\":{\"enabled\":true}}]}");
    EXPECT_TRUE(deviceCommandsTestAutoUpdate());
}

TEST_F(DeviceCommandsTest, SetAutoUpdateIsIdempotent) {
    const char* body = "{\"commands\":[{\"id\":91,\"kind\":\"set_auto_update\","
                       "\"args\":{\"enabled\":false}}]}";
    for (int i = 0; i < 20; i++) deviceCommandsHandleResponse(body);
    EXPECT_FALSE(deviceCommandsTestAutoUpdate());
}

TEST_F(DeviceCommandsTest, SetAutoUpdateNeedsARealBoolean) {
    const char* bad[] = {"{}",
                         "{\"enabled\":\"false\"}",
                         "{\"enabled\":0}",
                         "{\"enabled\":null}",
                         "{\"value\":false}"};
    for (const char* args : bad) {
        deviceCommandsTestSetAutoUpdate(true);
        String body = String("{\"commands\":[{\"id\":91,"
                             "\"kind\":\"set_auto_update\",\"args\":")
                      + args + "}]}";
        deviceCommandsHandleResponse(body);
        EXPECT_TRUE(deviceCommandsTestAutoUpdate()) << args;
    }
}

// The develop channel forces automatic updates off at every start and the
// update check ignores the setting there. Switching it on would report "on"
// until the next restart and mean nothing, so it is refused; off is fine.
TEST_F(DeviceCommandsTest, SetAutoUpdateOnIsRefusedOnTheDevelopChannel) {
    deviceCommandsHandleResponse(
        "{\"commands\":[{\"id\":71,\"kind\":\"set_update_channel\","
        "\"args\":{\"channel\":\"develop\"}}]}");
    deviceCommandsTestSetAutoUpdate(false);

    deviceCommandsHandleResponse(
        "{\"commands\":[{\"id\":92,\"kind\":\"set_auto_update\","
        "\"args\":{\"enabled\":true}}]}");
    EXPECT_FALSE(deviceCommandsTestAutoUpdate());

    deviceCommandsTestSetAutoUpdate(true);
    deviceCommandsHandleResponse(
        "{\"commands\":[{\"id\":93,\"kind\":\"set_auto_update\","
        "\"args\":{\"enabled\":false}}]}");
    EXPECT_FALSE(deviceCommandsTestAutoUpdate());
}

// Back to stable and on again in one beat: the channel command comes first in
// the array, so by the time set_auto_update is read the unit has left develop.
TEST_F(DeviceCommandsTest, LeaveDevelopAndSwitchUpdatesBackOnInOneBeat) {
    deviceCommandsHandleResponse(
        "{\"commands\":[{\"id\":71,\"kind\":\"set_update_channel\","
        "\"args\":{\"channel\":\"develop\"}}]}");
    deviceCommandsTestSetAutoUpdate(false);

    deviceCommandsHandleResponse(
        "{\"commands\":["
        "{\"id\":72,\"kind\":\"set_update_channel\",\"args\":{\"channel\":\"stable\"}},"
        "{\"id\":92,\"kind\":\"set_auto_update\",\"args\":{\"enabled\":true}}]}");
    EXPECT_EQ(deviceCommandsTestUpdateChannel(), String("stable"));
    EXPECT_TRUE(deviceCommandsTestAutoUpdate());
}

// ----------------------------------------------------- set_sell_mode

// The case this kind was added for: a clock shipped with the showroom time
// still on, switched off without anybody having to touch it.
TEST_F(DeviceCommandsTest, SetSellModeTurnsItOff) {
    deviceCommandsTestSetSellMode(true);
    deviceCommandsHandleResponse(
        "{\"commands\":[{\"id\":95,\"kind\":\"set_sell_mode\","
        "\"args\":{\"enabled\":false}}]}");
    EXPECT_FALSE(deviceCommandsTestSellMode());
}

TEST_F(DeviceCommandsTest, SetSellModeTurnsItOn) {
    deviceCommandsHandleResponse(
        "{\"commands\":[{\"id\":96,\"kind\":\"set_sell_mode\","
        "\"args\":{\"enabled\":true}}]}");
    EXPECT_TRUE(deviceCommandsTestSellMode());
}

TEST_F(DeviceCommandsTest, SetSellModeIsIdempotent) {
    const char* body = "{\"commands\":[{\"id\":96,\"kind\":\"set_sell_mode\","
                       "\"args\":{\"enabled\":true}}]}";
    for (int i = 0; i < 20; i++) deviceCommandsHandleResponse(body);
    EXPECT_TRUE(deviceCommandsTestSellMode());
}

// A typo must not put a customer's clock on 08:43, nor take a showroom clock
// off it.
TEST_F(DeviceCommandsTest, SetSellModeNeedsARealBoolean) {
    const char* bad[] = {"{}",
                         "{\"enabled\":\"true\"}",
                         "{\"enabled\":1}",
                         "{\"enabled\":null}",
                         "{\"value\":true}",
                         "{\"state\":\"on\"}"};
    for (bool start : {false, true}) {
        for (const char* args : bad) {
            deviceCommandsTestSetSellMode(start);
            String body = String("{\"commands\":[{\"id\":96,"
                                 "\"kind\":\"set_sell_mode\",\"args\":")
                          + args + "}]}";
            deviceCommandsHandleResponse(body);
            EXPECT_EQ(deviceCommandsTestSellMode(), start) << args;
        }
    }
}

// The three new kinds leave everything the first five touch alone.
TEST_F(DeviceCommandsTest, OwnerSettingCommandsLeaveTheDiagnosticStateAlone) {
    deviceCommandsHandleResponse(
        "{\"commands\":["
        "{\"id\":81,\"kind\":\"set_brightness\",\"args\":{\"level\":10}},"
        "{\"id\":91,\"kind\":\"set_auto_update\",\"args\":{\"enabled\":false}},"
        "{\"id\":96,\"kind\":\"set_sell_mode\",\"args\":{\"enabled\":true}}]}");

    EXPECT_EQ(LOG_LEVEL, LOG_LEVEL_ERROR);
    EXPECT_TRUE(getLogDeleteOnBoot());
    EXPECT_EQ(getLogRetentionDays(), 1u);
    EXPECT_EQ(deviceCommandsTestUpdateChannel(), String("stable"));
    EXPECT_FALSE(deviceCommandsTestRebootArmed());
    deviceCommandsTick(UP);
    EXPECT_EQ(deviceCommandsTestRestartCount(), 0);
}

// ----------------------------------------------------------- check_update

// Handed over, and run on the next pass of loop(), not inside the heartbeat.
TEST_F(DeviceCommandsTest, CheckUpdateRunsOnTheNextTick) {
    deviceCommandsHandleResponse(
        "{\"commands\":[{\"id\":101,\"kind\":\"check_update\",\"args\":{}}]}");
    EXPECT_EQ(deviceCommandsTestUpdateCheckCount(), 0);
    EXPECT_TRUE(deviceCommandsTestUpdateCheckPending());

    deviceCommandsTick(UP);
    EXPECT_EQ(deviceCommandsTestUpdateCheckCount(), 1);
    EXPECT_FALSE(deviceCommandsTestUpdateCheckPending());

    // And once: the ticks after it find nothing to do.
    for (int i = 1; i < 100; i++) deviceCommandsTick(UP + i);
    EXPECT_EQ(deviceCommandsTestUpdateCheckCount(), 1);
}

// Unlike the reboot there is no uptime guard: a clock that has just started
// may check at once. The loop such a guard would break is broken by the
// portal, which closes the command on the restart.
TEST_F(DeviceCommandsTest, CheckUpdateDoesNotWaitForUptime) {
    deviceCommandsHandleResponse(
        "{\"commands\":[{\"id\":102,\"kind\":\"check_update\",\"args\":{}}]}");
    deviceCommandsTick(40UL * 1000UL);
    EXPECT_EQ(deviceCommandsTestUpdateCheckCount(), 1);
}

// There is nothing to choose, so whatever comes as args is ignored, and a
// command without args at all is the same command.
TEST_F(DeviceCommandsTest, CheckUpdateTakesNoArguments) {
    deviceCommandsHandleResponse(
        "{\"commands\":[{\"id\":103,\"kind\":\"check_update\"}]}");
    deviceCommandsTick(UP);
    EXPECT_EQ(deviceCommandsTestUpdateCheckCount(), 1);

    deviceCommandsHandleResponse(
        "{\"commands\":[{\"id\":104,\"kind\":\"check_update\","
        "\"args\":{\"channel\":\"develop\",\"force\":true}}]}");
    deviceCommandsTick(UP);
    EXPECT_EQ(deviceCommandsTestUpdateCheckCount(), 2);
    EXPECT_EQ(deviceCommandsTestUpdateChannel(), String("stable"));
}

// The idempotence rule. The same command handed over again, before its check
// could run or after it has, is one check.
TEST_F(DeviceCommandsTest, TheSameCheckUpdateHandedOverAgainIsOneCheck) {
    const char* body =
        "{\"commands\":[{\"id\":105,\"kind\":\"check_update\",\"args\":{}}]}";

    deviceCommandsHandleResponse(body);
    deviceCommandsHandleResponse(body);
    deviceCommandsHandleResponse(body);
    deviceCommandsTick(UP);
    EXPECT_EQ(deviceCommandsTestUpdateCheckCount(), 1);

    for (int beat = 0; beat < 20; beat++) {
        deviceCommandsHandleResponse(body);
        deviceCommandsTick(UP + beat);
    }
    EXPECT_EQ(deviceCommandsTestUpdateCheckCount(), 1);
    EXPECT_FALSE(deviceCommandsTestUpdateCheckPending());
}

// A new command is a new check: the operator asked again.
TEST_F(DeviceCommandsTest, ANewCheckUpdateCommandChecksAgain) {
    deviceCommandsHandleResponse(
        "{\"commands\":[{\"id\":106,\"kind\":\"check_update\",\"args\":{}}]}");
    deviceCommandsTick(UP);
    deviceCommandsHandleResponse(
        "{\"commands\":[{\"id\":107,\"kind\":\"check_update\",\"args\":{}}]}");
    deviceCommandsTick(UP + 1);
    EXPECT_EQ(deviceCommandsTestUpdateCheckCount(), 2);
}

// Two commands before the check could run are still one check: the second
// superseded the first on the portal and one look at the channel serves both.
TEST_F(DeviceCommandsTest, TwoCheckUpdatesBeforeTheCheckRanAreOneCheck) {
    deviceCommandsTestSetUpdateCheckPossible(false);
    deviceCommandsHandleResponse(
        "{\"commands\":[{\"id\":108,\"kind\":\"check_update\",\"args\":{}}]}");
    deviceCommandsTick(UP);
    deviceCommandsHandleResponse(
        "{\"commands\":[{\"id\":109,\"kind\":\"check_update\",\"args\":{}}]}");
    deviceCommandsTick(UP + 1);
    EXPECT_EQ(deviceCommandsTestUpdateCheckCount(), 0);

    deviceCommandsTestSetUpdateCheckPossible(true);
    deviceCommandsTick(UP + 2);
    deviceCommandsTick(UP + 3);
    EXPECT_EQ(deviceCommandsTestUpdateCheckCount(), 1);
}

// An id of 0 is what a command without an id parses to. It is still a command,
// and it is still only one check however often it is handed over.
TEST_F(DeviceCommandsTest, CheckUpdateWithoutAnIdStillRunsOnce) {
    const char* body = "{\"commands\":[{\"kind\":\"check_update\"}]}";
    deviceCommandsHandleResponse(body);
    deviceCommandsTick(UP);
    deviceCommandsHandleResponse(body);
    deviceCommandsTick(UP + 1);
    EXPECT_EQ(deviceCommandsTestUpdateCheckCount(), 1);
}

// No network, or another check already under way: the request waits in
// deviceCommandsTick() and runs once when it can.
TEST_F(DeviceCommandsTest, CheckUpdateWaitsUntilACheckCanRun) {
    deviceCommandsTestSetUpdateCheckPossible(false);
    deviceCommandsHandleResponse(
        "{\"commands\":[{\"id\":110,\"kind\":\"check_update\",\"args\":{}}]}");
    for (int i = 0; i < 500; i++) deviceCommandsTick(UP + i);
    EXPECT_EQ(deviceCommandsTestUpdateCheckCount(), 0);
    EXPECT_TRUE(deviceCommandsTestUpdateCheckPending());

    deviceCommandsTestSetUpdateCheckPossible(true);
    for (int i = 500; i < 1000; i++) deviceCommandsTick(UP + i);
    EXPECT_EQ(deviceCommandsTestUpdateCheckCount(), 1);
    EXPECT_FALSE(deviceCommandsTestUpdateCheckPending());
}

// A build whose check cannot report how it ended must not accept the command:
// it could never close. Nothing is left pending either.
TEST_F(DeviceCommandsTest, CheckUpdateIsRefusedWhereTheCheckCannotReport) {
    deviceCommandsTestSetUpdateCheckSupported(false);
    deviceCommandsHandleResponse(
        "{\"commands\":[{\"id\":111,\"kind\":\"check_update\",\"args\":{}}]}");
    EXPECT_FALSE(deviceCommandsTestUpdateCheckPending());
    deviceCommandsTick(UP);
    EXPECT_EQ(deviceCommandsTestUpdateCheckCount(), 0);
}

// The pair this kind exists for: move a clock to early and have it look at
// once, in one beat. The check has to see the new channel, in whichever order
// the two commands sit in the response.
TEST_F(DeviceCommandsTest, MoveToEarlyAndCheckInOneBeat) {
    deviceCommandsHandleResponse(
        "{\"commands\":["
        "{\"id\":112,\"kind\":\"set_update_channel\",\"args\":{\"channel\":\"early\"}},"
        "{\"id\":113,\"kind\":\"check_update\",\"args\":{}}]}");
    deviceCommandsTick(UP);
    EXPECT_EQ(deviceCommandsTestUpdateCheckCount(), 1);
    EXPECT_EQ(deviceCommandsTestUpdateCheckChannel(), String("early"));
}

TEST_F(DeviceCommandsTest, CheckFirstAndMoveToEarlyStillChecksEarly) {
    deviceCommandsHandleResponse(
        "{\"commands\":["
        "{\"id\":114,\"kind\":\"check_update\",\"args\":{}},"
        "{\"id\":115,\"kind\":\"set_update_channel\",\"args\":{\"channel\":\"early\"}}]}");
    deviceCommandsTick(UP);
    EXPECT_EQ(deviceCommandsTestUpdateCheckCount(), 1);
    EXPECT_EQ(deviceCommandsTestUpdateCheckChannel(), String("early"));
}

// With a reboot due on the same pass the check goes first: had the reboot gone
// first, the check would have been lost with the RAM it waited in.
TEST_F(DeviceCommandsTest, CheckUpdateRunsBeforeARebootDueOnTheSamePass) {
    deviceCommandsHandleResponse(
        "{\"commands\":["
        "{\"id\":116,\"kind\":\"reboot\",\"args\":{\"at\":\"now\"}},"
        "{\"id\":117,\"kind\":\"check_update\",\"args\":{}}]}");
    deviceCommandsTick(UP);
    EXPECT_EQ(deviceCommandsTestUpdateCheckCount(), 1);
    EXPECT_EQ(deviceCommandsTestRestartCount(), 1);
}

// It changes no setting: an update check is not a way to move a channel, the
// brightness or anything else.
TEST_F(DeviceCommandsTest, CheckUpdateLeavesEverySettingAlone) {
    deviceCommandsHandleResponse(
        "{\"commands\":[{\"id\":118,\"kind\":\"check_update\",\"args\":{}}]}");
    deviceCommandsTick(UP);

    EXPECT_EQ(LOG_LEVEL, LOG_LEVEL_ERROR);
    EXPECT_TRUE(getLogDeleteOnBoot());
    EXPECT_EQ(getLogRetentionDays(), 1u);
    EXPECT_EQ(deviceCommandsTestUpdateChannel(), String("stable"));
    EXPECT_EQ(deviceCommandsTestBrightness(), 64);
    EXPECT_TRUE(deviceCommandsTestAutoUpdate());
    EXPECT_FALSE(deviceCommandsTestSellMode());
    EXPECT_FALSE(deviceCommandsTestRebootArmed());
    EXPECT_EQ(deviceCommandsTestRestartCount(), 0);
}

// It runs with automatic updates off, as the button in the web UI does. On the
// develop channel they are never on, and that is where it is wanted most.
TEST_F(DeviceCommandsTest, CheckUpdateRunsWithAutomaticUpdatesOff) {
    deviceCommandsTestSetAutoUpdate(false);
    deviceCommandsHandleResponse(
        "{\"commands\":["
        "{\"id\":119,\"kind\":\"set_update_channel\",\"args\":{\"channel\":\"develop\"}},"
        "{\"id\":120,\"kind\":\"check_update\",\"args\":{}}]}");
    deviceCommandsTick(UP);
    EXPECT_EQ(deviceCommandsTestUpdateCheckCount(), 1);
    EXPECT_EQ(deviceCommandsTestUpdateCheckChannel(), String("develop"));
    EXPECT_FALSE(deviceCommandsTestAutoUpdate());
}

// Nothing armed is the state on the overwhelming majority of ticks, and it has
// to cost nothing and do nothing.
TEST_F(DeviceCommandsTest, TickWithoutACommandIsInert) {
    deviceCommandsTestSetLocalTime(true, 4, 0);
    for (int i = 0; i < 1000; i++) deviceCommandsTick(UP + i);
    EXPECT_EQ(deviceCommandsTestRestartCount(), 0);
    EXPECT_EQ(deviceCommandsTestUpdateCheckCount(), 0);
}

}  // namespace

int main(int argc, char **argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
