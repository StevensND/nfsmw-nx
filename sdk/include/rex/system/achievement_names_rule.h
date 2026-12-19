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

// A TOML basic string, quotes included.
inline std::string TomlBasicString(std::string_view s) {
  std::string out = "\"";
  out.reserve(s.size() + 2);
  for (size_t i = 0; i < s.size();) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    const size_t n = Utf8SequenceLength(s, i);
    if (n == 0) {
      out += "\xEF\xBF\xBD";  // U+FFFD for a byte that starts no valid sequence
      ++i;
      continue;
    }
    if (n > 1) {
      out.append(s.data() + i, n);
      i += n;
      continue;
    }
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\b': out += "\\b"; break;
      case '\t': out += "\\t"; break;
      case '\n': out += "\\n"; break;
      case '\f': out += "\\f"; break;
      case '\r': out += "\\r"; break;
      default:
        if (c < 0x20 || c == 0x7F) {
          static constexpr char kHex[] = "0123456789ABCDEF";
          out += "\\u00";
          out += kHex[c >> 4];
          out += kHex[c & 15];
        } else {
          out += static_cast<char>(c);
        }
    }
    ++i;
  }
  out += '"';
  return out;
}

// The whole file. Languages the game lacks are left out of every table.
inline std::string AchievementNamesToml(uint32_t title_id, const std::vector<AchievementNameEntry> &entries) {
  static constexpr char kHex[] = "0123456789ABCDEF";
  std::string id8;
  for (int shift = 28; shift >= 0; shift -= 4)
    id8 += kHex[(title_id >> shift) & 15];
  std::string out =
      "# The game's achievements from default.xex (its XDBF), written by the rexglue runtime at each start beside the\n"
      "# unlock file <TitleID>.toml, for launchers and stores (PortZone's names.toml). Not read by the game.\n\n";
  out += "title_id = \"" + id8 + "\"\n";
  for (const AchievementNameEntry &e : entries) {
    out += "\n[[achievements]]\n";
    out += "id = " + std::to_string(e.id) + "\n";
    out += "gamerscore = " + std::to_string(e.gamerscore) + "\n";
    out += "flags = " + std::to_string(e.flags) + "\n";
    for (size_t l = 0; l < kAchievementNameLanguageCount; ++l) {
      const AchievementNameText &t = e.text[l];
      if (!t.present)
        continue;
      const std::string key = kAchievementNameLanguages[l];
      out += "label_" + key + " = " + TomlBasicString(t.label) + "\n";
      out += "description_" + key + " = " + TomlBasicString(t.description) + "\n";
      out += "locked_" + key + " = " + TomlBasicString(t.locked) + "\n";
    }
  }
  return out;
}

}  // namespace rex::system
