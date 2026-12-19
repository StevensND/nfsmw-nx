/**
 * @file        ui/switch_saltynx_rules.h
 * @brief       Port 831 (pes13-nx): reading `switch_saltynx = false` from the player's settings file text
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 *
 * switch_saltynx.cpp runs from the profiler thread before the cvars are loaded, so the one key it needs is read from
 * the TOML text itself. Pure text rule, no platform code (tools/tests/saltynx_key_test.cpp).
 */
#pragma once

#include <cstddef>
#include <cstring>

namespace rex::ui::switch_saltynx {

// True when a line of 'text' (NUL-terminated) starts with the key (no comment before it, spaces and tabs allowed),
// then '=', then `false`. A table header earlier on (`[section]`) does not matter: the key is only meant at the top
// level of the player's file, and a longer key with the same start (`switch_saltynx_x`) is not this key.
// The FIRST line that holds the key decides, as in TOML (a repeated key is an error there anyway).
inline bool KeyIsFalse(const char* text, const char* key) {
  if (!text || !key || !*key) {
    return false;
  }
  const size_t key_len = std::strlen(key);
  for (const char* p = std::strstr(text, key); p; p = std::strstr(p + 1, key)) {
    const char* line = p;
    while (line > text && (line[-1] == ' ' || line[-1] == '\t')) {
      --line;
    }
    if (line != text && line[-1] != '\n' && line[-1] != '\r') {
      continue;  // not the start of a line (a comment, another key's tail, a value)
    }
    const char* q = p + key_len;
    while (*q == ' ' || *q == '\t') {
      ++q;
    }
    if (*q != '=') {
      continue;
    }
    ++q;
    while (*q == ' ' || *q == '\t') {
      ++q;
    }
    if (std::strncmp(q, "false", 5) == 0) {
      const char c = q[5];
      return c == 0 || c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '#';
    }
    return false;  // the key is there with another value: true, or something this does not know
  }
  return false;
}

}  // namespace rex::ui::switch_saltynx
