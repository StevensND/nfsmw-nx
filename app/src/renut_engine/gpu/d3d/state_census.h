/**
 * @file    gpu/d3d/state_census.h
 * @brief   Port 1640 (speed round, 2026-12-27): how often the state calls and the look-ups by a shader's address take their short way:
 *          one 10 s line with blur_renut_diag_batch_census, in a build with the census (BANJO_SWITCH_DIAG_CENSUS, off by default:
 *          compiled away then, as the rest of it).
 */
#pragma once

#include <atomic>
#include <cstdint>
#include <string>

#include "renut_engine/gpu/host_batch.h"

namespace renut::gpu::state_census {

enum Count : uint32_t {
  kShaderRecord,    // FindShaderLocked answered by the record itself
  kShaderElsewhere, // by the tables
  kBindRecord,      // the last bind of a vertex shader from its record
  kBindTable,       // from the table of binds
  kReadsRecord,     // the entry of a Begin*Vertices draw's shader from its record
  kReadsTable,      // through the registry
  kCodeAsked,       // the code of a seldom call asked for ahead (code_ahead.h)
  kHeaderCalls,     // the setters' calls that read a header (header_seq.h), and those the list had not where it stood
  kHeaderLooked,
  kRefCalls,        // AddRef and Release the same way (port 1726)
  kRefLooked,
  kCountCount
};
inline std::atomic<uint64_t> g_count[kCountCount];

// (a load and a store: a lost count between two threads is no matter)
[[gnu::always_inline]] inline void Add(Count c) {
  if (host_batch::CensusOn()) [[unlikely]]
    g_count[c].store(g_count[c].load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
}
// The drawing thread's seldom calls by number (CodeSite).
inline std::atomic<uint64_t> g_site[16];
[[gnu::always_inline]] inline void AddSite(uint32_t site) {
  if (host_batch::CensusOn()) [[unlikely]]
    g_site[site & 15].store(g_site[site & 15].load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
}
std::string Report(double seconds);  // d3d/hooks/shader.cpp; empty with the census off; the counts start again

}  // namespace renut::gpu::state_census
