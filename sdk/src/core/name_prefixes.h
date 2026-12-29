// Port 1313 (PES18-NX, 2026-12-27): the thread-name lists of threading_switch.cpp (switch_yield_backoff_exempt, from there, and
// switch_thread_priorities_until_read). Tested by tools/tests/name_prefixes_test.cpp.
#pragma once

#include <cstring>
#include <string>
#include <vector>

namespace rex::thread {

// "PREFIX,PREFIX": the blanks around each trimmed, empty ones left out.
inline void ParsePrefixes(const std::string& list, std::vector<std::string>& out) {
  size_t at = 0;
  while (at < list.size()) {
    size_t end = list.find(',', at);
    if (end == std::string::npos) end = list.size();
    size_t a = at, b = end;
    while (a < b && list[a] == ' ') ++a;
    while (b > a && list[b - 1] == ' ') --b;
    if (b > a) out.push_back(list.substr(a, b - a));
    at = end + 1;
  }
}

// As switch_thread_priorities' entries: a prefix, or anywhere in the name when it starts with '@' (a thread without a name of its own
// is "XThread<id>@<start address>").
inline bool NameMatches(const char* name, const std::string& prefix) {
  if (!name || prefix.empty()) return false;
  return prefix[0] == '@' ? std::strstr(name, prefix.c_str()) != nullptr
                          : std::strncmp(name, prefix.c_str(), prefix.size()) == 0;
}

}  // namespace rex::thread
