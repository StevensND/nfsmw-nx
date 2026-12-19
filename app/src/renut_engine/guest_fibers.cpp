// Port 526 (lp3-nx, 2026-11-24, its guest_fibers.cpp): renut_engine/guest_fibers.h. Hardened for the base: every key
// off by default and the game's addresses in keys; nothing fatal (anything it cannot handle leaves the switch to the
// game's own code, before any state changes); guest addresses checked before they are read; a context the game made
// again at the same address gets a new host fiber; a fiber is resumed only on its own guest thread.
#include "renut_engine/guest_fibers.h"

#include <chrono>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/thread/fiber.h>

#include "renut_engine/guest_fiber_rules.h"

REXCVAR_DEFINE_BOOL(guest_fibers_host, false, "Banjo/Enhancements",
                    "lp3-nx (port 526): a port's RENUT_GUEST_FIBER_SWITCH_HOOK (its game's own SwitchToFiber) gives "
                    "each guest fiber a host fiber, so recompiled code returns into the right frame after a switch. "
                    "Only for a game whose fibers the SDK's rexcrt fiber hooks cannot take (renut_engine/guest_fibers.h). "
                    "false: the game's own SwitchToFiber, as before. Read once")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_STRING(guest_fiber_start_stub, "", "Banjo/Enhancements",
                      "guest_fibers_host: the guest address (hex) of the start stub a new fiber's context points its lr "
                      "at, when that stub is inside another function's code (Lost Planet 3: 8330FE20). Empty: the "
                      "function at the lr runs. Read once")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_STRING(guest_fiber_start_call, "", "Banjo/Enhancements",
                      "guest_fibers_host: the function (hex) the start stub calls with r3 = r31, the fiber's function "
                      "(Lost Planet 3: 83300CF8). Read once")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(guest_fiber_stack_kb, 4096, "Banjo/Enhancements",
                     "guest_fibers_host: each host fiber's stack in KB (the recompiled calls of the fiber nest on it)")
    .range(256, 65536)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REX_EXTERN(__imp__KeSetCurrentStackPointers);

