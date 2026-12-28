#include <gtest/gtest.h>

#include <algorithm>
#include <set>
#include <string>
#include <vector>

// Include mocks before production code
#include "../mocks/mock_arduino.h"
#include "../mocks/mock_grid_layout.h"
#include "../mocks/mock_time.h"

#include "../../src/log.cpp"
#include "../../src/time_mapper.cpp"

// The German variant under test. Its rule tables come along with it.
#include "../../src/phrase_rules_de.cpp"
#include "../../src/grid_variants/de_50x50_v1.cpp"
#include "../../src/grid_variants/de_80x40_v1.cpp"

// Runs the phrase engine against the German plate instead of the Dutch test
// grid. Both grids are swapped in wholesale, exactly as grid_layout does at
// boot, so this exercises the production tables and the production word list.
class GermanPhraseTest : public ::testing::Test {
protected:
    void SetUp() override {
        ACTIVE_WORDS = WORDS_DE_50x50_V1;
        ACTIVE_WORD_COUNT = WORDS_DE_50x50_V1_COUNT;
        EXTRA_MINUTE_LEDS = EXTRA_MINUTES_DE_50x50_V1;
        EXTRA_MINUTE_LED_COUNT = EXTRA_MINUTES_DE_50x50_V1_COUNT;
        ACTIVE_PHRASE_RULES = &DE_RULES_STANDARD;
    }

    void TearDown() override {
        ACTIVE_WORDS = WORDS_TEST;
        ACTIVE_WORD_COUNT = WORDS_TEST_COUNT;
        EXTRA_MINUTE_LEDS = EXTRA_MINUTES_TEST;
        EXTRA_MINUTE_LED_COUNT = EXTRA_MINUTES_TEST_COUNT;
        ACTIVE_PHRASE_RULES = &PHRASE_RULES_NL;
    }

    static std::vector<std::string> keysAt(int hour, int minute) {
        struct tm t {};
        t.tm_hour = hour;
        t.tm_min = minute;
        std::vector<std::string> keys;
        for (const auto& seg : get_word_segments_with_keys(&t)) {
            keys.push_back(seg.key);
        }
        return keys;
    }
};

// --------------------------------------------------------------------------
// Every slot a rule table names must exist on the plate
// --------------------------------------------------------------------------
// This is the check that actually protects a new variant: a table asking for
// MIN_20 or THREEQUARTER on a plate that lacks the word would silently show a
// phrase with a missing word instead of failing loudly.

static void expectAllSlotsExist(const PhraseRules& rules) {
    for (int step = 0; step < 12; ++step) {
        for (const char* slot : rules.steps[step].slots) {
            if (!slot) continue;
            EXPECT_NE(nullptr, find_word(slot))
                << rules.id << " step :" << (step * 5) << " wants missing slot " << slot;
        }
        if (rules.steps[step].withOClock) {
            EXPECT_NE(nullptr, find_word("OCLOCK"))
                << rules.id << " step :" << (step * 5) << " wants missing slot OCLOCK";
        }
    }
    for (int h = 0; h < 12; ++h) {
        EXPECT_NE(nullptr, find_word(phraseHourKey(h)))
            << rules.id << " misses hour word " << phraseHourKey(h);
    }
}

TEST_F(GermanPhraseTest, StandardRules_AllSlotsPresentOnPlate) {
    expectAllSlotsExist(DE_RULES_STANDARD);
}

TEST_F(GermanPhraseTest, SuedRules_AllSlotsPresentOnPlate) {
    ACTIVE_PHRASE_RULES = &DE_RULES_SUED;
    expectAllSlotsExist(DE_RULES_SUED);
}

TEST_F(GermanPhraseTest, NordHalbRules_AllSlotsPresentOnPlate) {
    ACTIVE_PHRASE_RULES = &DE_RULES_NORD_HALB;
    expectAllSlotsExist(DE_RULES_NORD_HALB);
}

TEST_F(GermanPhraseTest, SuedZwanzigRules_AllSlotsPresentOnPlate) {
    ACTIVE_PHRASE_RULES = &DE_RULES_SUED_ZWANZIG;
    expectAllSlotsExist(DE_RULES_SUED_ZWANZIG);
}

