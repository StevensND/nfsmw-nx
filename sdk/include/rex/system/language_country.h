#pragma once
// Port 1226 (the idea of fh1-nx, KazekiKitten; its fh1_system_language.h, 2026-12-26): the country that goes with the language
// the game is told. The console's language set the Xbox 360's language alone, and the country stayed the United States: a game
// that asks for both (XGetLocale, XCONFIG_USER_COUNTRY: British spelling, Mexican or Castilian Spanish, dates, prices) saw a
// French or Japanese console in America. The numbers are the Xbox 360's country ids (xam_locale.cpp's tables).
#include <cstdint>

namespace rex::system {

constexpr uint32_t kCountryUnitedStates = 103;

// By the Xbox 360's language (XLanguage): the country it is first spoken in. For a language picked by its name.
constexpr uint32_t CountryOfLanguage(uint32_t language) {
  switch (language) {
    case 2: return 53;    // Japanese: JP
    case 3: return 24;    // German: DE
    case 4: return 34;    // French: FR
    case 5: return 31;    // Spanish: ES
    case 6: return 50;    // Italian: IT
    case 7: return 56;    // Korean: KR
    case 8: return 101;   // Chinese, traditional: TW
    case 9: return 84;    // Portuguese: PT
    case 10: return 20;   // Chinese, simplified: CN
    case 11: return 82;   // Polish: PL
    case 12: return 88;   // Russian: RU
    default: return kCountryUnitedStates;
  }
}

// By the Switch's own setting (libnx's SetLanguage), which names a region for some: `language` is what it maps to.
constexpr uint32_t CountryOfSwitchLanguage(int set_language, uint32_t language) {
  switch (set_language) {
    case 8: return 74;    // Dutch (the game is told English): NL
    case 12: return 35;   // British English: GB
    case 13: return 16;   // Canadian French: CA
    case 14: return 71;   // Latin American Spanish: MX
    case 17: return 13;   // Brazilian Portuguese: BR
    default: return CountryOfLanguage(language);
  }
}

}  // namespace rex::system
