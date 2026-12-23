#include <gtest/gtest.h>

#include "../mocks/mock_arduino.h"
#include "../mocks/mock_preferences.h"

// The real display settings on top of the Preferences mock. No other suite
// reaches this header (device_commands goes around it on purpose), so this is
// where what a clock does at a start with the keys it finds in flash is checked.
#include "../../src/display_settings.h"
#include "../mocks/mock_log.cpp"

namespace {

const char* const NS = "wc_display";

// A start is a new DisplaySettings: the object begins from nothing, the flash
// (the static storage behind the mock) keeps what was written before.
class DisplaySettingsTest : public ::testing::Test {
protected:
    void SetUp() override { Preferences::reset(); }
    void TearDown() override { Preferences::reset(); }

    // What firmware up to 26.12.20 left behind when the box was ticked.
    static void storeSellModeAsOlderFirmware(bool on) {
        Preferences prefs;
        prefs.begin(NS, false);
        prefs.putBool("sell_on", on);
        prefs.end();
    }

    static bool isStored(const char* key) {
        Preferences prefs;
        prefs.begin(NS, true);
        const bool found = prefs.isKey(key);
        prefs.end();
        return found;
    }
};

TEST_F(DisplaySettingsTest, SellModeIsOffWhenNothingIsStored) {
    DisplaySettings settings;
    settings.begin();

    EXPECT_FALSE(settings.isSellMode());
}

// The case this exists for: a clock that was packed with sell mode still on
// showed 08:43 at the customer's, because the setting came back at every start.
TEST_F(DisplaySettingsTest, SellModeLeftOnByOlderFirmwareIsOffAfterAStart) {
    storeSellModeAsOlderFirmware(true);

    DisplaySettings settings;
    settings.begin();

    EXPECT_FALSE(settings.isSellMode());
    // Gone from flash as well: an older firmware installed later does read the
    // key, and must find nothing to switch on again.
    EXPECT_FALSE(isStored("sell_on"));
}

TEST_F(DisplaySettingsTest, SellModeStaysOnUntilTheNextStart) {
    DisplaySettings settings;
    settings.begin();

    settings.setSellMode(true);
    EXPECT_TRUE(settings.isSellMode());
    // Nothing to write for it, so it does not ask for a flush either.
    EXPECT_FALSE(settings.isDirty());
    settings.flush();
    EXPECT_TRUE(settings.isSellMode());

    DisplaySettings afterRestart;
    afterRestart.begin();
    EXPECT_FALSE(afterRestart.isSellMode());
}

// flush() writes every stored setting in one go, and runs before each restart
// and each update. Sell mode must not ride along when something else is saved.
TEST_F(DisplaySettingsTest, SellModeIsNotWrittenWhenOtherSettingsAreSaved) {
    DisplaySettings settings;
    settings.begin();

    settings.setSellMode(true);
    settings.setAutoUpdate(false);
    ASSERT_TRUE(settings.isDirty());
    settings.flush();

    EXPECT_TRUE(isStored("auto_upd"));
    EXPECT_FALSE(isStored("sell_on"));

    DisplaySettings afterRestart;
    afterRestart.begin();
    EXPECT_FALSE(afterRestart.isSellMode());
    EXPECT_FALSE(afterRestart.getAutoUpdate());
}

TEST_F(DisplaySettingsTest, SellModeCanBeSwitchedOffAgainWithoutAStart) {
    DisplaySettings settings;
    settings.begin();

    settings.setSellMode(true);
    settings.setSellMode(false);

    EXPECT_FALSE(settings.isSellMode());
}

// The other settings in the same namespace keep surviving a start.
TEST_F(DisplaySettingsTest, OtherSettingsStillSurviveAStart) {
    {
        DisplaySettings settings;
        settings.begin();
        settings.setHetIsDurationSec(120);
        settings.setAnimateWords(true);
        settings.setAutoUpdate(false);
        settings.setUpdateChannel("early");
        settings.flush();
    }

    DisplaySettings afterRestart;
    afterRestart.begin();

    EXPECT_EQ(120, afterRestart.getHetIsDurationSec());
    EXPECT_TRUE(afterRestart.getAnimateWords());
    EXPECT_FALSE(afterRestart.getAutoUpdate());
    EXPECT_STREQ("early", afterRestart.getUpdateChannel().c_str());
}

}  // namespace

int main(int argc, char **argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