TEST_F(GermanPhraseTest, PrefixAlwaysPresent) {
    for (int m = 0; m < 60; ++m) {
        auto keys = keysAt(9, m);
        ASSERT_GE(keys.size(), 3u);
        EXPECT_EQ("PREFIX_A", keys[0]);
        EXPECT_EQ("PREFIX_B", keys[1]);
    }
}

// --------------------------------------------------------------------------
// Nord / Hochdeutsch phrasing
// --------------------------------------------------------------------------

TEST_F(GermanPhraseTest, Standard_FullHour) {
    // "es ist drei Uhr" — hour word, then UHR
    EXPECT_EQ(std::vector<std::string>({"PREFIX_A", "PREFIX_B", "H_3", "OCLOCK"}),
              keysAt(15, 0));
}

TEST_F(GermanPhraseTest, Standard_TwentyPast) {
    // "es ist zwanzig nach drei" — not "zehn vor halb vier"
    EXPECT_EQ(std::vector<std::string>({"PREFIX_A", "PREFIX_B", "MIN_20", "PAST", "H_3"}),
              keysAt(15, 20));
}

TEST_F(GermanPhraseTest, Standard_QuarterPastKeepsCurrentHour) {
    EXPECT_EQ(std::vector<std::string>({"PREFIX_A", "PREFIX_B", "QUARTER", "PAST", "H_3"}),
              keysAt(15, 15));
}

TEST_F(GermanPhraseTest, Standard_HalfNamesNextHour) {
    // German "halb vier" is 15:30 — the hour word rolls over.
    EXPECT_EQ(std::vector<std::string>({"PREFIX_A", "PREFIX_B", "HALF", "H_4"}),
              keysAt(15, 30));
}

TEST_F(GermanPhraseTest, Standard_TwentyTo) {
    EXPECT_EQ(std::vector<std::string>({"PREFIX_A", "PREFIX_B", "MIN_20", "TO", "H_4"}),
              keysAt(15, 40));
}

TEST_F(GermanPhraseTest, Standard_QuarterTo) {
    EXPECT_EQ(std::vector<std::string>({"PREFIX_A", "PREFIX_B", "QUARTER", "TO", "H_4"}),
              keysAt(15, 45));
}

// --------------------------------------------------------------------------
// Süd-Ost phrasing — the four steps that differ
// --------------------------------------------------------------------------

TEST_F(GermanPhraseTest, Sued_QuarterNamesNextHour) {
    ACTIVE_PHRASE_RULES = &DE_RULES_SUED;
    // "viertel vier" = 15:15
    EXPECT_EQ(std::vector<std::string>({"PREFIX_A", "PREFIX_B", "QUARTER", "H_4"}),
              keysAt(15, 15));
}

TEST_F(GermanPhraseTest, Sued_TwentyPastGoesViaHalb) {
    ACTIVE_PHRASE_RULES = &DE_RULES_SUED;
    // "zehn vor halb vier"
    EXPECT_EQ(std::vector<std::string>({"PREFIX_A", "PREFIX_B", "MIN_10", "TO", "HALF", "H_4"}),
              keysAt(15, 20));
}

TEST_F(GermanPhraseTest, Sued_TwentyToGoesViaHalb) {
    ACTIVE_PHRASE_RULES = &DE_RULES_SUED;
    // "zehn nach halb vier"
    EXPECT_EQ(std::vector<std::string>({"PREFIX_A", "PREFIX_B", "MIN_10", "PAST", "HALF", "H_4"}),
              keysAt(15, 40));
}

TEST_F(GermanPhraseTest, Sued_ThreeQuarter) {
    ACTIVE_PHRASE_RULES = &DE_RULES_SUED;
    // "dreiviertel vier" = 15:45
    EXPECT_EQ(std::vector<std::string>({"PREFIX_A", "PREFIX_B", "THREEQUARTER", "H_4"}),
              keysAt(15, 45));
}

