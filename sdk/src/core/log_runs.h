// Port 2048 (brazuca-nx, xsaja, 2026-12-28): which run a file in the logs folder belongs to, for log_keep_runs (logging.cpp).
// Pure: tools/tests/log_runs_test.cpp.
#pragma once

#include <charconv>
#include <string_view>

namespace rex::log_runs {

// "<app>_012.log" and the parts log_max_files' rotation makes of it, "<app>_012.1.log": 12. Any other name: 0 (runs count from 1).
inline int RunOf(std::string_view file, std::string_view app) {
  if (file.size() <= app.size() + 1 || !file.starts_with(app) || file[app.size()] != '_') return 0;
  const char* at = file.data() + app.size() + 1;
  const char* const end = file.data() + file.size();
  int run = 0;
  const auto [behind, error] = std::from_chars(at, end, run);
  if (error != std::errc() || *at == '-' || run <= 0) return 0;
  std::string_view rest(behind, size_t(end - behind));
  if (rest == ".log") return run;
  int part = 0;
  if (rest.size() < 6 || rest.front() != '.' || !rest.ends_with(".log")) return 0;
  rest = rest.substr(1, rest.size() - 5);
  const auto [stop, bad] = std::from_chars(rest.data(), rest.data() + rest.size(), part);
  return bad == std::errc() && stop == rest.data() + rest.size() && rest.front() != '-' ? run : 0;
}

// Whether a start that opens run 'next' deletes the log of 'run' when 'keep' runs stay, its own among them. 0 kept: none is deleted.
constexpr bool Old(int run, int next, int keep) { return keep > 0 && run > 0 && run <= next - keep; }

}  // namespace rex::log_runs
