// Port 1863 (2026-12-28): the cold half of cpu/cast_sites.h.
#include "cpu/cast_sites.h"

#include <atomic>
#include <cstring>
#include <mutex>
#include <unordered_map>

#ifndef RENUT_CAST_SITES_TEST  // (tools/tests/cast_sites_test.py has its own)
#include "cpu/banjo_enhancements.h"
#include <rex/cvar.h>
#include <rex/logging.h>
REXCVAR_DEFINE_BOOL(renut_cast_sites, true, "Banjo/Enhancements",
                    "A C++ dynamic_cast in the game's code gives the answer of the last one at that place when the object is of the same class. In-run A/B 1027. "
                    "false: the library's walk through the class's bases every time")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_cast_sites_verify, false, "Banjo/Diagnostics",
                    "The self-check of renut_cast_sites: nothing is left out, and each answer is compared with the one that would have been given")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
namespace {
int Mode() {
  if (!REXCVAR_GET(renut_cast_sites) || !banjo::EnhancementActive(banjo::EnhancementGroup::kCpu, true)) return 0;
  return REXCVAR_GET(renut_cast_sites_verify) ? 2 : 1;
}
}  // namespace
#define RENUT_CAST_LOG(...) REXLOG_INFO(__VA_ARGS__)
#define RENUT_CAST_WARN(...) REXLOG_WARN(__VA_ARGS__)
#endif

namespace renut::cast_sites {
namespace {

constexpr uint32_t kMostSites = 4096;
uint64_t *g_sites[kMostSites];  // the places that hold something (under g_lock)
uint32_t g_count = 0;
bool g_off = false;             // an A/B's off half
std::mutex g_lock;
std::unordered_map<const uint64_t *, uint64_t> g_said;  // the self-check's: what each place would hold
uint64_t g_learned = 0, g_checked = 0, g_differ = 0;

uint32_t Word(const uint8_t *base, uint32_t a) {
  uint32_t v;
  std::memcpy(&v, base + a, 4);
  return __builtin_bswap32(v);
}

// What may be kept for the pointer 'p' and its answer 'r': kNone when nothing may.
uint64_t Keep(const uint8_t *base, uint32_t p, uint64_t r, uint32_t first, uint32_t last) {
  const auto fixed = [&](uint32_t a) { return !(a & 3u) && a >= first && a < last && last - a >= 32u; };
  if (!p || r >> 32) return kNone;
  const uint32_t table = Word(base, p);
  if (!fixed(table - 4u)) return kNone;
  const uint32_t locator = Word(base, table - 4u);  // the class's "complete object locator": signature, offset, constructor displacement, type, hierarchy
  if (!fixed(locator) || Word(base, locator) || Word(base, locator + 8u)) return kNone;  // the third word: the step is in an object under construction
  const uint32_t hierarchy = Word(base, locator + 16u);
  if (!fixed(hierarchy) || (Word(base, hierarchy + 4u) & 2u)) return kNone;  // virtual bases: the step is in the object
  const uint32_t step = r ? uint32_t(r) - p : kNull;
  if (r && step == kNull) return kNone;
  return uint64_t(table) << 32 | step;
}

}  // namespace

void Learn(const uint8_t *base, uint64_t *site, uint32_t p, uint64_t r, uint32_t first, uint32_t last) {
  static const int mode = Mode();
  if (!mode) return;
  const uint64_t keep = Keep(base, p, r, first, last);
  if (keep == kNone) return;
  std::lock_guard lock(g_lock);
  if (mode == 2) {
    uint64_t &said = g_said.try_emplace(site, kNone).first->second;
    if (said >> 32 == keep >> 32) {
      ++g_checked;
      if (said != keep && ++g_differ <= 16)
        RENUT_CAST_WARN("[cast sites] DIFFERENCE: class {:08X}, object {:08X}: step {:08X}, the last one's was {:08X}", uint32_t(keep >> 32), p, uint32_t(keep), uint32_t(said));
    } else {
      ++g_learned;
    }
    said = keep;
    const uint64_t n = g_checked + g_learned;
    if ((n & (n - 1)) == 0 || (n & 0xFFFFFu) == 0)
      RENUT_CAST_LOG("[cast sites] self-check: {} casts at {} places, {} of the class before them ({:.2f} %), {} differ", n, g_said.size(), g_checked, 100.0 * double(g_checked) / double(n), g_differ);
    return;
  }
  if (g_off) return;
  if (__atomic_load_n(site, __ATOMIC_RELAXED) == kNone) {
    if (g_count == kMostSites) return;
    g_sites[g_count++] = site;
  }
  __atomic_store_n(site, keep, __ATOMIC_RELAXED);
  const uint64_t n = ++g_learned;
  if (n == 1 || (n >= 64 && (n & (n - 1)) == 0))
    RENUT_CAST_LOG("[cast sites] {} classes learned at {} places so far (renut_cast_sites)", n, g_count);
}

void Apply(bool on) {
  std::lock_guard lock(g_lock);
  g_off = !on;
  if (on) return;
  for (uint32_t i = 0; i < g_count; ++i) __atomic_store_n(g_sites[i], kNone, __ATOMIC_RELAXED);
  g_count = 0;
}

}  // namespace renut::cast_sites