TEST_F(GermanPhraseTest, Dialects_AgreeOnEveryOtherStep) {
    const PhraseRules* all[] = { &DE_RULES_STANDARD, &DE_RULES_SUED,
                                 &DE_RULES_NORD_HALB, &DE_RULES_SUED_ZWANZIG };
    for (int step = 0; step < 12; ++step) {
        if (step == 3 || step == 4 || step == 8 || step == 9) continue;  // :15 :20 :40 :45
        ACTIVE_PHRASE_RULES = &DE_RULES_STANDARD;
        auto standard = keysAt(15, step * 5);
        for (const PhraseRules* rules : all) {
            ACTIVE_PHRASE_RULES = rules;
            EXPECT_EQ(standard, keysAt(15, step * 5))
                << rules->id << " diverges at :" << (step * 5);
        }
    }
}

// --------------------------------------------------------------------------
// The two axes are genuinely independent
// --------------------------------------------------------------------------
// Four tables built by hand invite drift: the whole point of splitting the
// axes is that :15/:45 is decided by `quarters` alone and :20/:40 by
// `twenties` alone. These assert exactly that, per axis value, so a typo in
// one of the mixed tables cannot pass as a dialect quirk.

TEST_F(GermanPhraseTest, QuartersAxis_DecidesQuarterStepsAlone) {
    // quarters = "nach": both tables that carry it phrase :15/:45 the same way,
    // whatever they do at :20/:40.
    for (int minute : {15, 45}) {
        ACTIVE_PHRASE_RULES = &DE_RULES_STANDARD;
        auto nach = keysAt(15, minute);
        ACTIVE_PHRASE_RULES = &DE_RULES_NORD_HALB;
        EXPECT_EQ(nach, keysAt(15, minute)) << "quarters=nach differs at :" << minute;

        ACTIVE_PHRASE_RULES = &DE_RULES_SUED;
        auto viertel = keysAt(15, minute);
        ACTIVE_PHRASE_RULES = &DE_RULES_SUED_ZWANZIG;
        EXPECT_EQ(viertel, keysAt(15, minute)) << "quarters=viertel differs at :" << minute;

        EXPECT_NE(nach, viertel) << "the quarters axis does nothing at :" << minute;
    }
}

TEST_F(GermanPhraseTest, TwentiesAxis_DecidesTwentyStepsAlone) {
    for (int minute : {20, 40}) {
        ACTIVE_PHRASE_RULES = &DE_RULES_STANDARD;
        auto zwanzig = keysAt(15, minute);
        ACTIVE_PHRASE_RULES = &DE_RULES_SUED_ZWANZIG;
        EXPECT_EQ(zwanzig, keysAt(15, minute)) << "twenties=zwanzig differs at :" << minute;

        ACTIVE_PHRASE_RULES = &DE_RULES_SUED;
        auto halb = keysAt(15, minute);
        ACTIVE_PHRASE_RULES = &DE_RULES_NORD_HALB;
        EXPECT_EQ(halb, keysAt(15, minute)) << "twenties=halb differs at :" << minute;

        EXPECT_NE(zwanzig, halb) << "the twenties axis does nothing at :" << minute;
    }
}

TEST_F(GermanPhraseTest, MixedDialect_NachPlusHalb) {
    ACTIVE_PHRASE_RULES = &DE_RULES_NORD_HALB;
    // "viertel nach drei" — the northern quarter …
    EXPECT_EQ(std::vector<std::string>({"PREFIX_A", "PREFIX_B", "QUARTER", "PAST", "H_3"}),
              keysAt(15, 15));
    // … with the southern twenty: "zehn nach halb vier"
    EXPECT_EQ(std::vector<std::string>({"PREFIX_A", "PREFIX_B", "MIN_10", "PAST", "HALF", "H_4"}),
              keysAt(15, 40));
}

TEST_F(GermanPhraseTest, MixedDialect_ViertelPlusZwanzig) {
    ACTIVE_PHRASE_RULES = &DE_RULES_SUED_ZWANZIG;
    // "viertel vier" = 15:15
    EXPECT_EQ(std::vector<std::string>({"PREFIX_A", "PREFIX_B", "QUARTER", "H_4"}),
              keysAt(15, 15));
    // "zwanzig vor vier"
    EXPECT_EQ(std::vector<std::string>({"PREFIX_A", "PREFIX_B", "MIN_20", "TO", "H_4"}),
              keysAt(15, 40));
}

// --------------------------------------------------------------------------
// EIN vs EINS
// --------------------------------------------------------------------------

