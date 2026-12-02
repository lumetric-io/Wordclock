#pragma once

// NVS layout of the language choice, shared by the two firmwares that touch it.
//
// The per-device firmware owns these keys (language_settings.cpp). Bootstrap
// writes them once, just before it installs a product, so a clock leaves the
// factory already speaking the language of the plate that was mounted on it.
// Bootstrap compiles neither language_settings.cpp nor grid_layout.cpp, so the
// names live here: a key renamed on one side only would make the factory
// choice silently vanish, and the clock would fall back to the build default.
namespace LanguageNvs {

constexpr const char* NS_DISPLAY = "wc_display";
constexpr const char* KEY_LANG = "lang";
constexpr const char* KEY_DIALECT = "dialect";
constexpr const char* KEY_SOURCE = "lang_src";

constexpr const char* SRC_DEFAULT = "default";
constexpr const char* SRC_USER = "user";
constexpr const char* SRC_MIGRATED = "migrated";
constexpr const char* SRC_FACTORY = "factory";

}  // namespace LanguageNvs
