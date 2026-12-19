#pragma once
// Port 555 (watchdogs-nx's rehatched-sdk.patch, itsv1eds/watchdogs-nx at 8b9573a9, 2026-12-03): the code generator's
// faster scans and their switch. The gap-fill cleanup's two forms are gapfill_scan.h's (tested alone); the generated code
// of Beautiful Katamari is byte for byte the same with and without the faster forms (docs/ultimate-fixes.md, row 555).
#include <rex/codegen/function_graph.h>

#include <cstdlib>
#include <vector>

#include "gapfill_scan.h"

namespace rex::codegen::detail {

// REXGLUE_CODEGEN_PLAIN_SCANS=1 runs the generator's original scans (the pending-function sweep at each added function,
// the exhaustive gap-fill pairs, the caller's function looked up by address). Read once.
inline bool CodegenPlainScans() {
  static const bool plain = [] {
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"  // MSVC's CRT: getenv
#endif
    const char *v = std::getenv("REXGLUE_CODEGEN_PLAIN_SCANS");
#if defined(__clang__)
#pragma clang diagnostic pop
#endif
    return v && *v && *v != '0';
  }();
  return plain;
}

inline std::vector<uint32_t> FindAbsorbedGapFillsPlain(const FunctionGraph& graph) {
  return FindAbsorbedGapFillsPlainOf(graph, FunctionAuthority::GAP_FILL);
}
inline std::vector<uint32_t> FindAbsorbedGapFills(const FunctionGraph& graph) {
  return FindAbsorbedGapFillsOf(graph, FunctionAuthority::GAP_FILL);
}

}  // namespace rex::codegen::detail