TEST_F(GermanPhraseTest, OneOClockUsesAltHourWord) {
    // "es ist ein Uhr" — the shortened form, only when UHR is lit.
    auto keys = keysAt(13, 0);
    EXPECT_EQ(std::vector<std::string>({"PREFIX_A", "PREFIX_B", "H_1_ALT", "OCLOCK"}), keys);
}

TEST_F(GermanPhraseTest, FivePastOneUsesFullHourWord) {
    // "fünf nach eins" — no UHR, so the full form.
    EXPECT_EQ(std::vector<std::string>({"PREFIX_A", "PREFIX_B", "MIN_5", "PAST", "H_1"}),
              keysAt(13, 5));
}

TEST_F(GermanPhraseTest, AltHourWordIsDroppedWhenVariantHasNone) {
    // Only H_1 has an _ALT form on this plate; every other full hour falls
    // back to the plain hour word.
    for (int h = 0; h < 24; ++h) {
        if (h % 12 == 1) continue;
        auto keys = keysAt(h, 0);
        ASSERT_EQ(4u, keys.size());
        EXPECT_EQ(std::string(phraseHourKey(h % 12)), keys[2]);
        EXPECT_EQ("OCLOCK", keys[3]);
    }
}

// --------------------------------------------------------------------------
// Dutch behaviour is unchanged by the _ALT mechanism
// --------------------------------------------------------------------------

TEST_F(GermanPhraseTest, DutchNeverUsesAltHourWords) {
    TearDown();  // back to the Dutch test grid
    for (int h = 0; h < 24; ++h) {
        auto keys = keysAt(h, 0);
        for (const auto& k : keys) {
            EXPECT_EQ(std::string::npos, k.find("_ALT")) << "unexpected alt key " << k;
        }
    }
}

// --------------------------------------------------------------------------
// The plate itself
// --------------------------------------------------------------------------

TEST_F(GermanPhraseTest, NoWordExceedsTheStrip) {
    for (size_t w = 0; w < WORDS_DE_50x50_V1_COUNT; ++w) {
        const WordPosition& word = WORDS_DE_50x50_V1[w];
        for (int i = 0; i < word.count; ++i) {
            EXPECT_GE(word.indices[i], 0) << word.word;
            EXPECT_LT(word.indices[i], LED_COUNT_TOTAL_DE_50x50_V1) << word.word;
        }
    }
}

TEST_F(GermanPhraseTest, WordKeysAreUnique) {
    std::set<std::string> keys;
    for (size_t w = 0; w < WORDS_DE_50x50_V1_COUNT; ++w) {
        EXPECT_TRUE(keys.insert(WORDS_DE_50x50_V1[w].word).second)
            << "duplicate key " << WORDS_DE_50x50_V1[w].word;
    }
}

// Splits a grid row into code points. FÜNF and ZWÖLF carry two-byte letters,
// so a byte index is not a column index.
static std::vector<std::string> codePoints(const char* row) {
    std::vector<std::string> out;
    for (const char* p = row; *p; ++p) {
        if ((static_cast<unsigned char>(*p) & 0xC0) == 0x80 && !out.empty()) {
            out.back() += *p;  // continuation byte
        } else {
            out.push_back(std::string(1, *p));
        }
    }
    return out;
}

// The 50x50 panel runs boustrophedon over 13 LEDs per row: 11 letters plus a
// frame LED at each end.
static std::string letterAt(int ledIndex) {
    const int row = ledIndex / 13;
    const int off = ledIndex % 13;
    const int col = (row % 2 == 0) ? off - 1 : 11 - off;
    if (row > 9 || col < 0 || col > 10) return "?";
    auto cells = codePoints(LETTER_GRID_DE_50x50_V1[row]);
    if (col >= static_cast<int>(cells.size())) return "?";
    return cells[col];
}

