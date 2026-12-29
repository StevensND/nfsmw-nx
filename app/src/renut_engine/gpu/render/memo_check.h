/**
 * @file    gpu/render/memo_check.h
 * @brief   Port 1439 (host code round, 2026-12-27; renut_memo_check, off): the kept answers of render/surfaces.cpp and
 *          render/textures.cpp (framebuffers, kept surfaces, their targets, resolve destinations, texture slots, samplers) against
 *          the whole look-ups they stand for, in the running game. A difference is logged once a kind, with the word DIFFERENCE
 *          in its line, and counted; the whole look-up's answer is the one used.
 *
 * With the key off nothing is done for it where an answer is kept: the entries are stored so that the usual test itself fails
 * while the key is on (their epoch or version with a bit no epoch has, kMemoMark; a texture slot's in another place), and the
 * ways taken then, out of line anyway, compare. All of it is under the renderer's lock.
 */
#pragma once

#include <cstdint>
#include <cstdio>

namespace renut::gpu {

enum MemoKind : uint32_t {
  kMemoFramebuffer,    // GetFramebufferLocked's
  kMemoSurface,        // GetHostSurfaceLocked's
  kMemoSurfaceKey,     // the target key kept with it
  kMemoTarget,         // FindTargetLocked's
  kMemoTargetList,     // the targets one after the other
  kMemoDepthFormats,   // the formats a depth view was bound as
  kMemoColorAliases,   // ColorAliasesLocked's
  kMemoTextureSlot,    // TextureSlot's and FindHostTextureLocked's
  kMemoSampler,        // SamplerSlotLocked's
  kMemoResolve,        // ResolveTarget's destination as asked
  kMemoPages,          // the two page tables' order (page_map.h)
  kMemoClearMeets,     // ClearMeetsLocked's (port 1621)
  kMemoKinds
};
constexpr const char *kMemoNames[kMemoKinds] = {"framebuffers", "surfaces",       "surface keys", "targets",
                                                "target list",  "depth formats",  "colour aliases", "texture slots",
                                                "samplers",     "resolve targets", "page tables", "clears' other targets"};

// Which uses are compared, and what came of it.
struct MemoCounts {
  uint32_t every = 0;  // each n-th use of a kind, its first one too; 0: none
  uint64_t uses[kMemoKinds] = {}, compared[kMemoKinds] = {}, wrong[kMemoKinds] = {};
  uint64_t all = 0, all_wrong = 0;

  bool Due(MemoKind kind) { return every && uses[kind]++ % every == 0; }
  // One comparison done. True: the kind's first that was not the same (logged).
  bool Note(MemoKind kind, bool same) {
    ++compared[kind];
    ++all;
    if (same)
      return false;
    ++all_wrong;
    return ++wrong[kind] == 1;
  }
  // After Note: whether the counts are reported now (at the first, at 1024 and each doubling, and each 262,144).
  bool ReportDue() const { return all == 1 || (all >= 1024 && ((all & (all - 1)) == 0 || (all & 0x3FFFFu) == 0)); }
};

// The two lines of the log; cut at 'size'.
constexpr size_t kMemoLine = 1024;  // (port 1621: a twelfth kind's largest counts passed 768)
[[gnu::cold]] inline void MemoDifferenceText(char *line, size_t size, MemoKind kind, uint64_t what, uint64_t kept,
                                             uint64_t looked_up) {
  using Ull = unsigned long long;
  std::snprintf(line, size, "[renut] memo check: DIFFERENCE in the %s, %llX: kept %llX, looked up %llX (used); logged once a kind "
                "(renut_memo_check)", kMemoNames[kind], Ull(what), Ull(kept), Ull(looked_up));
}
[[gnu::cold]] inline void MemoReportText(char *line, size_t size, const MemoCounts &c) {
  using Ull = unsigned long long;
  int at = std::snprintf(line, size, "[renut] memo check (renut_memo_check %u): %llu kept answers compared, %llu wrong", c.every,
                         Ull(c.all), Ull(c.all_wrong));
  for (uint32_t i = 0; i < kMemoKinds && at > 0 && size_t(at) < size; ++i)
    at += std::snprintf(line + at, size - size_t(at), "%s %s %llu/%llu", i ? "," : ":", kMemoNames[i], Ull(c.wrong[i]),
                        Ull(c.compared[i]));
}

constexpr uint64_t kMemoMark = uint64_t(1) << 63;  // (no epoch, version, target key or scale ratio has it)
constexpr uint64_t kMemoUnread = 1;                // the key has not been read
extern uint64_t g_memo_mark;                       // kMemoUnread, then 0 (off) or kMemoMark
uint64_t LatchMemoMark();                          // (surfaces.cpp, as the next two)
// What a kept entry's epoch, version or key is stored with: 0 with the key off.
[[gnu::always_inline]] inline uint64_t MemoMark() {
  const uint64_t mark = g_memo_mark;
  return mark != kMemoUnread ? mark : LatchMemoMark();
}
bool MemoCheckDue(MemoKind kind);
// The kept answer and the whole look-up's, for 'what' (an address or a key), counted; logged when they are the kind's first two
// that differ.
void MemoCompare(MemoKind kind, bool same, uint64_t what, uint64_t kept, uint64_t looked_up);
inline uint64_t MemoWord(const void *p) { return uint64_t(uintptr_t(p)); }

}  // namespace renut::gpu
