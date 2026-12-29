/**
 * @file        cvar_args.h
 * @brief       The command line of cvar::Init, read as CLI11 reads it
 *
 * @remarks     Port 1498 (host code round, 2026-12-27). On the Switch cvar.cpp used CLI11 for two kinds of option only
 *              ("--name value" / "--name=value" of a setting, "--name" / "--no-name" of a boolean one), which brought 210 KB of
 *              code with it: subcommands, validators, help pages, its configuration files. This is what App::parse does with
 *              those two kinds and with -h / --help, rule by rule, odd ones too; tools/tests/cvar_args_test.py gives both the
 *              same random command lines and compares every value, the order they are set in, what remains and the error's text.
 */
#pragma once

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rex::cvar::args {

// One setting the command line names: its place in the registry, whether it is a boolean, what was given for it.
struct Named {
  size_t index;
  bool flag;
  std::vector<std::string> values;
};

struct Parsed {
  std::vector<Named> named;            // in the registry's order
  std::vector<std::string> remaining;  // what no setting took, in the order given
  std::string error;                   // why it stopped; the settings are not applied then
};

inline constexpr std::string_view kSeparators = "_',";  // digit separators, the last the "C" locale's

inline std::string Without(std::string text, char c) {
  std::erase(text, c);
  return text;
}

// CLI11's to_flag_value: 1 / -1 for the words, else the number. errno is not 0 when it is neither.
inline int64_t FlagWord(std::string text) {
  for (char& c : text) c = char(std::tolower(static_cast<unsigned char>(c)));
  if (text.size() == 1) {
    const char c = text[0];
    if (c >= '1' && c <= '9') return c - '0';
    if (c == 't' || c == 'y' || c == '+') return 1;
    if (c != '0' && c != 'f' && c != 'n' && c != '-') errno = EINVAL;
    return -1;
  }
  if (text == "true" || text == "on" || text == "yes" || text == "enable") return 1;
  if (text == "false" || text == "off" || text == "no" || text == "disable") return -1;
  char* end = nullptr;
  const int64_t value = std::strtoll(text.c_str(), &end, 0);
  if (end != text.c_str() + text.size() && errno == 0) errno = EINVAL;
  return value;
}

// Its lexical_cast to double.
inline bool ToDouble(const std::string& text, double& out) {
  if (text.empty()) return false;
  char* end = nullptr;
  out = static_cast<double>(std::strtold(text.c_str(), &end));
  const char* const last = text.c_str() + text.size();
  while (end != last && std::isspace(static_cast<unsigned char>(*end))) ++end;
  if (end == last) return true;
  for (char c : kSeparators)
    if (text.find(c) != std::string::npos) return ToDouble(Without(text, c), out);
  return false;
}

// Its lexical_cast to int64_t: the value it leaves behind, also when it says the text is no number.
inline void ToInteger(const std::string& text, int64_t& out) {
  if (text.empty()) return;
  char* end = nullptr;
  errno = 0;
  int64_t value = std::strtoll(text.c_str(), &end, 0);
  if (errno == ERANGE) return;
  out = value;
  if (end == text.c_str() + text.size()) return;
  if (text == "true") {
    out = 1;
    return;
  }
  for (char c : kSeparators)
    if (text.find(c) != std::string::npos) return ToInteger(Without(text, c), out);
  if (std::isspace(static_cast<unsigned char>(text.back()))) {
    size_t a = 0, b = text.size();
    while (a < b && std::isspace(static_cast<unsigned char>(text[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(text[b - 1]))) --b;
    return ToInteger(text.substr(a, b - a), out);
  }
  if (text[0] != '0' || text.size() < 2) return;
  const int base = text[1] == 'o' || text[1] == 'O' ? 8 : text[1] == 'b' || text[1] == 'B' ? 2 : 0;
  if (!base) return;
  errno = 0;
  value = std::strtoll(text.c_str() + 2, &end, base);
  if (errno != ERANGE) out = value;
}

// A boolean's values added up ("--a --no-a" is 0), then above 0 or not.
inline bool FlagValue(const std::vector<std::string>& values) {
  double sum = 0;
  std::string text;
  for (const std::string& v : values) {
    double number = 0;
    if (!ToDouble(v, number)) {
      errno = 0;
      number = static_cast<double>(FlagWord(v));
      if (errno != 0) {
        for (const std::string& w : values) text += w;
        break;
      }
    }
    sum += number;
  }
  if (text.empty()) {
    char digits[40];
    std::snprintf(digits, sizeof(digits), "%.16g", sum);
    text = digits;
  }
  int64_t count = 0;
  ToInteger(text, count);
  return count > 0;
}

// "[[aabb]]": every character twice between double brackets is the text "[ab]".
inline std::string Unescaped(std::string text) {
  const size_t n = text.size();
  if (n < 4 || text[0] != '[' || text[1] != '[' || text[n - 1] != ']' || text[n - 2] != ']') return text;
  std::string out = "[";
  for (size_t i = 2; i < n - 2; i += 2) {
    if (text[i] != text[i + 1]) return text;
    out.push_back(text[i]);
  }
  out.push_back(']');
  return out;
}

// arguments: argv[1...]. find(name, flag, index): whether a setting has this name, a boolean one or not, and its place.
template <typename Find>
Parsed Parse(const std::vector<std::string>& arguments, Find&& find) {
  Parsed out;
  bool help = false, positional_only = false;
  auto starts = [](std::string_view a, size_t dashes) {  // "-x", "--x": neither '-', '!' nor anything up to a space next
    return a.size() > dashes && a[dashes] != '-' && static_cast<unsigned char>(a[dashes]) > 33;
  };
  std::string rest;  // of "-hrest", read as "-rest" next
  // cvar::Init tells CLI11 of the settings an argument names, so "-h-name" alone names none.
  auto given = [&arguments](std::string_view name) {
    for (std::string_view a : arguments) {
      if (!a.starts_with("--")) continue;
      a = a.substr(2, a.find('=') == std::string_view::npos ? std::string_view::npos : a.find('=') - 2);
      if (a == name || (a.starts_with("no-") && a.substr(3) == name)) return true;
    }
    return false;
  };
  for (size_t i = 0; i < arguments.size() || !rest.empty();) {
    const bool derived = !rest.empty();
    const std::string current = rest.empty() ? arguments[i++] : std::exchange(rest, {});
    const std::string_view view(current);
    if (positional_only || !view.starts_with("-")) {
      out.remaining.push_back(current);
      continue;
    }
    if (view == "--") {
      positional_only = true;
      out.remaining.push_back(current);
      continue;
    }
    if (!view.starts_with("--")) {
      if (view.size() > 1 && view[1] == 'h') {
        help = true;
        if (view.size() > 2) rest = "-" + current.substr(2);
      } else {
        out.remaining.push_back(current);
      }
      continue;
    }
    if (!starts(view, 2)) {
      out.remaining.push_back(current);
      continue;
    }
    const size_t equals = view.find('=');
    const std::string_view name = view.substr(2, equals == std::string_view::npos ? equals : equals - 2);
    std::string value(equals == std::string_view::npos ? std::string_view() : view.substr(equals + 1));
    if (name == "help") {
      help = true;
      continue;
    }
    size_t index = 0;
    bool flag = false, off = false;
    if (!find(name, flag, index) || (derived && !given(name))) {
      off = name.starts_with("no-") && find(name.substr(3), flag, index) && flag && (!derived || given(name.substr(3)));
      if (!off) {
        out.remaining.push_back(current);
        continue;
      }
    }
    if (flag) {
      if (value.empty() || value == "{}") {
        value = off ? "false" : "true";
      } else if (off) {
        errno = 0;
        const int64_t word = FlagWord(value);
        if (errno == 0) value = word == 1 ? "false" : word == -1 ? "true" : std::to_string(int64_t(0 - uint64_t(word)));
        errno = 0;
      }
    } else if (value.empty()) {  // the next argument, whatever it is
      if (i == arguments.size()) {
        out.error = "--" + std::string(name) + ": 1 required TEXT missing";
        break;
      }
      value = arguments[i++];
    }
    auto at = std::find_if(out.named.begin(), out.named.end(), [&](const Named& n) { return n.index >= index; });
    if (at == out.named.end() || at->index != index) at = out.named.insert(at, Named{index, flag, {}});
    at->values.push_back(Unescaped(std::move(value)));
  }
  if (out.error.empty() && help) out.error = "This should be caught in your main function, see examples";
  return out;
}

// Gives each setting its value, in the registry's order: set(index, value). A setting that takes a value and was given two is an
// error (its text is the answer), and those after it keep theirs.
template <typename NameOf, typename Set>
std::string Apply(const Parsed& parsed, NameOf&& name_of, Set&& set) {
  for (const Named& n : parsed.named) {
    if (n.flag) {
      set(n.index, FlagValue(n.values) ? std::string("true") : std::string("false"));
    } else if (n.values.size() == 1 || (n.values.size() == 2 && n.values[0] == "{}" && n.values[1] == "%%")) {  // CLI11's empty list
      set(n.index, n.values[0]);
    } else {
      return "--" + std::string(name_of(n.index)) + ": At most 1 required but received " + std::to_string(n.values.size());
    }
  }
  return {};
}

}  // namespace rex::cvar::args