// The check that keeps the plate honest: every word must actually spell itself
// at its LED indices. A single transposed index would otherwise show a garbled
// word on the wall and pass every other test in this file.
TEST_F(GermanPhraseTest, EveryWordSpellsItselfOnThePlate) {
    const struct { const char* key; const char* word; } EXPECTED[] = {
        {"PREFIX_A", "ES"},        {"PREFIX_B", "IST"},
        {"MIN_5", "FÜNF"},         {"MIN_10", "ZEHN"},
        {"MIN_20", "ZWANZIG"},     {"QUARTER", "VIERTEL"},
        {"THREEQUARTER", "DREIVIERTEL"}, {"HALF", "HALB"},
        {"TO", "VOR"},             {"PAST", "NACH"},
        {"H_1", "EINS"},           {"H_1_ALT", "EIN"},
        {"H_2", "ZWEI"},           {"H_3", "DREI"},
        {"H_4", "VIER"},           {"H_5", "FÜNF"},
        {"H_6", "SECHS"},          {"H_7", "SIEBEN"},
        {"H_8", "ACHT"},           {"H_9", "NEUN"},
        {"H_10", "ZEHN"},          {"H_11", "ELF"},
        {"H_12", "ZWÖLF"},         {"OCLOCK", "UHR"},
    };

    for (const auto& e : EXPECTED) {
        const WordPosition* w = find_word(e.key);
        ASSERT_NE(nullptr, w) << e.key << " missing from the plate";
        std::string spelled;
        for (int i = 0; i < w->count; ++i) spelled += letterAt(w->indices[i]);
        EXPECT_EQ(std::string(e.word), spelled) << e.key << " does not spell " << e.word;
    }

    // And nothing is left over: every key on the plate is covered above.
    EXPECT_EQ(sizeof(EXPECTED) / sizeof(EXPECTED[0]), WORDS_DE_50x50_V1_COUNT);
}

TEST_F(GermanPhraseTest, LetterGridIsElevenCellsWide) {
    for (int row = 0; row < 10; ++row) {
        EXPECT_EQ(11u, codePoints(LETTER_GRID_DE_50x50_V1[row]).size())
            << "row " << row << " is not 11 cells wide";
    }
}

TEST_F(GermanPhraseTest, MinuteDotsSitOutsideTheLetterGrid) {
    for (size_t i = 0; i < EXTRA_MINUTES_DE_50x50_V1_COUNT; ++i) {
        EXPECT_GE(EXTRA_MINUTES_DE_50x50_V1[i], LED_COUNT_GRID_DE_50x50_V1);
        EXPECT_LT(EXTRA_MINUTES_DE_50x50_V1[i], LED_COUNT_TOTAL_DE_50x50_V1);
    }
}

// ==========================================================================
// 80x40 plate — 20 columns x 6 rows, German only
// ==========================================================================
// Same rule tables as the 50x50, different plate. The phrase behaviour itself
// is covered above; what is specific to a plate is whether it carries every
// word the tables ask for, and whether each word sits where its indices say.

class German80x40PlateTest : public GermanPhraseTest {
protected:
    void SetUp() override {
        ACTIVE_WORDS = WORDS_DE_80x40_V1;
        ACTIVE_WORD_COUNT = WORDS_DE_80x40_V1_COUNT;
        EXTRA_MINUTE_LEDS = EXTRA_MINUTES_DE_80x40_V1;
        EXTRA_MINUTE_LED_COUNT = EXTRA_MINUTES_DE_80x40_V1_COUNT;
        ACTIVE_PHRASE_RULES = &DE_RULES_STANDARD;
    }
};

// Seven strips of 22: 20 letters plus a frame LED at each end, boustrophedon.
static const int kCols80 = 20;
static const int kRows80 = 6;
static const int kStrip80 = kCols80 + 2;

static std::string letterAt80x40(int ledIndex) {
    const int row = ledIndex / kStrip80;
    const int off = ledIndex % kStrip80;
    const int col = (row % 2 == 0) ? off - 1 : kCols80 - off;
    if (row >= kRows80 || col < 0 || col >= kCols80) return "?";
    auto cells = codePoints(LETTER_GRID_DE_80x40_V1[row]);
    if (col >= static_cast<int>(cells.size())) return "?";
    return cells[col];
}

TEST_F(German80x40PlateTest, EveryDialectFindsAllItsWordsOnThePlate) {
    for (size_t d = 0; d < DIALECTS_DE_COUNT; ++d) {
        SCOPED_TRACE(DIALECTS_DE[d].id);
        ACTIVE_PHRASE_RULES = DIALECTS_DE[d].rules;
        expectAllSlotsExist(*DIALECTS_DE[d].rules);
    }
}