namespace renut::guest_fibers {
namespace {

// The XDK's layout (Lost Planet 3's SwitchToFiber, docs/ultimate-fixes.md row 526).
constexpr uint32_t kThreadOffsetInPcr = 256;  // *(r13 + 256): the thread object
constexpr uint32_t kThreadFiberOffset = 356;  // *(thread + 356): the current fiber context
constexpr uint32_t kContextR1 = 48, kContextLr = 28, kContextGprs = 152;  // r1, lr, r14-r31 (8 bytes each)
constexpr uint32_t kContextStack = 4;  // +4, +8, +12: KeSetCurrentStackPointers' r5-r7

inline uint32_t LoadU32(uint8_t *base, uint32_t ea) {
  uint32_t v;
  std::memcpy(&v, base + ea, 4);
  return __builtin_bswap32(v);
}
inline uint64_t LoadU64(uint8_t *base, uint32_t ea) {
  uint64_t v;
  std::memcpy(&v, base + ea, 8);
  return __builtin_bswap64(v);
}
inline void StoreU32(uint8_t *base, uint32_t ea, uint32_t v) {
  v = __builtin_bswap32(v);
  std::memcpy(base + ea, &v, 4);
}
inline void StoreU64(uint8_t *base, uint32_t ea, uint64_t v) {
  v = __builtin_bswap64(v);
  std::memcpy(base + ea, &v, 8);
}

struct GuestFiber {
  rex::thread::Fiber *host = nullptr;
  std::unique_ptr<PPCContext> saved;  // the thread's registers while this fiber is switched out
  uint64_t stored_r1 = 0;             // what the last switch out wrote at +48
  uint32_t thread = 0;                // the guest thread that runs it
  bool running = false;               // running now (its host fiber must not be destroyed)
  bool owned = false;                 // its host fiber was made here (a thread's own fiber is never destroyed)
};

struct StartInfo {
  PPCContext *ctx;
  uint8_t *base;
  uint32_t guest_ctx;
  uint32_t thread;
  PPCFunc *run;
  bool stub;  // run is the start stub's call: r3 = r31 first
};

std::mutex g_mutex;
std::unordered_map<uint32_t, std::unique_ptr<GuestFiber>> g_fibers;  // by guest context address
uint64_t g_switches = 0, g_made = 0, g_remade = 0, g_refused = 0;

uint32_t KeyAddress(const std::string &text) { return ParseGuestAddress(text); }

// The registers the target context holds and the kernel's stack pointers, as the tail of the XDK's SwitchToFiber.
void LoadGuestContext(PPCContext &ctx, uint8_t *base, uint32_t guest_ctx, uint32_t thread) {
  ctx.r3.u64 = LoadU64(base, guest_ctx + kContextR1);  // the new r1
  ctx.r4.u64 = thread;
  ctx.r5.u64 = LoadU32(base, guest_ctx + kContextStack);
  ctx.r6.u64 = LoadU32(base, guest_ctx + kContextStack + 4);
  ctx.r7.u64 = LoadU32(base, guest_ctx + kContextStack + 8);
  __imp__KeSetCurrentStackPointers(ctx, base);
}

void FiberStart(void *param) {
  std::unique_ptr<StartInfo> info(static_cast<StartInfo *>(param));
  PPCContext &ctx = *info->ctx;
  uint8_t *base = info->base;
  const uint32_t gc = info->guest_ctx;
  uint64_t *const gprs[] = {&ctx.r14.u64, &ctx.r15.u64, &ctx.r16.u64, &ctx.r17.u64, &ctx.r18.u64, &ctx.r19.u64,
                            &ctx.r20.u64, &ctx.r21.u64, &ctx.r22.u64, &ctx.r23.u64, &ctx.r24.u64, &ctx.r25.u64,
                            &ctx.r26.u64, &ctx.r27.u64, &ctx.r28.u64, &ctx.r29.u64, &ctx.r30.u64, &ctx.r31.u64};
  for (int i = 0; i < 18; ++i)
    *gprs[i] = LoadU64(base, gc + kContextGprs + 8 * uint32_t(i));
  LoadGuestContext(ctx, base, gc, info->thread);
  REXLOG_INFO("[fiber] new fiber: guest context {:08X} on thread {:08X}, r1 {:08X}{}", gc, info->thread, ctx.r1.u32,
              info->stub ? " (through the start stub)" : "");
  if (info->stub)
    ctx.r3.u64 = ctx.r31.u64;  // the stub's `mr r3,r31`: recompiled code keeps r31 in a local the stub cannot see
  rex::ppc::CallGuest(info->run, ctx, base);
  // A fiber's function never returns on the console (it switches away or exits the thread).
  REXLOG_ERROR("[fiber] the function of fiber {:08X} returned: nothing to return to; this host fiber waits", gc);
  for (;;)
    std::this_thread::sleep_for(std::chrono::seconds(1));
}

}  // namespace

bool On() {
  static const bool on = REXCVAR_GET(guest_fibers_host);
  return on;
}

bool Switch(PPCContext &ctx, uint8_t *base) {
  if (!On() || !base)
    return false;
  static const uint32_t stub = KeyAddress(REXCVAR_GET(guest_fiber_start_stub));
  static const uint32_t stub_call = KeyAddress(REXCVAR_GET(guest_fiber_start_call));
  static const size_t stack_bytes = size_t(REXCVAR_GET(guest_fiber_stack_kb)) << 10;
  const uint32_t pcr = ctx.r13.u32;
  if (!PlausibleGuestAddress(pcr))
    return false;
  const uint32_t thread = LoadU32(base, pcr + kThreadOffsetInPcr);
  if (!PlausibleGuestAddress(thread))
    return false;
  const uint32_t cur = LoadU32(base, thread + kThreadFiberOffset);
  const uint32_t target = ctx.r3.u32;
  if (!PlausibleGuestAddress(cur) || !PlausibleGuestAddress(target)) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (++g_refused <= 8)
      REXLOG_WARN("[fiber] switch {:08X} -> {:08X} on thread {:08X}: not a context address; the game's own code", cur,
                  target, thread);
    return false;
  }
  if (target == cur)
    return true;  // the console saves and loads the same registers: nothing changes

