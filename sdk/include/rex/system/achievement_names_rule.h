#pragma once
// Port 553 (2026-12-04; GitHub issue 2 of renut_nx_ultimate_base, from PortZone's maintainer; the form of fnxf_xiii's
// WriteNamesLocked, recomp-nx/fnxf_xiii at a0efb61, GPL-3.0, credit masagrator): the text of
// <user data>/achievements/names.toml, written beside the runtime's <TitleID>.toml so a store or launcher on the Switch
// can list a port's achievements without reading default.xex (encrypted and compressed there). PortZone's porter guide,
// docs/portzone-json.md "Achievements": a `title_id` (eight hex digits) and one [[achievements]] table each with `id`,
// `gamerscore`, `flags`, and `label_<language>`, `description_<language>`, `locked_<language>` for each of the game's
// languages among english, german, french, spanish and italian.
//
// Pure (no I/O), so it is tested alone (tools/tests/achievement_names_test.cpp). Every string is written as a TOML basic
// string: `"` and `\` escaped, control characters as \b \t \n \f \r or \uXXXX, and bytes that are not valid UTF-8
// replaced by U+FFFD, so the file always parses whatever the XDBF holds.
#include <cstdint>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

namespace rex::system {

// The languages PortZone reads, in the order written.
inline constexpr const char *kAchievementNameLanguages[] = {"english", "german", "french", "spanish", "italian"};
inline constexpr size_t kAchievementNameLanguageCount = std::size(kAchievementNameLanguages);

struct AchievementNameText {
  bool present = false;  // the game has this language (its XDBF title string is not empty)
  std::string label, description, locked;
};

struct AchievementNameEntry {
  uint16_t id = 0;
  uint16_t gamerscore = 0;
  uint32_t flags = 0;
  AchievementNameText text[kAchievementNameLanguageCount];  // by kAchievementNameLanguages
};

// The length of the valid UTF-8 sequence at s[i] (1-4), or 0 when it is not one (overlong forms, surrogates and code
// points past U+10FFFF included).
inline size_t Utf8SequenceLength(std::string_view s, size_t i) {
  const auto b = [&](size_t k) { return static_cast<unsigned char>(s[k]); };
  const unsigned char c = b(i);
  if (c < 0x80)
    return 1;
  size_t n;
  uint32_t cp;
  if ((c & 0xE0) == 0xC0) {
    n = 2;
    cp = c & 0x1F;
  } else if ((c & 0xF0) == 0xE0) {
    n = 3;
    cp = c & 0x0F;
  } else if ((c & 0xF8) == 0xF0) {
    n = 4;
    cp = c & 0x07;
  } else {
    return 0;
  }
  if (i + n > s.size())
    return 0;
  for (size_t k = 1; k < n; ++k) {
    if ((b(i + k) & 0xC0) != 0x80)
      return 0;
    cp = (cp << 6) | (b(i + k) & 0x3F);
  }
  static constexpr uint32_t kMin[5] = {0, 0, 0x80, 0x800, 0x10000};
  if (cp < kMin[n] || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
    return 0;
  return n;
}

// Port 1468 (host code round, 2026-12-27; idea 6665): the text grows in place, by one append a letter or a piece, where every
// line was made of five or six strings added together (9.9 KB of machine code for the function below). The same text.
[[gnu::noinline]] inline void AppendPiece(std::string &out, const char *text) { out.append(text); }

// A TOML basic string, quotes included, behind `out`.
[[gnu::noinline]] inline void AppendTomlBasicString(std::string &out, std::string_view s) {
  static constexpr char kHex[] = "0123456789ABCDEF";
  static constexpr char kEscaped[] = "\"\\\b\t\n\f\r", kLetter[] = "\"\\btnfr";  // \" \\ \b \t \n \f \r
  out.push_back('"');
  for (size_t i = 0; i < s.size();) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    size_t n = Utf8SequenceLength(s, i);
    char piece[6] = {'\\', 'u', '0', '0', kHex[c >> 4], kHex[c & 15]};
    const char *from = piece;
    size_t length = 6;
    if (n == 0) {
      from = "\xEF\xBF\xBD";  // U+FFFD for a byte that starts no valid sequence
      length = 3;
      n = 1;
    } else if (const char *at = c ? std::char_traits<char>::find(kEscaped, sizeof(kEscaped) - 1, char(c)) : nullptr) {
      piece[1] = kLetter[at - kEscaped];
      length = 2;
    } else if (c >= 0x20 && c != 0x7F) {
      from = s.data() + i;
      length = n;
    }
    out.append(from, length);
    i += n;
  }
  out.push_back('"');
}

inline std::string TomlBasicString(std::string_view s) {
  std::string out;
  AppendTomlBasicString(out, s);
  return out;
}

// The whole file. Languages the game lacks are left out of every table.
inline std::string AchievementNamesToml(uint32_t title_id, const std::vector<AchievementNameEntry> &entries) {
  std::string out;
  AppendPiece(out,
      "# The game's achievements from default.xex (its XDBF), written by the rexglue runtime at each start beside the\n"
      "# unlock file <TitleID>.toml, for launchers and stores (PortZone's names.toml). Not read by the game.\n\n"
      "title_id = \"");
  for (int shift = 28; shift >= 0; shift -= 4)
    out.push_back("0123456789ABCDEF"[(title_id >> shift) & 15]);
  AppendPiece(out, "\"\n");
  for (const AchievementNameEntry &e : entries) {
    const uint32_t numbers[] = {e.id, e.gamerscore, e.flags};
    static constexpr const char *kNumbers[] = {"\n[[achievements]]\nid = ", "\ngamerscore = ", "\nflags = "};
    for (size_t i = 0; i < 3; ++i) {
      AppendPiece(out, kNumbers[i]);
      char digits[11];
      char *at = digits + 10;
      *at = 0;
      uint32_t n = numbers[i];
      do
        *--at = char('0' + n % 10);
      while (n /= 10);
      AppendPiece(out, at);
    }
    AppendPiece(out, "\n");
    for (size_t l = 0; l < kAchievementNameLanguageCount; ++l) {
      const AchievementNameText &t = e.text[l];
      if (!t.present)
        continue;
      const std::string *const texts[] = {&t.label, &t.description, &t.locked};
      static constexpr const char *kTexts[] = {"label_", "description_", "locked_"};
      for (size_t i = 0; i < 3; ++i) {
        AppendPiece(out, kTexts[i]);
        AppendPiece(out, kAchievementNameLanguages[l]);
        AppendPiece(out, " = ");
        AppendTomlBasicString(out, *texts[i]);
        AppendPiece(out, "\n");
      }
    }
  }
  return out;
}

}  // namespace rex::system