TEST_F(German80x40PlateTest, EveryWordSpellsItselfOnThePlate) {
    const struct { const char* key; const char* word; } EXPECTED[] = {
        {"PREFIX_A", "ES"},        {"PREFIX_B", "IST"},
        {"MIN_5", "FÜNF"},         {"MIN_10", "ZEHN"},
        {"MIN_20", "ZWANZIG"},     {"QUARTER", "VIERTEL"},
        {"THREEQUARTER", "DREIVIERTEL"}, {"HALF", "HALB"},
        {"TO", "VOR"},             {"PAST", "NACH"},
        {"H_1", "EINS"},           {"H_1_ALT", "EIN"},
        {"H_2", "ZWEI"},           {"H_3", "DREI"},
        {"H_4", "VIER"},           {"H_5", "FÜNF"},
        {"H_6", "SECHS"},          {"H_7", "SIEBEN"},
        {"H_8", "ACHT"},           {"H_9", "NEUN"},
        {"H_10", "ZEHN"},          {"H_11", "ELF"},
        {"H_12", "ZWÖLF"},         {"OCLOCK", "UHR"},
    };

    for (const auto& e : EXPECTED) {
        const WordPosition* w = find_word(e.key);
        ASSERT_NE(nullptr, w) << e.key << " missing from the plate";
        std::string spelled;
        for (int i = 0; i < w->count; ++i) spelled += letterAt80x40(w->indices[i]);
        EXPECT_EQ(std::string(e.word), spelled) << e.key << " does not spell " << e.word;
    }
    EXPECT_EQ(sizeof(EXPECTED) / sizeof(EXPECTED[0]), WORDS_DE_80x40_V1_COUNT);
}

TEST_F(German80x40PlateTest, LetterGridIsTwentyCellsWide) {
    for (int row = 0; row < kRows80; ++row) {
        EXPECT_EQ(static_cast<size_t>(kCols80),
                  codePoints(LETTER_GRID_DE_80x40_V1[row]).size())
            << "row " << row << " is not 20 cells wide";
    }
    // The minute row is drawn at the same width so the marks line up.
    EXPECT_EQ(static_cast<size_t>(kCols80),
              codePoints(LETTER_GRID_DE_80x40_V1[kRows80]).size());
}

TEST_F(German80x40PlateTest, WordsStayInsideTheLetterRowsAndKeysAreUnique) {
    std::set<std::string> keys;
    for (size_t w = 0; w < WORDS_DE_80x40_V1_COUNT; ++w) {
        const WordPosition& word = WORDS_DE_80x40_V1[w];
        EXPECT_TRUE(keys.insert(word.word).second) << "duplicate key " << word.word;
        for (int i = 0; i < word.count; ++i) {
            EXPECT_GE(word.indices[i], 0) << word.word;
            EXPECT_LT(word.indices[i], LED_COUNT_GRID_DE_80x40_V1) << word.word;
        }
    }
}

// Every word reads left to right on one row: consecutive letters are adjacent
// columns. Catches an index that lands on the right letter in the wrong place
// (ZEHN and FÜNF each occur twice on this plate).
TEST_F(German80x40PlateTest, EveryWordIsOneHorizontalRun) {
    for (size_t w = 0; w < WORDS_DE_80x40_V1_COUNT; ++w) {
        const WordPosition& word = WORDS_DE_80x40_V1[w];
        const int row = word.indices[0] / kStrip80;
        const int step = (row % 2 == 0) ? 1 : -1;
        for (int i = 1; i < word.count; ++i) {
            EXPECT_EQ(word.indices[i - 1] + step, word.indices[i]) << word.word;
            EXPECT_EQ(row, word.indices[i] / kStrip80) << word.word;
        }
    }
}