  GuestFiber *from = nullptr;
  GuestFiber *to = nullptr;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    // Everything that can refuse comes first; nothing is changed until it all passed.
    std::unique_ptr<GuestFiber> fresh_to;
    GuestFiber *known = nullptr;
    if (auto it = g_fibers.find(target); it != g_fibers.end())
      known = it->second.get();
    const bool remade = known && !known->running && known->owned &&
                        ContextRemade(true, known->stored_r1, LoadU64(base, target + kContextR1));
    if (known && !remade) {
      if (known->running || known->thread != thread) {
        if (++g_refused <= 8)
          REXLOG_WARN("[fiber] switch to {:08X}: {}; the game's own code", target,
                      known->running ? "it is running" : "it belongs to another guest thread");
        return false;
      }
    } else {
      uint32_t run_at = 0;
      const bool through_stub = ChooseStart(LoadU32(base, target + kContextLr), stub, stub_call, &run_at);
      PPCFunc *run = run_at ? rex::runtime::ResolveIndirectFunction(run_at) : nullptr;
      if (!run) {
        if (++g_refused <= 8)
          REXLOG_WARN("[fiber] new fiber {:08X}: no function at {:08X} (lr {:08X}; guest_fiber_start_stub / _call); the "
                      "game's own code",
                      target, run_at, LoadU32(base, target + kContextLr));
        return false;
      }
      if (!rex::thread::Fiber::Current() && !rex::thread::Fiber::ConvertCurrentThread())
        return false;
      fresh_to = std::make_unique<GuestFiber>();
      fresh_to->thread = thread;
      fresh_to->owned = true;
      auto *info = new StartInfo{&ctx, base, target, thread, run, through_stub};
      fresh_to->host = rex::thread::Fiber::Create(stack_bytes, FiberStart, info);
      if (!fresh_to->host) {
        delete info;
        if (++g_refused <= 8)
          REXLOG_WARN("[fiber] new fiber {:08X}: no host fiber ({} KB stack); the game's own code", target,
                      stack_bytes >> 10);
        return false;
      }
    }
    if (!rex::thread::Fiber::Current())  // the thread's own context, at its first switch out
      rex::thread::Fiber::ConvertCurrentThread();
    auto &f = g_fibers[cur];
    if (!f) {
      f = std::make_unique<GuestFiber>();
      f->thread = thread;
    }
    from = f.get();
    from->host = rex::thread::Fiber::Current();
    from->running = false;
    from->stored_r1 = ctx.r1.u64;
    StoreU64(base, cur + kContextR1, ctx.r1.u64);  // `std r1,48(r5)`: the half of the capture the switch back reads
    if (!from->saved)
      from->saved = std::make_unique<PPCContext>();
    std::memcpy(static_cast<void *>(from->saved.get()), static_cast<const void *>(&ctx), sizeof(PPCContext));
    if (fresh_to) {
      // Found again by key: g_fibers[cur] above may have rehashed the map (an iterator would be stale; the records
      // themselves do not move).
      std::unique_ptr<GuestFiber> &slot = g_fibers[target];
      if (remade && slot) {
        ++g_remade;
        REXLOG_INFO("[fiber] guest context {:08X} was made again: a new host fiber (the old one is dropped)", target);
        if (slot->owned && slot->host)
          slot->host->Destroy();  // made here, switched out, never resumed again
      }
      slot = std::move(fresh_to);
      ++g_made;
    }
    to = g_fibers[target].get();
    to->running = true;
    if (++g_switches <= 20 || (g_switches % 10000) == 0)
      REXLOG_INFO("[fiber] switch {}: {:08X} -> {:08X} on thread {:08X} ({} host fibers made, {} made again, {} left "
                  "to the game)",
                  g_switches, cur, target, thread, g_made, g_remade, g_refused);
  }

  StoreU32(base, thread + kThreadFiberOffset, target);  // `stw r3,356(r4)`
  rex::thread::Fiber::SwitchTo(to->host);

  // Back on this fiber: someone switched to 'cur'. Its registers as they were at the switch.
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    from->running = true;
  }
  std::memcpy(static_cast<void *>(&ctx), static_cast<const void *>(from->saved.get()), sizeof(PPCContext));
  LoadGuestContext(ctx, base, cur, thread);
  return true;
}

}  // namespace renut::guest_fibers
