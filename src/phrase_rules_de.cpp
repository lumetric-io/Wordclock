#include "phrase_rules_de.h"

// ==========================================================================
// German phrase rules — four readings of one plate
// ==========================================================================
// The tables differ on four steps only (:15, :20, :40, :45), and those four
// split cleanly into two independent axes: :15/:45 (quarters) and :20/:40
// (twenties). Hence four tables, one per combination — see the axis block
// below. A plate that carries ZWANZIG, VIERTEL *and* DREIVIERTEL can spell
// every combination, so the dialect stays a firmware setting instead of a
// second plate.
//
// These tables name slots, not LEDs, so they belong to the language and not
// to one plate. They moved here from de_50x50_v1.cpp when a second German
// product arrived: a build that compiles in only its own variant file would
// otherwise not link them. The dialect ids are stored in NVS on clocks in the
// field — never rename one.
//
// A German plate that lacks one of those three words cannot use DIALECTS_DE.
// It declares its own, shorter ClockDialect list in its variant file, reusing
// the tables and ids below for the readings it can spell; test_phrase_rules
// (expectAllSlotsExist) is what catches a list that asks for a missing word.
//
// EIN vs EINS: German says "es ist ein Uhr" but "fünf nach eins". The engine
// needs no extra data for that — on a step that lights OCLOCK it prefers
// H_<n>_ALT when the variant defines it (here: EIN), otherwise H_<n>. Dutch
// variants define no _ALT keys, so their behaviour is unchanged.

// Nord / "Hochdeutsch": zwanzig nach, viertel nach, zwanzig vor, viertel vor.
const PhraseRules DE_RULES_STANDARD = {
  "de",
  {
    /* :00 */ { { nullptr,   nullptr, nullptr }, 0, true  },  // es ist ein Uhr
    /* :05 */ { { "MIN_5",   "PAST",  nullptr }, 0, false },  // fünf nach
    /* :10 */ { { "MIN_10",  "PAST",  nullptr }, 0, false },  // zehn nach
    /* :15 */ { { "QUARTER", "PAST",  nullptr }, 0, false },  // viertel nach
    /* :20 */ { { "MIN_20",  "PAST",  nullptr }, 0, false },  // zwanzig nach
    /* :25 */ { { "MIN_5",   "TO",    "HALF"  }, 1, false },  // fünf vor halb
    /* :30 */ { { "HALF",    nullptr, nullptr }, 1, false },  // halb
    /* :35 */ { { "MIN_5",   "PAST",  "HALF"  }, 1, false },  // fünf nach halb
    /* :40 */ { { "MIN_20",  "TO",    nullptr }, 1, false },  // zwanzig vor
    /* :45 */ { { "QUARTER", "TO",    nullptr }, 1, false },  // viertel vor
    /* :50 */ { { "MIN_10",  "TO",    nullptr }, 1, false },  // zehn vor
    /* :55 */ { { "MIN_5",   "TO",    nullptr }, 1, false },  // fünf vor
  }
};

// Süd-Ost (Sachsen, Schwaben, Österreich): viertel/dreiviertel name the hour
// being worked towards, and :20/:40 go via halb.
const PhraseRules DE_RULES_SUED = {
  "de-sued",
  {
    /* :00 */ { { nullptr,        nullptr, nullptr }, 0, true  },  // es ist ein Uhr
    /* :05 */ { { "MIN_5",        "PAST",  nullptr }, 0, false },  // fünf nach
    /* :10 */ { { "MIN_10",       "PAST",  nullptr }, 0, false },  // zehn nach
    /* :15 */ { { "QUARTER",      nullptr, nullptr }, 1, false },  // viertel <nächste>
    /* :20 */ { { "MIN_10",       "TO",    "HALF"  }, 1, false },  // zehn vor halb
    /* :25 */ { { "MIN_5",        "TO",    "HALF"  }, 1, false },  // fünf vor halb
    /* :30 */ { { "HALF",         nullptr, nullptr }, 1, false },  // halb
    /* :35 */ { { "MIN_5",        "PAST",  "HALF"  }, 1, false },  // fünf nach halb
    /* :40 */ { { "MIN_10",       "PAST",  "HALF"  }, 1, false },  // zehn nach halb
    /* :45 */ { { "THREEQUARTER", nullptr, nullptr }, 1, false },  // dreiviertel <nächste>
    /* :50 */ { { "MIN_10",       "TO",    nullptr }, 1, false },  // zehn vor
    /* :55 */ { { "MIN_5",        "TO",    nullptr }, 1, false },  // fünf vor
  }
};

// Mixed: quarters like the north, twenties via halb. Common well outside the
// "viertel elf" area — this is the combination that had no table until the two
// axes were split, and the reason a customer could previously only choose
// which half of the hour would be wrong.
const PhraseRules DE_RULES_NORD_HALB = {
  "de-nord-halb",
  {
    /* :00 */ { { nullptr,   nullptr, nullptr }, 0, true  },  // es ist ein Uhr
    /* :05 */ { { "MIN_5",   "PAST",  nullptr }, 0, false },  // fünf nach
    /* :10 */ { { "MIN_10",  "PAST",  nullptr }, 0, false },  // zehn nach
    /* :15 */ { { "QUARTER", "PAST",  nullptr }, 0, false },  // viertel nach
    /* :20 */ { { "MIN_10",  "TO",    "HALF"  }, 1, false },  // zehn vor halb
    /* :25 */ { { "MIN_5",   "TO",    "HALF"  }, 1, false },  // fünf vor halb
    /* :30 */ { { "HALF",    nullptr, nullptr }, 1, false },  // halb
    /* :35 */ { { "MIN_5",   "PAST",  "HALF"  }, 1, false },  // fünf nach halb
    /* :40 */ { { "MIN_10",  "PAST",  "HALF"  }, 1, false },  // zehn nach halb
    /* :45 */ { { "QUARTER", "TO",    nullptr }, 1, false },  // viertel vor
    /* :50 */ { { "MIN_10",  "TO",    nullptr }, 1, false },  // zehn vor
    /* :55 */ { { "MIN_5",   "TO",    nullptr }, 1, false },  // fünf vor
  }
};