// The plate is read top to bottom, left to right. Whatever a dialect lights,
// the words must appear in spoken order: "ES IST ZEHN VOR HALB ELF", never
// "HALB VOR". A plate laid out with a word on the wrong side fails here.
TEST_F(German80x40PlateTest, EveryPhraseReadsInSpokenOrder) {
    auto readingPos = [](int led) {
        const int row = led / kStrip80;
        const int off = led % kStrip80;
        return row * kCols80 + ((row % 2 == 0) ? off - 1 : kCols80 - off);
    };
    for (size_t d = 0; d < DIALECTS_DE_COUNT; ++d) {
        ACTIVE_PHRASE_RULES = DIALECTS_DE[d].rules;
        for (int hour = 0; hour < 12; ++hour) {
            for (int minute = 0; minute < 60; minute += 5) {
                int last = -1;
                for (const auto& key : keysAt(hour, minute)) {
                    const WordPosition* w = find_word(key.c_str());
                    ASSERT_NE(nullptr, w) << key;
                    const int pos = readingPos(w->indices[0]);
                    EXPECT_GT(pos, last)
                        << DIALECTS_DE[d].id << " " << hour << ":" << minute
                        << " — " << key << " is out of reading order";
                    last = pos;
                }
            }
        }
    }
}

// Two words lit in the same phrase must not touch: with no dark letter between
// them they read as one word. (DREI/VIER/SECHS do touch on this plate, which
// is fine — only one hour is ever lit.)
TEST_F(German80x40PlateTest, WordsLitTogetherNeverTouch) {
    for (size_t d = 0; d < DIALECTS_DE_COUNT; ++d) {
        ACTIVE_PHRASE_RULES = DIALECTS_DE[d].rules;
        for (int hour = 0; hour < 12; ++hour) {
            for (int minute = 0; minute < 60; minute += 5) {
                std::set<int> lit;
                const auto keys = keysAt(hour, minute);
                for (const auto& key : keys) {
                    const WordPosition* w = find_word(key.c_str());
                    ASSERT_NE(nullptr, w) << key;
                    for (int i = 0; i < w->count; ++i) {
                        const int led = w->indices[i];
                        EXPECT_TRUE(lit.insert(led).second)
                            << DIALECTS_DE[d].id << " " << hour << ":" << minute
                            << " — LED " << led << " lit twice (" << key << ")";
                    }
                }
                for (const auto& key : keys) {
                    const WordPosition* w = find_word(key.c_str());
                    const int row = w->indices[0] / kStrip80;
                    int lo = w->indices[0], hi = w->indices[0];
                    for (int i = 1; i < w->count; ++i) {
                        lo = std::min(lo, w->indices[i]);
                        hi = std::max(hi, w->indices[i]);
                    }
                    // Neighbours on the same strip row, ignoring the frame LEDs.
                    for (int n : {lo - 1, hi + 1}) {
                        if (n / kStrip80 != row) continue;
                        EXPECT_EQ(0u, lit.count(n))
                            << DIALECTS_DE[d].id << " " << hour << ":" << minute
                            << " — " << key << " touches another lit word";
                    }
                }
            }
        }
    }
}

TEST_F(German80x40PlateTest, MinuteMarksSitUnderTheirColumns) {
    ASSERT_EQ(4u, EXTRA_MINUTES_DE_80x40_V1_COUNT);
    const auto marks = codePoints(LETTER_GRID_DE_80x40_V1[kRows80]);
    int previous = -1;
    for (size_t i = 0; i < EXTRA_MINUTES_DE_80x40_V1_COUNT; ++i) {
        const int led = EXTRA_MINUTES_DE_80x40_V1[i];
        EXPECT_GE(led, LED_COUNT_GRID_DE_80x40_V1);
        EXPECT_LT(led, LED_COUNT_TOTAL_DE_80x40_V1);
        EXPECT_GT(led, previous) << "minute marks must run left to right";
        previous = led;
        // Row 6 is even, so it runs left to right behind one frame LED.
        const int col = led - LED_COUNT_GRID_DE_80x40_V1 - 1;
        ASSERT_GE(col, 0);
        ASSERT_LT(col, kCols80);
        EXPECT_EQ("-", marks[col]) << "LED " << led << " is not under a mark";
    }
}

TEST_F(German80x40PlateTest, OneOClockUsesEinAndFivePastUsesEins) {
    auto has = [](const std::vector<std::string>& keys, const char* k) {
        return std::find(keys.begin(), keys.end(), k) != keys.end();
    };
    EXPECT_TRUE(has(keysAt(1, 0), "H_1_ALT"));
    EXPECT_FALSE(has(keysAt(1, 0), "H_1"));
    EXPECT_TRUE(has(keysAt(1, 5), "H_1"));
}

int main(int argc, char** argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
