#pragma once
// Port 555 (watchdogs-nx's rehatched-sdk.patch, itsv1eds/watchdogs-nx at 8b9573a9, 2026-12-03): the absorbed gap-fill
// cleanup's two forms over any graph shaped like FunctionGraph (functions() a map of address -> node pointer; a node's
// base(), size(), authority(), containsAddress()), so they are tested alone (tools/tests/gapfill_scan_test.cpp).
//   Plain: the original relation, every pair: a GAP_FILL is dropped when another function contains its address and either
//   has a higher authority or is a GAP_FILL itself with a lower address.
//   Indexed: FunctionNode::containsAddress first checks [base, base + size), so only functions whose base is at or below
//   the address and whose end is above it can contain it: the bases sorted with their running maximum end give exactly
//   those, and containsAddress and the authority rule stay the decision.
#include <algorithm>
#include <cstdint>
#include <vector>

namespace rex::codegen::detail {

template <class Graph, class Authority>
std::vector<uint32_t> FindAbsorbedGapFillsPlainOf(const Graph& graph, Authority gap_fill) {
  std::vector<uint32_t> removed;
  for (const auto& [addr, node] : graph.functions()) {
    if (node->authority() != gap_fill)
      continue;
    for (const auto& [other_addr, other] : graph.functions()) {
      if (other_addr == addr || !other->containsAddress(addr))
        continue;
      if (other->authority() != gap_fill || other_addr < addr) {
        removed.push_back(addr);
        break;
      }
    }
  }
  return removed;
}

template <class Graph, class Authority>
std::vector<uint32_t> FindAbsorbedGapFillsOf(const Graph& graph, Authority gap_fill) {
  using NodePtr = decltype(&*graph.functions().begin()->second);
  std::vector<NodePtr> sorted;
  sorted.reserve(graph.functions().size());
  for (const auto& [base, node] : graph.functions())
    sorted.push_back(&*node);
  std::sort(sorted.begin(), sorted.end(), [](const auto* a, const auto* b) { return a->base() < b->base(); });
  std::vector<uint32_t> prefix_end;  // the largest end (base + size, as containsAddress computes it) of sorted[0..i]
  prefix_end.reserve(sorted.size());
  uint32_t maximum = 0;
  for (const auto* node : sorted) {
    maximum = std::max(maximum, uint32_t(node->base() + node->size()));
    prefix_end.push_back(maximum);
  }
  std::vector<uint32_t> removed;
  for (const auto& [address, node] : graph.functions()) {
    if (node->authority() != gap_fill)
      continue;
    size_t i = size_t(std::upper_bound(sorted.begin(), sorted.end(), address,
                                       [](uint32_t a, const auto* other) { return a < other->base(); }) -
                      sorted.begin());
    while (i) {
      --i;
      if (prefix_end[i] <= address)
        break;  // nothing at or before i reaches the address
      const auto* other = sorted[i];
      if (other->base() == address || !other->containsAddress(address))
        continue;
      if (other->authority() != gap_fill || other->base() < address) {
        removed.push_back(address);
        break;
      }
    }
  }
  return removed;
}

}  // namespace rex::codegen::detail