// Mixed the other way: viertel/dreiviertel name the coming hour, but :20/:40
// stay on zwanzig rather than going via halb.
const PhraseRules DE_RULES_SUED_ZWANZIG = {
  "de-sued-zwanzig",
  {
    /* :00 */ { { nullptr,        nullptr, nullptr }, 0, true  },  // es ist ein Uhr
    /* :05 */ { { "MIN_5",        "PAST",  nullptr }, 0, false },  // fünf nach
    /* :10 */ { { "MIN_10",       "PAST",  nullptr }, 0, false },  // zehn nach
    /* :15 */ { { "QUARTER",      nullptr, nullptr }, 1, false },  // viertel <nächste>
    /* :20 */ { { "MIN_20",       "PAST",  nullptr }, 0, false },  // zwanzig nach
    /* :25 */ { { "MIN_5",        "TO",    "HALF"  }, 1, false },  // fünf vor halb
    /* :30 */ { { "HALF",         nullptr, nullptr }, 1, false },  // halb
    /* :35 */ { { "MIN_5",        "PAST",  "HALF"  }, 1, false },  // fünf nach halb
    /* :40 */ { { "MIN_20",       "TO",    nullptr }, 1, false },  // zwanzig vor
    /* :45 */ { { "THREEQUARTER", nullptr, nullptr }, 1, false },  // dreiviertel <nächste>
    /* :50 */ { { "MIN_10",       "TO",    nullptr }, 1, false },  // zehn vor
    /* :55 */ { { "MIN_5",        "TO",    nullptr }, 1, false },  // fünf vor
  }
};

// ==========================================================================
// Dialect axes
// ==========================================================================
// Two independent questions, each answered with a sentence rather than a
// region name: "Hochdeutsch" vs "Süd-Ost" asks the customer to place
// themselves on a dialect map, which is a question they can get wrong about
// their own speech. "viertel nach zehn" vs "viertel elf" is just recognition.
//
// The samples deliberately show both halves of each axis, because the choice
// governs two moments per hour, not one.

const DialectAxisOption DE_AXIS_QUARTERS_OPTIONS[] = {
  { "nach",    "viertel nach / viertel vor",  "viertel nach zehn · viertel vor elf" },
  { "viertel", "viertel / dreiviertel",       "viertel elf · dreiviertel elf" },
};

const DialectAxisOption DE_AXIS_TWENTIES_OPTIONS[] = {
  { "zwanzig", "zwanzig nach / zwanzig vor",  "zwanzig nach zehn · zwanzig vor elf" },
  { "halb",    "über halb",                   "zehn vor halb elf · zehn nach halb elf" },
};

const DialectAxis DIALECT_AXES_DE[] = {
  { "quarters", "Quarter hours", DE_AXIS_QUARTERS_OPTIONS,
    sizeof(DE_AXIS_QUARTERS_OPTIONS) / sizeof(DE_AXIS_QUARTERS_OPTIONS[0]) },
  { "twenties", "Twenty past and to", DE_AXIS_TWENTIES_OPTIONS,
    sizeof(DE_AXIS_TWENTIES_OPTIONS) / sizeof(DE_AXIS_TWENTIES_OPTIONS[0]) },
};
const size_t DIALECT_AXES_DE_COUNT =
    sizeof(DIALECT_AXES_DE) / sizeof(DIALECT_AXES_DE[0]);

// Axis values, in the order the axes are declared above: { quarters, twenties }.
static const char* const AXES_NORD[]         = { "nach",    "zwanzig" };
static const char* const AXES_SUED[]         = { "viertel", "halb"    };
static const char* const AXES_NORD_HALB[]    = { "nach",    "halb"    };
static const char* const AXES_SUED_ZWANZIG[] = { "viertel", "zwanzig" };

// All four combinations of the two axes. `de-nord` and `de-sued` keep their
// ids and their tables: they are what is already stored in the field, and the
// matched pairs remain the two most common answers. Index 0 is the fallback
// when nothing is stored.
//
// The per-dialect `sample` is now only used by clients that ignore axes; the
// dashboard renders one group per axis and uses the axis samples instead.
const ClockDialect DIALECTS_DE[] = {
  { "de-nord",         "Hochdeutsch",       "viertel nach zehn · zwanzig vor elf",
    &DE_RULES_STANDARD,     AXES_NORD },
  { "de-sued",         "Süd-Ost",           "viertel elf · zehn nach halb elf",
    &DE_RULES_SUED,         AXES_SUED },
  { "de-nord-halb",    "Gemischt (nach)",   "viertel nach zehn · zehn nach halb elf",
    &DE_RULES_NORD_HALB,    AXES_NORD_HALB },
  { "de-sued-zwanzig", "Gemischt (viertel)","viertel elf · zwanzig vor elf",
    &DE_RULES_SUED_ZWANZIG, AXES_SUED_ZWANZIG },
};
const size_t DIALECTS_DE_COUNT =
    sizeof(DIALECTS_DE) / sizeof(DIALECTS_DE[0]);
