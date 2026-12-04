#include "grid_variants/de_80x40_v1.h"

// German 20x6 layout for the 80x40 product (landscape plate, 800 x 400 mm).
//
// Letter grid, word positions and LED numbering are taken from the design
// sheet of 30-11-2026 ("de_grid_variants.xlsx", tab 80x40). The numbering in
// that sheet was checked against the 50x50 tab of the same workbook, which
// reproduces the indices the shipped 50x50 firmware uses.
//
// ⚠ Not yet verified on hardware. The sheet itself marks the LED pitch and the
// minute-dot columns as assumptions; if the built panel differs, the mapping
// formula and EXTRA_MINUTES below are the two things to revisit.
//
// --------------------------------------------------------------------------
// LED index mapping
// --------------------------------------------------------------------------
// Seven strips of 22 LEDs, boustrophedon: 20 letter cells plus one LED at each
// row end that sits behind the frame. Row 0 runs left→right.
//
//     index(r, c) = 22*r + 1  + c    for even r   (left → right)
//     index(r, c) = 22*r + 20 - c    for odd  r   (right → left)
//
// with r = 0..5 (letter rows, top to bottom) and c = 0..19 (columns, left to
// right as seen from the front).
//
// First/last letter index per row:
//   r0:   1..20    r1:  42..23    r2:  45..64
//   r3:  86..67    r4:  89..108   r5: 130..111
//
// The seventh strip (132..153, left→right) carries the four minute marks.
// Unlike the 50x50, the grid/extra split here is a clean row boundary.
// --------------------------------------------------------------------------

const uint16_t LED_COUNT_GRID_DE_80x40_V1 = 132;   // 6 rows x 22
const uint16_t LED_COUNT_EXTRA_DE_80x40_V1 = 22;   // minute row
const uint16_t LED_COUNT_TOTAL_DE_80x40_V1 =
    LED_COUNT_GRID_DE_80x40_V1 + LED_COUNT_EXTRA_DE_80x40_V1;

// --------------------------------------------------------------------------
// Letter grid
// --------------------------------------------------------------------------
// Used only for the setup preview — the firmware addresses LEDs by index and
// never reads a letter. test_phrase_rules checks that every word below spells
// itself in these rows.
//
// ⚠ ENCODING — Ü and Ö are two UTF-8 bytes each, so rows 0, 2 and 5 are longer
// in bytes than the 20 cells they hold. Decode per code point, not per byte.
const char* const LETTER_GRID_DE_80x40_V1[] = {
  "ESKISTLFÜNFRZEHNBPXM",  // r0: ES(0-1) IST(3-5) FÜNF_M(7-10) ZEHN_M(12-15)
  "ZWANZIGTDREIVIERTELQ",  // r1: ZWANZIG(0-6) DREIVIERTEL(8-18) VIERTEL(12-18)
  "VORKNACHWHALBQELFÜNF",  // r2: VOR(0-2) NACH(4-7) HALB(9-12) ELF(14-16) FÜNF_H(16-19)
  "ZWEINSUDREIVIERSECHS",  // r3: ZWEI(0-3) EIN(2-4) EINS(2-5) DREI(7-10) VIER(11-14) SECHS(15-19)
  "SIEBENLACHTRNEUNZEHN",  // r4: SIEBEN(0-5) ACHT(7-10) NEUN(12-15) ZEHN_H(16-19)
  "ZWÖLFNAMKOPJSGXTBUHR",  // r5: ZWÖLF(0-4) UHR(17-19)
  ".....-..-..-..-....."   // minute marks under columns 5, 8, 11, 14 (0-based)
};

// Minute marks, left to right. Column c of the minute row is LED 132 + 1 + c.
const uint16_t EXTRA_MINUTES_DE_80x40_V1[] = {
  static_cast<uint16_t>(LED_COUNT_GRID_DE_80x40_V1 + 6),   // 138
  static_cast<uint16_t>(LED_COUNT_GRID_DE_80x40_V1 + 9),   // 141
  static_cast<uint16_t>(LED_COUNT_GRID_DE_80x40_V1 + 12),  // 144
  static_cast<uint16_t>(LED_COUNT_GRID_DE_80x40_V1 + 15)   // 147
};

