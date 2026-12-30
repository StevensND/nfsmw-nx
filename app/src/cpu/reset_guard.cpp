// Port 1288 (2026-12-27): the cold half of cpu/reset_guard.h (RENUT_RESET_GUARD).
#include "cpu/reset_guard.h"

#include <algorithm>
#include <memory>
#include <new>
#if !defined(__aarch64__)
#include <chrono>
#endif
#ifndef REX_RG_LOG
#include <rex/logging.h>
#define REX_RG_LOG(...) REXLOG_INFO(__VA_ARGS__)
#endif

namespace rex::reset_guard {
bool g_on = false;
bool g_list_front_seldom = true;
bool g_patience = true;
bool g_ask_own = true;
u32 g_ahead = 12;
u32 g_verify_every = 0;
u64 g_settle = 400;  // 20 us of the Switch's 19.2 MHz counter
alignas(64) u32 g_gen[0x20000] = {};
alignas(64) std::atomic<u8> g_lock{0};
alignas(64) constinit Posts g_posts{};
std::atomic<bool> g_helper{false};
u64 g_least_period = 38400, g_most_period = 1920000;  // 2 and 100 ms

#if !defined(__aarch64__)
u64 Ticks() noexcept { return u64(std::chrono::steady_clock::now().time_since_epoch().count()); }
#endif

void Wrong(Site& s, Plan& pl, u32 ea) noexcept {
  Count(s.wrong, 1);
  s.off.store(true, std::memory_order_relaxed);
  REX_RG_LOG("[reset guard] loop {:08X}: list {:08X}, an object at {:08X} was written and its page's card still stands: the loop runs as before from now on",
             s.at, pl.list, ea);
}

void Tell(const Site& s) noexcept {
  REX_RG_LOG("[reset guard] loop {:08X}: {} runs, {:.1f} % of {} objects looked at, {:.1f} % by the helper before, {} stores, {} lists made, {} not taken, verified {}, wrong {}", s.at,
             s.runs.load(), 100.0 * double(s.looked.load()) / double(s.objects.load() + 1), s.objects.load(), 100.0 * double(s.foreseen.load()) / double(s.objects.load() + 1),
             s.stored.load(), s.builds.load(), s.fallbacks.load(), s.verified.load(), s.wrong.load());
}

// Port 1852: the plan's pages armed and numbered, on the helper's thread. False: another thread has the lock. Nothing is waited for.
using s64 = int64_t;
static bool ArmAhead(u8* base, Plan& pl) noexcept {
  if (g_lock.exchange(1, std::memory_order_acquire)) return false;
  if (pl.state == 1 && pl.n && !pl.rest && pl.pages && pl.found) {
    const Views views(base);
    const auto Arm = [&](u32 p) {
      if (!views.Armed(p)) Cards(base, p).Arm(p);
      return g_gen[p];
    };
    for (u32 k = 0; k < pl.pages; ++k) {
      const Page& g = pl.page[k];
      Found& f = pl.found[k];
      const bool head = g.first != g.head;
      f.gen_front = head && g.p ? Arm(g.p - 1) : 0;
      f.gen = Arm(g.p);
      // (what the run's own looks have proved needs none: it will find the same)
      const bool same = f.gen == g.gen;
      f.head = !head || (same && g.looks_head == 2 && f.gen_front == g.gen_before) ? kNotSeen : 0;
      f.rest = g.head == g.end || (same && g.looks == 2) ? kNotSeen : 0;
    }
    std::atomic_thread_fence(std::memory_order_seq_cst);  // the bits are out before the time is taken
    pl.ahead.store(1, std::memory_order_relaxed);
  }
  g_lock.store(0, std::memory_order_release);
  return true;
}

// The helper's own list of what is to come (one thread: the trail's helper).
u64 AheadWork(u64 now) noexcept {
  struct Task {
    Plan* plan;
    u64 at;      // when it is due: to be armed, or to be looked at
    bool armed;
  };
  static Task task[Posts::kMost];
  static u32 tasks = 0;
  static u64 next = 0;   // the earliest of them
  if (!g_helper.load(std::memory_order_relaxed)) g_helper.store(true, std::memory_order_relaxed);
  u32 tail = g_posts.tail.load(std::memory_order_relaxed);
  const u32 head = g_posts.head.load(std::memory_order_acquire);
  if (tail == head && (!tasks || s64(next - now) > 0)) return tasks ? next - now : ~u64(0);
  for (; tail != head; ++tail) {
    const Posts::Post p = g_posts.post[tail % Posts::kMost];
    u32 i = 0;
    while (i < tasks && task[i].plan != p.plan) ++i;
    if (i < tasks) {
      if (!task[i].armed) task[i].at = p.due;    // (an armed one is looked at first: its due time is long past)
    } else if (tasks < Posts::kMost) {
      task[tasks++] = {p.plan, p.due, false};
    }
  }
  g_posts.tail.store(tail, std::memory_order_release);
  u8* const base = g_posts.base.load(std::memory_order_relaxed);
  // One step a call: the trail's own looks go on in between.
  u32 first = 0;
  for (u32 i = 1; i < tasks; ++i)
    if (s64(task[i].at - task[first].at) < 0) first = i;
  if (tasks && s64(now - task[first].at) >= 0) {
    Task& t = task[first];
    Plan& pl = *t.plan;
    bool done = false;
    if (t.armed) {
      pl.ahead.store(pl.foresee(base, pl) ? 2 : 0, std::memory_order_release);
      done = true;
    } else if (now - t.at > g_most_period) {
      done = true;                               // (the helper stood still meanwhile)
    } else if (!ArmAhead(base, pl)) {
      t.at = now + g_settle;                     // another thread is in there: later
    } else if (pl.ahead.load(std::memory_order_relaxed) == 1) {
      t.armed = true, t.at = Ticks() + g_settle;
    } else {
      done = true;
    }
    if (done) t = task[--tasks];
  }
  if (!tasks) return ~u64(0);
  next = task[0].at;
  for (u32 i = 1; i < tasks; ++i)
    if (s64(task[i].at - next) < 0) next = task[i].at;
  const u64 then = Ticks();
  return s64(next - then) > 0 ? next - then : 0;
}

// The list as it is now (under g_lock).
void Build(u8* base, Site& s, u32 at, u32 list, u32 n, const CellInfo* c, u32 cells, const u64* v, const u32* keep, u32 nkeep) noexcept {
  s.at = at;
  // A game that makes its lists anew all the time: no plans for it (each costs a sort).
  const u64 builds = Count(s.builds, 1);
  if (builds > 2 * kSlots + s.runs.load(std::memory_order_relaxed) / 16) return void(Count(s.fallbacks, 1));
  Plan* pl = nullptr;
  u32 slot = kSlots;
  for (u32 i = 0, h = (list * 0x9E3779B1u) >> 25; i < 8; ++i, h = (h + 1) & (kSlots - 1)) {
    Plan* const q = s.plan[h].load(std::memory_order_acquire);
    if (!q) {
      slot = h;
      break;
    }
    if (q->list == list) {
      pl = q;
      break;
    }
  }
  if (!pl && slot == kSlots) return void(Count(s.fallbacks, 1));
  if (pl && pl->ahead.load(std::memory_order_acquire) == 1) return;  // port 1852: the helper is reading its arrays: at the next run
  const bool fresh = !pl;
  if (fresh) pl = new (std::nothrow) Plan();
  if (!pl) return;
  if (pl->n != n || !pl->ptr) {
    std::free(pl->ptr);
    pl->ptr = static_cast<u32*>(std::malloc(size_t(n) * 8 + 64));
    pl->n = 0;
    if (!pl->ptr) {
      if (fresh) delete pl;
      else pl->state = 2;
      return;
    }
    pl->orig = pl->ptr + n + 8;  // eight entries more: Look prefetches that far
  }
  pl->ahead.store(0, std::memory_order_relaxed);
  pl->list = list, pl->n = n, pl->nkeep = u8(nkeep), pl->list_looks = 0, pl->state = 1, pl->runs64 = pl->looked64 = 0;
  std::copy_n(keep, nkeep, pl->keep);
  std::copy_n(v, cells, pl->val);
  std::memcpy(pl->orig, base + REX_RG_HOST(list), size_t(n) * 4);
  int lo = c[0].off, hi = c[0].off + c[0].size;
  for (u32 i = 1; i < cells; ++i) lo = std::min(lo, c[i].off), hi = std::max(hi, c[i].off + c[i].size);
  // In physical memory and on one page: by address. The rest behind them. (Port 1501: both orders of this function are of 64-bit numbers, one sort.)
  const std::unique_ptr<u64[]> key(new u64[n]);  // the physical address, then the guest's: of an object's lowest place, as everything below
  u32 others = 0;
  for (u32 i = 0; i < n; ++i) {
    const u32 a = __builtin_bswap32(pl->orig[i]) + u32(lo), b = a + u32(hi - lo) - 1;
    if (a >= 0xA0000000u && b >= a && (a >> 12) == (b >> 12)) key[i - others] = u64((PhysPage(a) << 12) | (a & 0xFFFu)) << 32 | a;
    else pl->ptr[others++] = a;
  }
  const u32 loose = n - others;
  std::sort(key.get(), key.get() + loose);
  pl->loose = loose;
  std::memmove(pl->ptr + loose, pl->ptr, size_t(others) * 4);
  for (u32 i = 0; i < loose; ++i) pl->ptr[i] = u32(key[i]);
  std::fill_n(pl->ptr + n, 8, pl->ptr[n - 1]);
  // The pages.
  u32 pages = 0;
  for (u32 i = 0; i < loose; ++i) pages += !i || key[i] >> 44 != key[i - 1] >> 44;
  const bool few = pages <= kMaxPages && size_t(pages) * 8 <= n;  // eight objects a page at least, or the cards are most of the work
  std::free(pl->page);
  pl->page = static_cast<Page*>(std::malloc(std::max(1u, few ? pages : 0u) * sizeof(Page)));
  std::free(pl->found);
  pl->found = static_cast<Found*>(std::malloc(std::max(1u, few ? pages : 0u) * sizeof(Found)));
  bool ok = few && pl->page != nullptr && pl->found != nullptr;
  Page* g = nullptr;
  for (u32 i = 0; ok && i < loose; ++i) {
    const u32 a = u32(key[i] >> 32), p = a >> 12;
    if (!g || g->p != p) {
      g = g ? g + 1 : pl->page;
      *g = {p, u16(i), u16(i), u16(i), 0, 0, g_gen[p] - 1, 0};  // (a number it never had: the first look)
    }
    g->end = u16(i + 1);
    if ((a & 0xFFFu) < kSpill) g->head = u16(i + 1);
  }
  // Places over each other (but for the same object twice), the list or the kept words: the order of the loop's stores counts. Its own again.
  bool uniform = true;  // every byte of every value the same: the order never counts between objects
  const u8 byte0 = u8(v[0]);
  for (u32 i = 0; i < cells; ++i)
    for (int k = 0; k < c[i].size; ++k) uniform &= u8(v[i] >> (8 * k)) == byte0;
  const auto Key = [](u32 ea) { return ea >= 0xA0000000u ? u64(0x100000000ull) | (((ea & 0x1FFFFFFFu) + (ea >= 0xE0000000u ? 0x1000u : 0u))) : ea >= 0x7F000000u && ea < 0x80000000u ? 0x100000000ull | (ea - 0x7F000000u) : u64(ea); };
  const u64 span = u64(hi - lo);
  ok &= span <= 4096;
  for (u32 i = 0; i < n; ++i) key[i] = Key(pl->ptr[i]);
  std::sort(key.get(), key.get() + n);
  if (!uniform)
    for (u32 i = 1; i < n; ++i) ok &= key[i] >= key[i - 1] + span || key[i] == key[i - 1];
  const auto Free = [&](u32 ea, u32 bytes) {  // no place in ea .. ea + bytes
    const u64 a = Key(ea), b = a + bytes;
    const u64* q = std::lower_bound(key.get(), key.get() + n, b);
    while (q != key.get()) {
      --q;
      if (*q + span > a) return false;
      if (*q + 8192 < a) break;
    }
    return true;
  };
  ok &= Free(list, 4 * n);
  for (u32 i = 0; i < nkeep; ++i) ok &= Free(keep[i], 4);
  pl->pages = ok ? pages : 0;
  if (!ok) pl->state = 2;
  if (fresh) {
    Plan* none = nullptr;
    if (!s.plan[slot].compare_exchange_strong(none, pl, std::memory_order_release, std::memory_order_relaxed)) {
      std::free(pl->ptr), std::free(pl->page), std::free(pl->found);
      delete pl;
    }
  }
}
}  // namespace rex::reset_guard
