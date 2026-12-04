#include <gtest/gtest.h>

#include "../mocks/mock_arduino.h"
#include "../mocks/mock_preferences.h"

// The real language_settings on top of the real grid_layout with every variant
// enabled (see test_language for why that is the configuration to test). What
// this suite adds is the NVS half: what a clock does with the keys it finds at
// boot, in particular the ones bootstrap wrote in the factory.
#include "../../src/phrase_rules.cpp"
#include "../../src/phrase_rules_de.cpp"
#include "../../src/grid_variants/de_50x50_v1.cpp"
#include "../../src/grid_variants/de_80x40_v1.cpp"
#include "../../src/grid_variants/nl_105x105_logo_v1.cpp"
#include "../../src/grid_variants/nl_20x20_v1.cpp"
#include "../../src/grid_variants/nl_50x50_v3.cpp"
#include "../../src/grid_variants/nl_55x50_logo_v1.cpp"
#include "../../src/grid_variants/nl_v4.cpp"
#include "../../src/grid_layout.cpp"
#include "../../src/language_nvs.h"
#include "../../src/language_settings.cpp"
#include "../mocks/mock_log.cpp"

namespace {

class LanguageSettingsTest : public ::testing::Test {
protected:
    void SetUp() override {
        Preferences::reset();
        // A boot starts on the build default: the first registered variant.
        ASSERT_TRUE(setActiveGridVariant(GridVariant::NL_V4));
    }
    void TearDown() override {
        Preferences::reset();
        ASSERT_TRUE(setActiveGridVariant(GridVariant::NL_V4));
    }

    // Exactly what bootstrap_provision.cpp writes before it installs a product.
    static void writeAsBootstrap(const char* lang) {
        Preferences prefs;
        prefs.begin(LanguageNvs::NS_DISPLAY, false);
        prefs.putString(LanguageNvs::KEY_LANG, lang);
        prefs.putString(LanguageNvs::KEY_SOURCE, LanguageNvs::SRC_FACTORY);
        prefs.remove(LanguageNvs::KEY_DIALECT);
        prefs.end();
    }

    static std::string stored(const char* key) {
        Preferences prefs;
        prefs.begin(LanguageNvs::NS_DISPLAY, true);
        const String value = prefs.getString(key, "");
        prefs.end();
        return std::string(value.c_str());
    }
};

TEST_F(LanguageSettingsTest, NothingStoredRendersTheBuildDefaultUnconfirmed) {
    LanguageSettings::begin();

    EXPECT_STREQ("nl", LanguageSettings::activeLanguage());
    EXPECT_STREQ("default", LanguageSettings::sourceName());
    EXPECT_FALSE(LanguageSettings::isSetupComplete());
    EXPECT_FALSE(LanguageSettings::rebootRequired());
}

// The point of the factory step: a German plate tells the time in German on
// its very first boot, without anyone opening the dashboard.
TEST_F(LanguageSettingsTest, FactoryLanguageIsAppliedOnFirstBoot) {
    writeAsBootstrap("de");

    LanguageSettings::begin();

    EXPECT_STREQ("de", LanguageSettings::activeLanguage());
    EXPECT_EQ(LanguageSettings::Source::Factory, LanguageSettings::source());
    EXPECT_STREQ("factory", LanguageSettings::sourceName());
    EXPECT_TRUE(LanguageSettings::isSetupComplete());
    EXPECT_FALSE(LanguageSettings::rebootRequired());
    // No dialect is written in the factory: the plate's first one renders.
    EXPECT_STREQ("de-nord", LanguageSettings::activeDialect());
}

// A new chip: the field migration must leave the factory choice alone.
TEST_F(LanguageSettingsTest, FieldMigrationLeavesAFactoryChoiceAlone) {
    writeAsBootstrap("de");

    LanguageSettings::pinExistingDeviceIfNeeded();
    LanguageSettings::begin();

    EXPECT_STREQ("de", LanguageSettings::activeLanguage());
    EXPECT_STREQ("factory", LanguageSettings::sourceName());
}

// A chip re-provisioned through "Install bootstrap firmware" carries every
// sign of prior use. The plate just mounted still wins over the pin.
TEST_F(LanguageSettingsTest, FactoryChoiceWinsOnAReprovisionedChip) {
    {
        Preferences prefs;
        prefs.begin("wc_system", false);
        prefs.putBool("migrated_v2", true);
        prefs.end();
    }
    writeAsBootstrap("de");

    LanguageSettings::pinExistingDeviceIfNeeded();
    LanguageSettings::begin();

    EXPECT_STREQ("de", LanguageSettings::activeLanguage());
    EXPECT_STREQ("factory", LanguageSettings::sourceName());
}

TEST_F(LanguageSettingsTest, CustomerChoiceReplacesTheFactoryOne) {
    writeAsBootstrap("de");
    LanguageSettings::begin();

    ASSERT_TRUE(LanguageSettings::setLanguage("nl"));

    EXPECT_STREQ("user", LanguageSettings::sourceName());
    EXPECT_EQ("nl", stored(LanguageNvs::KEY_LANG));
    EXPECT_EQ("user", stored(LanguageNvs::KEY_SOURCE));
    EXPECT_TRUE(LanguageSettings::rebootRequired());
}

// Same rule as for a migrated clock: the source says who chose the language,
// and picking a dialect does not change that.
TEST_F(LanguageSettingsTest, ChoosingADialectKeepsTheFactorySource) {
    writeAsBootstrap("de");
    LanguageSettings::begin();

    ASSERT_TRUE(LanguageSettings::setDialect("de-sued"));

    EXPECT_STREQ("de-sued", LanguageSettings::activeDialect());
    EXPECT_EQ("de-sued", stored(LanguageNvs::KEY_DIALECT));
    EXPECT_EQ("factory", stored(LanguageNvs::KEY_SOURCE));
}

// Bootstrap offered a language this build does not carry (its table and the
// product drifted apart). The clock must still render something, and must not
// rewrite NVS: a later firmware may carry the plate after all.
TEST_F(LanguageSettingsTest, FactoryLanguageMissingFromTheBuildFallsBack) {
    writeAsBootstrap("fr");

    LanguageSettings::begin();

    EXPECT_STREQ("nl", LanguageSettings::activeLanguage());
    EXPECT_EQ("fr", stored(LanguageNvs::KEY_LANG));
    EXPECT_STREQ("factory", LanguageSettings::sourceName());
}

// What a product firmware older than the "factory" source does with a chip
// provisioned by a newer bootstrap: it does not know the word, reports
// "default", and applies the language all the same. Pinned here because that
// tolerance is what lets bootstrap ship before every product is rebuilt.
TEST_F(LanguageSettingsTest, AnUnknownSourceStillAppliesTheLanguage) {
    Preferences prefs;
    prefs.begin(LanguageNvs::NS_DISPLAY, false);
    prefs.putString(LanguageNvs::KEY_LANG, "de");
    prefs.putString(LanguageNvs::KEY_SOURCE, "something-newer");
    prefs.end();

    LanguageSettings::begin();

    EXPECT_STREQ("de", LanguageSettings::activeLanguage());
    EXPECT_STREQ("default", LanguageSettings::sourceName());
}

}  // namespace

int main(int argc, char **argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