// --------------------------------------------------------------------------
// Words — language-neutral slot keys
// --------------------------------------------------------------------------
// Every word runs horizontally; indices are listed in reading order, so they
// count down on the odd (right→left) rows.
//
// Deliberate letter sharing between mutually exclusive words:
//   ZWEI + EINS/EIN share E,I at (3,2)-(3,3)    ELF + FÜNF share the F at (2,16)
//   DREIVIERTEL contains VIERTEL
const WordPosition WORDS_DE_80x40_V1[] = {
  // prefix — split in two so "ES"/"IST" can animate separately, like HET/IS
  WPOS("PREFIX_A",     1, 2),                             // ES      (0,0)-(0,1)
  WPOS("PREFIX_B",     4, 5, 6),                          // IST     (0,3)-(0,5)

  // minute words
  WPOS("MIN_5",        8, 9, 10, 11),                     // FÜNF    (0,7)-(0,10)
  WPOS("MIN_10",       13, 14, 15, 16),                   // ZEHN    (0,12)-(0,15)
  WPOS("MIN_20",       42, 41, 40, 39, 38, 37, 36),       // ZWANZIG (1,0)-(1,6)
  WPOS("QUARTER",      30, 29, 28, 27, 26, 25, 24),       // VIERTEL (1,12)-(1,18)
  WPOS("THREEQUARTER", 34, 33, 32, 31, 30, 29, 28, 27, 26, 25, 24),
                                                          // DREIVIERTEL (1,8)-(1,18)
  WPOS("HALF",         54, 55, 56, 57),                   // HALB    (2,9)-(2,12)

  // direction
  WPOS("TO",           45, 46, 47),                       // VOR     (2,0)-(2,2)
  WPOS("PAST",         49, 50, 51, 52),                   // NACH    (2,4)-(2,7)

  // hours
  WPOS("H_1",          84, 83, 82, 81),                   // EINS    (3,2)-(3,5)
  WPOS("H_1_ALT",      84, 83, 82),                       // EIN     (3,2)-(3,4) — "ein Uhr"
  WPOS("H_2",          86, 85, 84, 83),                   // ZWEI    (3,0)-(3,3)
  WPOS("H_3",          79, 78, 77, 76),                   // DREI    (3,7)-(3,10)
  WPOS("H_4",          75, 74, 73, 72),                   // VIER    (3,11)-(3,14)
  WPOS("H_5",          61, 62, 63, 64),                   // FÜNF    (2,16)-(2,19)
  WPOS("H_6",          71, 70, 69, 68, 67),               // SECHS   (3,15)-(3,19)
  WPOS("H_7",          89, 90, 91, 92, 93, 94),           // SIEBEN  (4,0)-(4,5)
  WPOS("H_8",          96, 97, 98, 99),                   // ACHT    (4,7)-(4,10)
  WPOS("H_9",          101, 102, 103, 104),               // NEUN    (4,12)-(4,15)
  WPOS("H_10",         105, 106, 107, 108),               // ZEHN    (4,16)-(4,19)
  WPOS("H_11",         59, 60, 61),                       // ELF     (2,14)-(2,16)
  WPOS("H_12",         130, 129, 128, 127, 126),          // ZWÖLF   (5,0)-(5,4)

  WPOS("OCLOCK",       113, 112, 111),                    // UHR     (5,17)-(5,19)
};

const size_t WORDS_DE_80x40_V1_COUNT =
    sizeof(WORDS_DE_80x40_V1) / sizeof(WORDS_DE_80x40_V1[0]);
const size_t EXTRA_MINUTES_DE_80x40_V1_COUNT =
    sizeof(EXTRA_MINUTES_DE_80x40_V1) / sizeof(EXTRA_MINUTES_DE_80x40_V1[0]);

// This plate carries ZWANZIG, VIERTEL and DREIVIERTEL, so it registers the
// full shared German dialect set (DIALECTS_DE) in grid_layout.cpp.
