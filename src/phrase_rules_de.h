#pragma once

#include <stddef.h>

#include "phrase_rules.h"

// German phrase rules, shared by every German grid variant. See
// phrase_rules_de.cpp for why they are four tables and two axes.
//
// Unused in a Dutch-only build; the linker drops them there.
extern const PhraseRules DE_RULES_STANDARD;      // nach + zwanzig  ("Hochdeutsch")
extern const PhraseRules DE_RULES_SUED;          // viertel + halb  ("Süd-Ost")
extern const PhraseRules DE_RULES_NORD_HALB;     // nach + halb
extern const PhraseRules DE_RULES_SUED_ZWANZIG;  // viertel + zwanzig

// The full set: all four readings, for a plate that carries ZWANZIG, VIERTEL
// and DREIVIERTEL. DIALECTS_DE[0] is what a device falls back to when no
// choice is stored.
extern const ClockDialect DIALECTS_DE[];
extern const size_t DIALECTS_DE_COUNT;

extern const DialectAxis DIALECT_AXES_DE[];
extern const size_t DIALECT_AXES_DE_COUNT;
