// Port 1033 (tekken6-nx, 2026-12-26): the player's name (the 360's gamertag) from the key xam_player_name. Pure:
// tools/tests/player_name_rule_test.cpp.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace rex::system::xam {

// The name as a game gets it: 15 bytes of UTF-8 at most (a gamertag's 15 characters; its buffers hold 16 with the end), no
// character cut in two, no control characters, no blanks at the ends; what is not UTF-8 ends it. Empty: "User".
inline std::string PlayerName(std::string_view wanted) {
  std::string name;
  for (size_t i = 0; i < wanted.size();) {
    const uint8_t lead = uint8_t(wanted[i]);
    const size_t bytes = lead < 0x80 ? 1 : lead >= 0xC2 && lead < 0xE0 ? 2 : (lead & 0xF0) == 0xE0 ? 3 : lead >= 0xF0 && lead < 0xF5 ? 4 : 0;
    if (!bytes || i + bytes > wanted.size()) break;
    bool good = true;
    for (size_t k = 1; k < bytes; ++k) good &= (uint8_t(wanted[i + k]) & 0xC0) == 0x80;
    if (!good) break;
    const bool blank = lead == ' ' || lead == '\t';
    if ((lead >= 0x20 && lead != 0x7F) || blank) {
      if (!(blank && name.empty())) {
        if (name.size() + bytes > 15) break;
        name.append(blank ? std::string_view(" ") : wanted.substr(i, bytes));
      }
    }
    i += bytes;
  }
  while (!name.empty() && name.back() == ' ') name.pop_back();
  return name.empty() ? std::string("User") : name;
}

}  // namespace rex::system::xam
