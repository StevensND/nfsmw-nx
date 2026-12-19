// Port 804 (tekken6-nx 24031519, 2026-12-12): a path that fails again and again is logged at its 1st, 2nd, 4th, 8th...
// failure only. Tekken 6's streaming thread looks for the utility drive (cache:\) about once a second for the whole session:
// three lines each time on the SD card, the log's own writes taking up to 12 ms of that thread.
#pragma once

#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>

namespace rex::filesystem {

// Hardening: at most kMaxKeys different paths are counted; past that a new path is always logged (never lost, and the table
// does not grow with a game that probes thousands of names).
class RepeatLogThrottle {
 public:
  static constexpr size_t kMaxKeys = 4096;

  // True when this failure of `key` is to be logged: the 1st, 2nd, 4th, 8th...
  bool Allow(std::string_view key) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = counts_.find(std::string(key));
    if (it == counts_.end()) {
      if (counts_.size() >= kMaxKeys) return true;
      it = counts_.emplace(std::string(key), 0u).first;
    }
    uint32_t& n = it->second;
    if (n != UINT32_MAX) ++n;
    return (n & (n - 1)) == 0;
  }

 private:
  std::mutex mutex_;
  std::unordered_map<std::string, uint32_t> counts_;
};

// vfs_log_throttle (virtual_file_system.cpp): true = log this failure of the path. Always true with the key off.
bool RepeatedFailureLogged(std::string_view path);

}  // namespace rex::filesystem
