// Port 1318 (PES18-NX, JohnJames29, 2026-12-27): the rows menu_hidden_rows leaves out of the game menu (game_menu.cpp). Tested by
// tools/tests/menu_row_rule_test.cpp.
#pragma once

#include <string_view>

namespace blur {

// Is 'key' one of the comma-separated 'list' (the blanks around each do not count)?
constexpr bool KeyListed(std::string_view list, std::string_view key) {
  while (!key.empty() && !list.empty()) {
    const size_t comma = list.find(',');
    std::string_view item = list.substr(0, comma);
    list = comma == std::string_view::npos ? std::string_view{} : list.substr(comma + 1);
    while (!item.empty() && (item.front() == ' ' || item.front() == '\t')) item.remove_prefix(1);
    while (!item.empty() && (item.back() == ' ' || item.back() == '\t')) item.remove_suffix(1);
    if (item == key)
      return true;
  }
  return false;
}

}  // namespace blur
