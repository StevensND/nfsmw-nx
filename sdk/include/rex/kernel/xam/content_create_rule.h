// Port 1763 (svr2007-nx, seaman-271, 2026-12-27): what XamContentCreate does before it looks for the package, and when its answers are
// written. Pure rules; tools/tests/content_create_rule_test.cpp.
#pragma once

#include <cstdint>

namespace rex::kernel::xam {

struct ContentCreateSteps {
  bool close_root;  // a package still open under this root is closed first
  bool set_aside;   // a package that exists is set aside and a new one made
};
// 'mode': the creation disposition (flags & 15: 1 CREATE_NEW, 2 CREATE_ALWAYS, 3 OPEN_EXISTING, 4 OPEN_ALWAYS, 5 TRUNCATE_EXISTING).
// 'reopen_root' is xam_content_reopen_root, 'always_keeps' xam_content_create_always_keeps; both false: as before the port.
constexpr ContentCreateSteps ContentCreateStepsFor(uint32_t mode, bool reopen_root, bool always_keeps) {
  switch (mode) {
    case 2:
      return {true, !always_keeps};
    case 5:
      return {true, true};
    default:
      return {reopen_root, false};
  }
}

// Whether the package is made or opened in the call itself, so that the disposition and the license mask are there when it returns
// (the overlapped completes later either way): port 1010's case ('outputs_now', an output on the caller's stack), or always.
constexpr bool ContentCreateInCall(bool outputs_now, bool output_on_stack, bool always) {
  return always || (outputs_now && output_on_stack);
}

}  // namespace rex::kernel::xam
