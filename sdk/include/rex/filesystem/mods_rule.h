// Port 1950 (after svr2007-nx 1.1.0, seaman-271, 2026-12-27, and nefariousjosiah's WWE-SVR2007-RECOMP, whose mods folder it has;
// written anew for every game): the rules of the mods folder (mods.h), without project headers: tools/tests/mods_rule_test.cpp.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace rex::filesystem::mods {

constexpr char Fold(char c) { return c >= 'A' && c <= 'Z' ? char(c - 'A' + 'a') : c; }

inline std::string Folded(std::string_view s) {
  std::string out(s);
  for (char& c : out) c = Fold(c);
  return out;
}

constexpr bool SameWord(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    if (Fold(a[i]) != Fold(b[i])) return false;
  }
  return true;
}

constexpr bool EndsWithWord(std::string_view name, std::string_view end) {
  return name.size() > end.size() && SameWord(name.substr(name.size() - end.size()), end);
}

// The order mods are loaded in: by name in any case, a run of digits as the number it is (2_x before 10_x). Never 0 for two different
// names, so the order is the same on every start, whatever order the card lists them in.
constexpr int CompareNames(std::string_view a, std::string_view b) {
  const auto digit = [](char c) { return c >= '0' && c <= '9'; };
  size_t i = 0, j = 0;
  while (i < a.size() && j < b.size()) {
    if (digit(a[i]) && digit(b[j])) {
      while (i < a.size() && a[i] == '0') ++i;
      while (j < b.size() && b[j] == '0') ++j;
      size_t end_a = i, end_b = j;
      while (end_a < a.size() && digit(a[end_a])) ++end_a;
      while (end_b < b.size() && digit(b[end_b])) ++end_b;
      if (end_a - i != end_b - j) return end_a - i < end_b - j ? -1 : 1;
      for (; i < end_a; ++i, ++j) {
        if (a[i] != b[j]) return a[i] < b[j] ? -1 : 1;
      }
      continue;
    }
    const uint8_t x = uint8_t(Fold(a[i])), y = uint8_t(Fold(b[j]));
    if (x != y) return x < y ? -1 : 1;
    ++i, ++j;
  }
  if (i < a.size() || j < b.size()) return j < b.size() ? -1 : 1;
  return a.compare(b);  // (the case, or zeros in front of a number)
}

// What lies in the mods folder itself.
enum class Kind : uint8_t {
  kMod,     // a folder: a mod
  kOff,     // a folder the player switched off: named in mods_off, or its own name ends with ".off"
  kPacked,  // a .zip, .7z or .rar: not unpacked yet
  kOther,   // anything else (a readme, the report)
};

// `off`: the names switched off, '|' between them (blanks around a name do not count, nor does the case).
constexpr bool IsListed(std::string_view off, std::string_view name) {
  while (!off.empty()) {
    const size_t bar = off.find('|');
    std::string_view one = off.substr(0, bar);
    off = bar == std::string_view::npos ? std::string_view() : off.substr(bar + 1);
    while (!one.empty() && (one.front() == ' ' || one.front() == '\t')) one.remove_prefix(1);
    while (!one.empty() && (one.back() == ' ' || one.back() == '\t')) one.remove_suffix(1);
    if (!one.empty() && SameWord(one, name)) return true;
  }
  return false;
}

// Names computers leave on a card by themselves (a Mac's "._NAME" beside every file of a FAT card, Windows' folder settings); a folder of
// the kind is left out whole.
constexpr bool IsLitter(std::string_view name) {
  return name.empty() || name.front() == '.' || SameWord(name, "desktop.ini") || SameWord(name, "thumbs.db") || SameWord(name, "__MACOSX") ||
         SameWord(name, "System Volume Information");
}

constexpr Kind KindOf(std::string_view name, bool folder, std::string_view off) {
  if (IsLitter(name)) return Kind::kOther;
  if (folder) return EndsWithWord(name, ".off") || IsListed(off, name) ? Kind::kOff : Kind::kMod;
  return EndsWithWord(name, ".zip") || EndsWithWord(name, ".7z") || EndsWithWord(name, ".rar") ? Kind::kPacked : Kind::kOther;
}

// A game's program is recompiled into this one: a changed one would be loaded beside code that does not fit it. Never taken from a mod.
constexpr bool IsProgram(std::string_view name) {
  return EndsWithWord(name, ".xex") || EndsWithWord(name, ".xexp") || SameWord(name, "$SystemUpdate");
}

// Written for people: not worth a warning when the game has no such file.
constexpr bool IsDocument(std::string_view name) {
  for (std::string_view end : {".txt", ".md", ".nfo", ".url", ".pdf", ".rtf", ".htm", ".html", ".png", ".jpg", ".jpeg", ".gif", ".bmp", ".webp"}) {
    if (EndsWithWord(name, end)) return true;
  }
  return false;
}

// Where in the game a mod's file belongs. `parts`: its path in the mod's folder. A mod may lie in folders of its own ("My Mod/Files/media/
// a.bin"), so leading ones are left off until the rest is a file of the game's (kPath); else its place is below the first folder that
// the game has at its top too (kNew: a file added there); a file that names no folder of the game's is asked for by its name alone (kName:
// the caller looks whether the game has exactly one file of that name).
enum class Fit : uint8_t { kPath, kNew, kName };
struct Place {
  Fit fit = Fit::kName;
  uint32_t dropped = 0;  // the leading folders left off
  std::string path;      // in the game, '\' between; for kName the bare name
};

inline std::string Joined(const std::vector<std::string>& parts, size_t from, size_t to) {
  std::string path;
  for (size_t i = from; i < to; ++i) {
    if (!path.empty()) path += '\\';
    path += parts[i];
  }
  return path;
}

// `is_file(path)`, `is_folder(path)`: whether the game has it (in any case).
template <typename IsFile, typename IsFolder>
Place FindPlace(const std::vector<std::string>& parts, IsFile&& is_file, IsFolder&& is_folder) {
  const size_t n = parts.size();
  if (n == 0) return {};
  for (size_t k = 0; k == 0 || k + 1 < n; ++k) {
    std::string path = Joined(parts, k, n);
    if (is_file(path)) return {Fit::kPath, uint32_t(k), std::move(path)};
  }
  // The start whose folders the game has the most of, the first of those.
  size_t best = n, best_depth = 0;
  for (size_t k = 0; k + 1 < n; ++k) {
    size_t depth = 0;
    while (k + depth + 1 < n && is_folder(Joined(parts, k, k + depth + 1))) ++depth;
    if (depth > best_depth) best = k, best_depth = depth;
  }
  if (best < n) return {Fit::kNew, uint32_t(best), Joined(parts, best, n)};
  return {Fit::kName, uint32_t(n - 1), parts[n - 1]};
}

// Two files of one mod for the same place: whether `b` is meant rather than `a`, which came first in the listing's order (the one whose own
// path says the most: "media/a.bin" before "Other version/media/a.bin" before a loose "a.bin").
constexpr bool IsMeant(Fit fit_a, uint32_t dropped_a, Fit fit_b, uint32_t dropped_b) {
  if ((fit_a == Fit::kName) != (fit_b == Fit::kName)) return fit_a == Fit::kName;
  return dropped_b < dropped_a;
}

}  // namespace rex::filesystem::mods
