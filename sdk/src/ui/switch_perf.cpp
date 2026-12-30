/**
 * @file        switch_perf.cpp
 * @brief       Performance measurement on the console, without a debugger
 *
 * The first boot that reached the title screen ran at 5-10 fps, with two cores at 97% and the
 * GPU at 99.7% according to the Horizon OC monitor. That does not tell what to optimize: it takes
 * knowing which thread spends the CPU and in which function. Horizon has no perf and no debugger
 * on a retail console, so it is measured from inside. Every 10 s a report is appended to
 * <NRO folder>/logs/rex/rex_profile.log:
 *
 *  - Game FPS: guest presents (IssueSwap).
 *  - Faults per second by type: each one costs an exception, or two with the resume through the
 *    kernel.
 *  - Exact CPU of each thread: the kernel keeps each thread's CPU time (svcGetInfo with
 *    InfoType_ThreadTickCount, 13.0.0+), with its priority, its preferred core and its core mask.
 *  - Where it is spent: sampling at 1 kHz. A high-priority thread pauses a busy thread
 *    (svcSetThreadActivity), reads its pc, its lr and its stack through the x29 chain
 *    (svcGetThreadContext3) and resumes it. The stacks also tell what a thread stopped in the
 *    kernel is waiting for. Addresses come out as image+0x...; they are translated with addr2line
 *    on the ELF.
 *
 * Threads: by wrapping libnx's threadCreate and threadClose (--wrap in rexglue_switch.cmake). Every
 * thread goes through there, pthread ones included, so Mesa's and the SDK's show up too. The name
 * comes from pthread_setname_np (switch_libc_supplement.c).
 *
 * libnx calls: also with --wrap, the calls that cost IPC or walk memory are counted, along with the
 * time the calling thread spends inside: fences (zero-timeout queries and waits), submission
 * kickoffs, new NvMaps (with and without CPU cache), GPU addresses and mappings, armDCacheClean, the
 * window queue and svcSleepThread. Every fence query is at least one ioctl even when the GPU has
 * already finished (see docs/platform-notes.md), so the count per second is needed before changing
 * anything.
 *
 * Careful with the pause: while a thread is paused nothing is done that could take a lock (no
 * malloc, no stdio): if the paused thread held it, this one would wait forever. Between pause and
 * resume there are only system calls. If pausing fails (for example because the SDK had already
 * suspended the thread) it is left alone: resuming it would break that suspension.
 *
 * It goes in the executable (rexglue_switch_startup): the SDK calls RexSwitchPerfCount from
 * libraries, and the wrappers have to be defined before libnx.a enters the link.
 */

#include <rex/cold_sort.h>  // port 1499
#include <rex/helper_rest.h>  // port 1733
#include <rex/sys_counters.h>  // game-code batch 4, idea 260
#include <rex/table_at_need.h>  // port 1921
#include <rex/perf/core_idle.h>  // port 1223
#include <rex/perf/report_interval.h>  // port 792
#include <algorithm>
#include <atomic>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>  // blur-nx (2026-11-16): strtol (switch_profile_stacks_ms)
#include <cstring>
#include <string>
#include <ctime>
#include <string_view>
#include <vector>

#include <switch.h>

#include "rex/ui/switch_apm.h"

// banjo-nx (2026-10-27): the system core (core/threading_switch.cpp; its header clashes with switch.h).
extern "C" int RexSwitchSystemCore(void);
extern "C" int RexSwitchApplyNamedPriority(unsigned handle, const char* name);  // blur-nx: switch_thread_priorities
extern "C" int RexSwitchSystemCoreMode(void);
extern "C" unsigned RexSwitchAppCoreMask(void);
extern "C" bool RexSwitchCoreIdleSample(int core, unsigned long long* idle_ticks, unsigned long long* at_ticks);
// nfsmw-nx (its SDK of 08/10, rebase 2026-12-03): a cpuid -2 thread off core 3 alone (core/threading_switch.cpp).
extern "C" void RexSwitchKeepThreadOffCore3(uint32_t handle);
#include "rex/ui/stream_core_rule.h"  // port 1249
#include "rex/ui/thread_blocks_rule.h"  // port 1261
#include "rex/ui/switch_saltynx.h"
#include "rex/ui/switch_sysclk.h"
extern "C" void RexSwitchSampleEveryCoreIdle(void);  // port 1223

extern "C" {
void _start(void);
/* rexglue log folder, ending in '/' (switch_crash_hooks.c). */
const char* RexSwitchLogDir(void);
/*
 * From the guest memory core (guest_memory_switch.cpp): how much backing is
 * committed and how much is mapped in total, counting the 360 mirrors.
 */
size_t RexGmCommittedBytes(void);
size_t RexGmMappedBytes(void);
/* 0 = untested, 1 = permissions (watched pages readable), 2 = unmapping. */
int RexGmProtectionMode(void);
Result __real_threadCreate(Thread* t, ThreadFunc entry, void* arg, void* stack_mem,
                           size_t stack_sz, int prio, int cpuid);
Result __real_threadClose(Thread* t);
Result __real_nvFenceWait(NvFence* f, s32 timeout_us);
Result __real_nvGpuChannelKickoff(NvGpuChannel* c);
Result __real_nvMapCreate(NvMap* m, void* cpu_addr, u32 size, u32 align, NvKind kind, bool is_cpu_cacheable);
void __real_nvMapClose(NvMap* m);  // port 1280
Result __real_nvAddressSpaceAllocFixed(NvAddressSpace* a, bool sparse, u64 size, iova_t iova);
Result __real_nvioctlNvhostAsGpu_MapBufferEx(u32 fd, u32 flags, u32 kind, u32 nvmap_handle, u32 page_size,
                                             u64 buffer_offset, u64 mapping_size, u64 input_offset, u64* offset);
void __real_armDCacheClean(void* addr, size_t size);
Result __real_nwindowQueueBuffer(NWindow* nw, s32 slot, const NvMultiFence* fence);
Result __real_nwindowDequeueBuffer(NWindow* nw, s32* out_slot, NvMultiFence* out_fence);  // port 145: async present
Result __real_bqDequeueBuffer(Binder* b, bool async, u32 width, u32 height, s32 format, u32 usage, s32* buf,
                              NvMultiFence* fence);
void __real_svcSleepThread(s64 nano);
Result __real_svcSetThreadCoreMask(Handle handle, s32 preferred_core, u32 affinity_mask);  // nfsmw-nx: the overlay gap
}

// banjo-nx (as futari-nx): declared here rather than through rex/cvar.h (this file is built without fmt's include path).
// Game-code batch 4, idea 260: rex/sys_counters.h.
namespace rex::syscount {
REX_IN_PROGRAM std::atomic<bool> g_switch_counting{true};
REX_IN_PROGRAM std::atomic<bool> g_frame_reports{true};  // port 1696
}  // namespace rex::syscount

namespace rex::cvar {
std::string GetFlagByName(std::string_view name);
}  // namespace rex::cvar

namespace {

constexpr size_t kMaxThreads = 160;
constexpr u64 kSampleIntervalNs = 1000000ULL;  // 1 ms
constexpr u64 kSecondNs = 1000000000ULL;      // tick for the console overlays

/* internal resolution published to the overlays. The game sets it when choosing the video mode. */
std::atomic<uint32_t> g_resolution{(1280u << 16) | 720u};
constexpr u64 kPassiveIntervalNs = 100000000ULL;  // 100 ms, without pausing threads
// Next to the rexglue logs (in <NRO folder>/logs/rex/) or directly in <NRO
// folder>/ (NFSMW-NX style).
std::string FindStackProfileFlag() {
  const std::string log_dir = RexSwitchLogDir();
  std::string nro_dir;
  constexpr const char kSuffix[] = "logs/rex/";
  if (log_dir.size() > sizeof(kSuffix) - 1 &&
      log_dir.compare(log_dir.size() - (sizeof(kSuffix) - 1),
                      sizeof(kSuffix) - 1, kSuffix) == 0) {
    nro_dir = log_dir.substr(0, log_dir.size() - (sizeof(kSuffix) - 1));
  }
  const std::string candidates[] = {
      log_dir + "perfil_pilas.flag",
      log_dir + "stacks_profile.flag",
      nro_dir.empty() ? std::string() : nro_dir + "perfil_pilas.flag",
      nro_dir.empty() ? std::string() : nro_dir + "stacks_profile.flag",
  };
  for (const std::string &path : candidates) {
    if (path.empty())
      continue;
    if (FILE *flag = std::fopen(path.c_str(), "r")) {
      std::fclose(flag);
      return path;
    }
  }
  return {};
}
std::atomic<bool> g_stacks_active{false};
constexpr u64 kReportSeconds = 10;
/*
 * Let the game start first. This only delays stack sampling and the first report, which read the
 * SD and pause threads. The console overlays (FPS and resolution) are published from second zero:
 * see the warm-up loop in ProfilerMain.
 */
constexpr u64 kStartDelayNs = 8000000000ULL;
constexpr size_t kMaxSamples = 1 << 15;
constexpr size_t kFrames = 10;
// 0-32 renderer/audio counters (see RexSwitchPerfAdd); 40-55 host-runtime overhead (include/rex/sys_counters.h).
constexpr unsigned kCounterCount = 64;
}  // namespace
extern "C" const char* RexAppBuildStamp(void);  // port 193: switch_crash_hooks.c (weak), app/src/build_stamp.cpp
extern "C" void RexReadCensusDump(FILE* f);  // kanelynch-nx: exception_handler_switch.cpp
extern "C" void RexSpecLoadReport(FILE* f);  // renut-ultimate: exception_handler_switch.cpp
extern "C" uint32_t g_rex_read_census;
extern "C" uint8_t* RexGmBase(void);            // ssasr-nx (loads batch M1): guest_memory_switch.cpp, the guest window
// nfsmw-nx (2026-12-08): the title's frames of the last finished second (weak: 0 or absent when it has none).
extern "C" __attribute__((weak)) unsigned RexTitleFramesLastSecond(void);
// nfsmw-nx (2026-12-08): the title's frames of the last second as of now (a moving window; weak, absent when none).
extern "C" __attribute__((weak)) unsigned RexTitleFramesSliding(void);
// nfsmw-nx (2026-12-09): the title's heavy core-3 thread, paused briefly for Status Monitor (weak; 0 when none).
extern "C" __attribute__((weak)) uint32_t RexSwitchCore3HeavyThread(void);
// nfsmw-nx (2026-12-20): the title's log line for the heavy thread leaving core 3 to a capture tool, and coming back.
extern "C" __attribute__((weak)) void RexSwitchStreamChanged(bool left, bool attached);
namespace {
// banjo-nx (2026-11-01, the public build; port 230): whether rex_profile.log is written (logging on, or stack
// sampling).
bool g_write_reports = true;
// port 459: RexSwitchPerfAdd's counting, g_write_reports once latched (rex/sys_counters.h's since idea 260)
std::atomic<bool>& g_perf_add_on = rex::syscount::g_switch_counting;

// In <NRO folder>/logs/rex/ (switch_crash_hooks.c computes it at startup).
std::string ReportPath() {
  return std::string(RexSwitchLogDir()) + "rex_profile.log";
}

// Port 1690 (host code round, 2026-12-27): alignas: the sleeps' counts, which the thread writes at every sleep, lie on a line that no other
// thread writes to.
struct alignas(64) Slot {
  std::atomic<u32> handle{0};
  char name[32]{};
  // Only the profiler thread touches these:
  u32 seen = 0;
  u64 last_ticks = 0;
  bool idle = false;  // (port 1928: this way round all first values are zero, and the 41 KB of slots are .bss, not bytes of the NRO)
  double cpu = 0.0;
  // sasrt-nx (2026-11-09; port 58, the guest threads' 16 MB host stacks: ~500 MB of heap in SASRT): the deepest the
  // sampled sp has been below the top of its stack mapping (svcQueryMemory of sp), since the slot's thread registered.
  std::atomic<u64> stack_deepest{0};
  // blur-nx (2026-11-13, M-44 of Blur's docs/cpu-moonshots-50-1113.md; the census of #34 in docs/cpu-near-exact-50-1113.md):
  // the thread's svcSleepThread calls by kind, written by the thread itself (its slot found once, a thread_local), read
  // by the report: yields (0, -1, -2), short sleeps (up to 1 ms) and the ticks spent inside them, longer sleeps.
  // Port 1690: the only count of them: the "libnx per second" line's sleeps are these summed over the slots. (zeros: svcSleepThread(0).)
  alignas(64) std::atomic<u64> sleeps{0};
  std::atomic<u64> sleep_ticks{0}, long_sleeps{0}, zeros{0}, yields{0};
  u64 last_yields = 0, last_sleeps = 0, last_sleep_ticks = 0, last_long = 0;  // the profiler thread's
  double yields_s = 0.0, sleeps_s = 0.0, sleep_ms = 0.0, long_s = 0.0;
};
Slot g_slots[kMaxThreads];
std::atomic<u64> g_stack_deepest_all{0};  // port 58: the deepest of any thread so far
// Exclusive core for the hottest guest thread (the game's main thread): -1 = off. See ApplyExclusiveCore.
std::atomic<int> g_exclusive_core{-1};
std::atomic<bool> g_light_core{false};
std::atomic<bool> g_core_render{false};

struct Sample {
  u64 pc;
  u64 lr;
  u64 frames[kFrames];  // return addresses along the x29 chain
  u16 slot;
  // ssasr-nx (2026-11-27, loads batch M1): with switch_profile_addresses, the access of the sampled instruction (kind 0:
  // not a load or store; size 0: a vector structure access, its size not worked out) and where it falls (AddrClass).
  u8 ea_kind;
  u8 ea_size;
  u8 ea_class;
  u64 tick;  // when it was taken (armGetSystemTick), to separate those from long frames
  u64 ea;
};

// ssasr-nx (2026-11-27, loads batch M1: L30, the mirror-window census, with L28's L1 sets, L48's heap placement and
// L78's line-crossing loads): the TLB test (banjo_tlb_test_s) put a scattered access to the 0xE0000000 view at +34 ns,
// against +1-4 ns in the others: that view maps the physical memory 0x1000 further on (xmemory.cpp's map_info, the
// 360's own layout), so its 2 MB chunks never line up with their backing and the kernel maps it with 4 KB pages. Which
// view the game thread's loads go to says whether that is worth anything. So each sample at a load or store decodes the
// instruction (A64's load/store class) and works out its address from the paused thread's registers.
bool g_addr_census = false;
enum : u8 { kAccNone = 0, kAccLoad = 1, kAccStore = 2, kAccPrefetch = 3 };
constexpr unsigned kAddrClasses = 12;
const char* const kAddrClassNames[kAddrClasses] = {
    "?",          "guest 0-1 MB (cards)", "guest 00-3F",     "guest 40-7F", "guest image 80-9F", "guest A0 (64 KB)",
    "guest C0 (16 MB)", "guest E0 (4 KB)", "window over 4 GB", "host stack",  "host module",       "host other"};

u64 CtxReg(const ThreadContext& c, unsigned n, bool sp31) {
  if (n < 29) return c.cpu_gprs[n].x;
  if (n == 29) return c.fp;
  if (n == 30) return c.lr;
  return sp31 ? c.sp : 0;
}

u64 SignExtend(u64 v, unsigned bits) {
  const u64 m = u64(1) << (bits - 1);
  v &= (u64(1) << bits) - 1;
  return (v ^ m) - m;
}

// The access of A64 instruction `i` at `pc` with the registers of `c`: its kind, address and size in bytes.
u8 DecodeAccess(u32 i, u64 pc, const ThreadContext& c, u64& ea, u8& size) {
  ea = 0;
  size = 0;
  if ((i & 0x0A000000u) != 0x08000000u) return kAccNone;  // op0 x1x0: loads and stores
  const u64 xn = CtxReg(c, (i >> 5) & 31, true);
  const bool v = (i >> 26) & 1;
  if ((i & 0x3F000000u) == 0x08000000u) {  // exclusive, acquire, release
    ea = xn;
    size = u8(1u << (i >> 30));
    if ((i >> 21) & 1) size = u8(size * 2);
    return ((i >> 22) & 1) ? kAccLoad : kAccStore;
  }
  if ((i & 0x3B000000u) == 0x18000000u) {  // literal
    ea = pc + (SignExtend((i >> 5) & 0x7FFFF, 19) << 2);
    const unsigned opc = i >> 30;
    if (!v && opc == 3) return kAccPrefetch;
    size = v ? u8(4u << opc) : u8(opc == 1 ? 8 : 4);
    return kAccLoad;
  }
  if ((i & 0xBE000000u) == 0x0C000000u) {  // vector structures (ld1/st1 and the rest), base only
    ea = xn;
    return ((i >> 22) & 1) ? kAccLoad : kAccStore;
  }
  if ((i & 0x38000000u) == 0x28000000u) {  // pairs
    const unsigned opc = i >> 30;
    const unsigned scale = v ? 2 + opc : (opc == 2 ? 3 : 2);
    const unsigned mode = (i >> 23) & 3;  // 0 offset (no allocate), 1 post-index, 2 offset, 3 pre-index
    ea = mode == 1 ? xn : xn + (SignExtend((i >> 15) & 0x7F, 7) << scale);
    size = u8(2u << scale);
    return ((i >> 22) & 1) ? kAccLoad : kAccStore;
  }
  if ((i & 0x38000000u) == 0x38000000u) {  // one register
    const unsigned sz = i >> 30, opc = (i >> 22) & 3;
    const unsigned scale = (v && (opc & 2)) ? 4 : sz;
    u8 kind;
    if (!v && sz == 3 && opc == 2) {
      kind = kAccPrefetch;
    } else if (v) {
      kind = (opc & 1) ? kAccLoad : kAccStore;
    } else {
      kind = opc == 0 ? kAccStore : kAccLoad;
    }
    if ((i >> 24) & 1) {  // unsigned scaled offset
      ea = xn + (u64((i >> 10) & 0xFFF) << scale);
    } else if (!((i >> 21) & 1)) {  // unscaled, post-index, unprivileged, pre-index
      ea = ((i >> 10) & 3) == 1 ? xn : xn + SignExtend((i >> 12) & 0x1FF, 9);
    } else if (((i >> 10) & 3) == 2) {  // register offset
      u64 m = CtxReg(c, (i >> 16) & 31, false);
      const unsigned option = (i >> 13) & 7;
      if (option == 2) {
        m = u32(m);
      } else if (option == 6) {
        m = u64(s64(s32(u32(m))));
      }
      ea = xn + (m << (((i >> 12) & 1) ? scale : 0));
    } else {
      return kAccNone;  // the v8.1 atomics: not on this CPU
    }
    size = u8(1u << scale);
    return kind;
  }
  return kAccNone;
}

// Where an address falls: a guest view (the window's 4 GB), past it, the thread's own stack, the executable, the rest.
u8 AddrClass(u64 ea, u64 sp, u64 gm, u64 image) {
  if (gm && ea >= gm && ea - gm < 0x100000000ull) {
    const u64 g = ea - gm;
    if (g < 0x100000) return 1;
    if (g < 0x40000000) return 2;
    if (g < 0x80000000) return 3;
    if (g < 0xA0000000) return 4;
    if (g < 0xC0000000) return 5;
    if (g < 0xE0000000) return 6;
    return 7;
  }
  if (gm && ea >= gm + 0x100000000ull && ea < gm + 0x130000000ull) return 8;
  if (ea + 0x10000 >= sp && ea < sp + 0x100000) return 9;
  if (ea >= image && ea < image + 0x10000000) return 10;
  return 11;
}

/*
 * Long frame windows. The renderer calls RexSwitchPerfHitch with the interval of every frame over
 * 45 ms; the report separates the samples taken inside those intervals and says what each thread was
 * doing right then (section "during the hitches"). Only works with stacks_profile.flag.
 */
constexpr size_t kMaxHitches = 256;
struct WindowHitch {
  u64 start;
  u64 end;
};
WindowHitch g_hitches[kMaxHitches];
std::atomic<u32> g_num_hitches{0};
rex::TableAtNeed<Sample, kMaxSamples> g_samples;  // port 1921: 3.75 MB, made when the stacks are sampled (ReportMain's start)
size_t g_sample_count = 0;

// blur-nx (2026-11-13, cycle 3, M-39's kind: Blur's docs/cpu-moonshots-50-1113.md): the counters in kCounterShards sets
// on lines of their own, a thread's set picked by its TLS slot (tpidrro_el0, one register read; libnx's slots are 0x200
// bytes apart). They were one array every thread added to: the kernel's REX_SYS_COUNT sites alone ~20,000 times a
// second in Blur's races (ObjectTable lookups 11,700, signals with nobody blocked 8,000), each add an exclusive
// load/store loop on a line other cores had just written. Two threads that share a set still count right (atomic
// adds); CounterRead sums the sets. The max counters (RexSwitchPerfMax, 23) are set 0's alone (nothing adds to them).
constexpr unsigned kCounterShards = 8;
struct alignas(64) CounterShard {
  std::atomic<u64> c[kCounterCount];
};
CounterShard g_counter_shards[kCounterShards];

inline std::atomic<u64>& CounterOf(unsigned id) {
  const uintptr_t tls = reinterpret_cast<uintptr_t>(armGetTls());
  return g_counter_shards[(tls >> 9) % kCounterShards].c[id];
}

u64 CounterRead(unsigned id) {
  u64 sum = 0;
  for (const CounterShard& shard : g_counter_shards) {
    sum += shard.c[id].load(std::memory_order_relaxed);
  }
  return sum;
}

/*
 * Wrapped libnx calls (see the file header): how many, how much time inside and, where it makes
 * sense, how many bytes. They are constant-initialized, so they are valid even if someone calls
 * before the constructors.
 */
enum : unsigned {
  kFenceQuery,     // nvFenceWait with wait 0
  kFenceWait,       // nvFenceWait with wait
  kKickoff,           // nvGpuChannelKickoff
  kNvMapCached,     // nvMapCreate with CPU cache
  kNvMapNoCache,     // nvMapCreate without CPU cache
  kReserveAddress,  // nvAddressSpaceAllocFixed
  kMappingGpu,          // nvioctlNvhostAsGpu_MapBufferEx
  kCacheClean,        // armDCacheClean
  kQueueBuffer,       // nwindowQueueBuffer
  kDequeueBuffer,     // bqDequeueBuffer
  kSleep0,            // svcSleepThread(0)
  kSleepYield,        // svcSleepThread(-1 o -2)
  kSleepShort,        // up to 1 ms
  kSleepLong,        // over 1 ms
  kCallsCount,
};
struct Calls {
  std::atomic<u64> n{0};
  std::atomic<u64> ticks{0};
  std::atomic<u64> bytes{0};
};
// blur-nx (2026-11-13, cycle 3, M-39's kind: Blur's docs/cpu-moonshots-50-1113.md): the counters in kCallShards sets, a
// thread's set picked by its TLS slot (tpidrro_el0, one register read; libnx's slots are 0x200 bytes apart), each set on
// lines of its own. They were one array every thread added to: svcSleepThread alone ~4,500 times a second from the job
// workers' yields (each add an exclusive load/store loop on a line the other cores had just written). Two threads that
// share a set still count right (the adds are atomic); the report sums the sets.
constexpr unsigned kCallShards = 8;
struct alignas(64) CallShard {
  Calls calls[kCallsCount];
};
CallShard g_call_shards[kCallShards];

inline Calls& CallsOf(unsigned id) {
  const uintptr_t tls = reinterpret_cast<uintptr_t>(armGetTls());
  return g_call_shards[(tls >> 9) % kCallShards].calls[id];
}

// blur-nx (2026-11-17, the Renut audit's #29): the wrapped libnx calls' counters (the "libnx per second" line), off
// with the title's switch_perf_count_calls = false (read by ProfilerMain after its warm-up; counted until then): a
// shipping config that reads no reports skips a clock read and two atomics per kick, mapping, cache clean and yield.
std::atomic<bool> g_count_calls{true};
// Port 1280: the NvMaps alive now, and the most there were.
std::atomic<u32> g_nvmaps_alive{0}, g_nvmaps_most{0};

inline void Note(unsigned id, u64 from, u64 bytes = 0) {
  if (!g_count_calls.load(std::memory_order_relaxed)) return;
  const u64 ticks = armGetSystemTick() - from;
  Calls& l = CallsOf(id);
  l.n.fetch_add(1, std::memory_order_relaxed);
  l.ticks.fetch_add(ticks, std::memory_order_relaxed);
  if (bytes) {
    l.bytes.fetch_add(bytes, std::memory_order_relaxed);
  }
}

/*
 * Automatic A/B tests. Each report (10 s) removes one part of the GPU work: those commands (draw or
 * dispatch) stop being recorded, but everything else stays the same, so the state does not break.
 * The image looks wrong while the mode lasts; that is expected. If with "nothing" it is just as
 * slow, the cost is not in the work but in something fixed (submissions, driver).
 */
struct Mode {
  u32 mask;
  const char* name;
};
constexpr Mode kModes[] = {
    {0, "normal"},
    {1, "no draws"},
    {2, "no transfers"},
    {4, "no resolves"},
    {8, "no texture loads"},
    {16, "no presentation effect"},
    {32, "no tile dispatch"},
    {63, "nothing"},
};
constexpr size_t kModeCount = sizeof(kModes) / sizeof(kModes[0]);

/*
 * A/B tests, started by hand
 *
 * They used to be enabled with this constant and rotate on their own from startup. That is no good:
 * the game takes a while to reach a race, and on the way it spent its time in modes with drawing
 * turned off. Once they were left on by mistake and the game did not even reach the title screen.
 *
 * Now the player starts the rotation with L+R+ZL from inside the race, which is the only place where
 * the measurement is useful. From then on it removes one part of the GPU work per report, goes once
 * through the eight modes and returns to "normal".
 *
 * How to read it. If with "nothing" the game is just as slow, the cost is not in the GPU work but
 * in something fixed: submissions, the driver, or the guest itself. If FPS shoots up, the mode where
 * it rises most points to the culprit.
 */
std::atomic<bool> g_ab_active{false};
std::atomic<u32> g_skip_mask{0};

extern "C" void RexSwitchPerfToggleAb(void) {
  const bool new_value = !g_ab_active.load(std::memory_order_relaxed);
  g_ab_active.store(new_value, std::memory_order_relaxed);
  if (!new_value) {
    g_skip_mask.store(0, std::memory_order_relaxed);
  }
}

/*
 * Horizon limits how much memory a process may map (LimitableResource_Memory). Our
 * guest memory model maps each chunk several times (the shadow and once per 360
 * view), so that limit is the real ceiling, not free memory. When it runs out,
 * even committing 4 KB fails with 2001-0103 (resource exhausted).
 */
void LimitOfMapping(u64* used_mb, u64* cap_mb, u64* process_mb, u64* total_mb) {
  *used_mb = *cap_mb = *process_mb = *total_mb = 0;
  u64 v = 0;
  if (R_SUCCEEDED(svcGetInfo(&v, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0))) {
    *process_mb = v >> 20;
  }
  if (R_SUCCEEDED(svcGetInfo(&v, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0))) {
    *total_mb = v >> 20;
  }
  Handle reslimit = INVALID_HANDLE;
  if (R_FAILED(svcGetInfo(&v, InfoType_ResourceLimit, CUR_PROCESS_HANDLE, 0))) {
    return;
  }
  reslimit = static_cast<Handle>(v);
  s64 actual = 0, cap = 0;
  if (R_SUCCEEDED(svcGetResourceLimitCurrentValue(&actual, reslimit, LimitableResource_Memory))) {
    *used_mb = static_cast<u64>(actual) >> 20;
  }
  if (R_SUCCEEDED(svcGetResourceLimitLimitValue(&cap, reslimit, LimitableResource_Memory))) {
    *cap_mb = static_cast<u64>(cap) >> 20;
  }
  svcCloseHandle(reslimit);
}

u64 g_base = 0, g_text_lo = 0, g_text_hi = 0;
Thread g_thread;

u64 YieldsOf(const Slot& s) {  // (0, -1 and -2 together, as the thread's line in the report has them)
  return s.zeros.load(std::memory_order_relaxed) + s.yields.load(std::memory_order_relaxed);
}

void Register(Handle h) {
  if (!h) {
    return;
  }
  for (auto& s : g_slots) {
    u32 expected = 0;
    if (s.handle.compare_exchange_strong(expected, h)) {
      s.name[0] = 0;
      s.stack_deepest.store(0, std::memory_order_relaxed);  // port 58
      s.last_yields = YieldsOf(s);  // blur-nx (M-44): a reused slot's counts go on
      s.last_sleeps = s.sleeps.load(std::memory_order_relaxed);
      s.last_sleep_ticks = s.sleep_ticks.load(std::memory_order_relaxed);
      s.last_long = s.long_sleeps.load(std::memory_order_relaxed);
      return;
    }
  }
}

void Unregister(Handle h) {
  if (!h) {
    return;
  }
  for (auto& s : g_slots) {
    u32 expected = h;
    if (s.handle.compare_exchange_strong(expected, 0)) {
      return;
    }
  }
}

bool InText(u64 addr) { return addr >= g_text_lo && addr < g_text_hi; }

void PrintAddr(FILE* f, u64 addr) {
  if (InText(addr)) {
    std::fprintf(f, "image+0x%" PRIx64, addr - g_base);
  } else {
    std::fprintf(f, "0x%016" PRIx64, addr);
  }
}

/*
 * Is the pc right after a system call? Then the thread is waiting in the kernel,
 * not using CPU.
 */
bool AfterSvc(u64 pc) {
  if (!InText(pc) || pc < g_text_lo + 4) {
    return false;
  }
  // A thread blocked in the kernel reports either the svc itself or the instruction after it as its pc
  // (on this firmware the svc itself: every thread showed 0 % in the kernel with only the pc - 4 check).
  auto is_svc = [](u32 insn) { return (insn & 0xFFE0001Fu) == 0xD4000001u; };
  return is_svc(*reinterpret_cast<const u32*>(pc - 4)) ||
         (InText(pc + 4) && is_svc(*reinterpret_cast<const u32*>(pc)));
}

struct Count {
  u64 addr;
  u32 n;
};

std::vector<Count> Histogram(std::vector<u64>& addrs) {
  rex::ColdSort(addrs.begin(), addrs.end());
  std::vector<Count> out;
  for (u64 a : addrs) {
    if (out.empty() || out.back().addr != a) {
      out.push_back({a, 1});
    } else {
      ++out.back().n;
    }
  }
  rex::ColdSort(out.begin(), out.end(), [](const Count& x, const Count& y) { return x.n > y.n; });
  return out;
}

// renut-ultimate (with ssasr-nx's thread names): an unnamed guest thread, by either form of its name.
static bool GuestThreadName(const char* n) {
  // Port 748 (Project G.E.C.K.): the game's first thread too, "Main XThread (F...)", which the exclusive core is for and
  // whose name never matched.
  return std::strncmp(n, "XThread", 7) == 0 || std::strncmp(n, "XT@", 3) == 0 ||
         std::strncmp(n, "Main XThread", 12) == 0;
}

/*
 * Exclusive core (RexSwitchPerfExclusiveCore): once the hottest guest thread ("XThread...", the game's main
 * thread in gameplay) uses more than 60 % of a core, it is pinned to core K alone and every other registered
 * thread loses core K from its mask (threads pinned to K alone are left alone). Re-applied at every report
 * so that threads created later move off K too. Same work, different placement: the main thread no longer
 * shares its core with the ring thread and the C20 worker, which run at a higher priority (0x2C < 0x3B).
 */
void ApplyExclusiveCore(FILE* f, const std::vector<size_t>& order) {
  static u32 pinned = 0;
  const int k = g_exclusive_core.load(std::memory_order_relaxed);
  if (k < 0 || k > 2) return;
  const u64 bit = 1ull << k;
  if (!pinned) {
    for (size_t i : order) {
      const Slot& s = g_slots[i];
      if (!GuestThreadName(s.name)) continue;
      if (s.cpu < 60.0) break;
      if (R_SUCCEEDED(svcSetThreadCoreMask(s.handle.load(), k, bit))) {
        pinned = s.handle.load();
        std::fprintf(f, "-- exclusive core %d for \"%s\" (CPU %.1f%%)\n", k, s.name, s.cpu);
      }
      break;
    }
    if (!pinned) return;
  }
  // 20 + K: also raise the second-hottest guest thread (UE3's render thread, the main thread's critical
  // path since C45) above the ring thread and the C20 worker (0x2C), which preempted it on cores 0-1.
  static u32 raised = 0;
  if (g_core_render.load(std::memory_order_relaxed) && !raised) {
    for (size_t i : order) {
      const Slot& s = g_slots[i];
      if (s.handle.load() == pinned || !GuestThreadName(s.name)) continue;
      if (s.cpu < 35.0) break;
      if (R_SUCCEEDED(svcSetThreadPriority(s.handle.load(), 0x2B))) {
        raised = s.handle.load();
        std::fprintf(f, "-- priority 0x2B for \"%s\" (CPU %.1f%%)\n", s.name, s.cpu);
      }
      break;
    }
  }
  const bool light = g_light_core.load(std::memory_order_relaxed);
  for (size_t i = 0; i < kMaxThreads; ++i) {
    const u32 h = g_slots[i].handle.load();
    if (!h || h == pinned) continue;
    s32 preferred = -1;
    u64 mask = 0;
    if (R_FAILED(svcGetThreadCoreMask(&preferred, &mask, h))) continue;
    // Light guest threads (audio, streaming: under 35 % of a core) may use the main thread's spare time on K,
    // which leaves cores 0-1 to the ring and render threads. Same priority as the main thread (0x3B): they
    // only run on K while it waits.
    if (light && GuestThreadName(g_slots[i].name) && g_slots[i].cpu < 35.0) {
      if (mask == 0x6 || mask == 0x5 || mask == 0x3) svcSetThreadCoreMask(h, -3, mask | bit);
      continue;
    }
    if (!(mask & bit) || mask == bit) continue;
    const u64 new_entry = mask & ~bit;
    if (preferred == k || (preferred >= 0 && !(new_entry & (1ull << preferred)))) preferred = -1;
    svcSetThreadCoreMask(h, preferred, new_entry);
  }
}

// ssasr-nx (2026-11-27, loads batch M1): the address census's lines, one block per thread with 50 or more samples at a
// load or store in this window (samples sorted by slot; those waiting in the kernel left out).
void AddressCensus(FILE* f, const std::vector<Sample>& samples, const std::vector<size_t>& order) {
  const u64 gm = reinterpret_cast<u64>(RexGmBase());
  bool header = false;
  for (size_t i : order) {
    u32 running = 0, mem = 0, crossing = 0;
    u32 kinds[4]{}, cls[kAddrClasses]{};
    std::vector<u32> regions(256, 0);  // the guest's 16 MB regions
    std::vector<u32> sets(256, 0);     // L1 data sets: host virtual address bits 6-13 (32 KB, 2 ways, 64-byte lines)
    std::vector<u64> pages, blocks;
    std::vector<const Sample*> mems;  // loads batch M5: the busiest sets' lines
    for (const Sample& m : samples) {
      if (m.slot != i || AfterSvc(m.pc)) continue;
      ++running;
      if (!m.ea_kind) continue;
      ++mem;
      mems.push_back(&m);
      ++kinds[m.ea_kind & 3];
      ++cls[m.ea_class < kAddrClasses ? m.ea_class : 0];
      if (m.ea_size && (m.ea & 63) + m.ea_size > 64) ++crossing;
      if (m.ea_class >= 1 && m.ea_class <= 7) ++regions[u32((m.ea - gm) >> 24) & 255];
      ++sets[(m.ea >> 6) & 255];
      pages.push_back(m.ea >> 12);
      blocks.push_back(m.ea >> 21);
    }
    if (mem < 50) continue;
    if (!header) {
      std::fprintf(f, "\n== addresses at the sampled loads and stores (switch_profile_addresses) ==\n");
      header = true;
    }
    rex::ColdSort(pages.begin(), pages.end());
    rex::ColdSort(blocks.begin(), blocks.end());
    const size_t npages = size_t(std::unique(pages.begin(), pages.end()) - pages.begin());
    const size_t nblocks = size_t(std::unique(blocks.begin(), blocks.end()) - blocks.begin());
    const Slot& s = g_slots[i];
    std::fprintf(f,
                 "-- thread \"%s\": %u samples running, %u at a load or store (%u loads, %u stores, %u prefetches), %u "
                 "crossing a 64-byte line; %zu distinct 4 KB pages, %zu distinct 2 MB blocks\n",
                 s.name[0] ? s.name : "?", running, mem, kinds[kAccLoad], kinds[kAccStore], kinds[kAccPrefetch],
                 crossing, npages, nblocks);
    std::fprintf(f, "   where:");
    for (unsigned c = 1; c < kAddrClasses; ++c) {
      if (cls[c]) std::fprintf(f, " %s %.1f%% (%u);", kAddrClassNames[c], double(cls[c]) * 100.0 / double(mem), cls[c]);
    }
    if (cls[0]) std::fprintf(f, " ? %u;", cls[0]);
    std::fputc('\n', f);
    std::vector<std::pair<u32, u32>> top;
    for (u32 r = 0; r < 256; ++r) {
      if (regions[r]) top.push_back({regions[r], r});
    }
    rex::ColdSort(top.begin(), top.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::fprintf(f, "   guest 16 MB regions (%zu):", top.size());
    for (size_t k = 0; k < top.size() && k < 16; ++k) {
      std::fprintf(f, " %08X %.1f%%", top[k].second << 24, double(top[k].first) * 100.0 / double(mem));
    }
    std::fputc('\n', f);
    top.clear();
    for (u32 r = 0; r < 256; ++r) {
      if (sets[r]) top.push_back({sets[r], r});
    }
    rex::ColdSort(top.begin(), top.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::fprintf(f, "   L1 sets used %zu of 256; the most in one set:", top.size());
    for (size_t k = 0; k < top.size() && k < 8; ++k) {
      std::fprintf(f, " %u (set %02X)", top[k].first, top[k].second);
    }
    std::fputc('\n', f);
    // ssasr-nx (2026-11-27, loads batch M6): the executable's most sampled lines (its globals, tables, literal pools),
    // as image offsets for the map file: which of them are read-only data, the one place L26 found a TLB cost.
    {
      std::vector<std::pair<u64, u32>> lines;
      for (const Sample* m : mems) {
        if (m->ea_class != 10) continue;
        const u64 line = (m->ea - g_base) >> 6;
        auto it = std::find_if(lines.begin(), lines.end(), [line](const auto& p) { return p.first == line; });
        if (it != lines.end()) {
          ++it->second;
        } else if (lines.size() < 512) {
          lines.push_back({line, 1});
        }
      }
      rex::ColdSort(lines.begin(), lines.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
      std::fprintf(f, "   module lines (%zu):", lines.size());
      for (size_t k = 0; k < lines.size() && k < 16; ++k) {
        std::fprintf(f, " %u image+0x%" PRIx64 ";", lines[k].second, lines[k].first << 6);
      }
      std::fputc('\n', f);
    }
    // ssasr-nx (2026-11-27, loads batch L80): the rest (not guest memory, the thread's stack or the executable: the
    // host heap, PPCContext, the renderer's memory) by the kernel's region (svcQueryMemory, here in the report, not in
    // the sampler): its type, permissions and attributes, so a read of uncached or device-mapped memory (a GPU buffer
    // read back on the CPU: hundreds of ns a line) would show.
    {
      struct Region {
        u64 addr, size;
        u32 type, attr, perm, samples, loads;
      };
      std::vector<Region> regs;
      u32 rest = 0;
      for (const Sample* m : mems) {
        if (m->ea_class != 11) continue;
        ++rest;
        auto it = std::find_if(regs.begin(), regs.end(),
                               [m](const Region& r) { return m->ea >= r.addr && m->ea - r.addr < r.size; });
        if (it == regs.end()) {
          MemoryInfo mi{};
          u32 pi = 0;
          if (regs.size() >= 256 || R_FAILED(svcQueryMemory(&mi, &pi, m->ea)) || mi.size == 0) continue;
          regs.push_back({mi.addr, mi.size, mi.type, mi.attr, mi.perm, 0, 0});
          it = regs.end() - 1;
        }
        ++it->samples;
        if ((m->ea_kind & 3) == kAccLoad) ++it->loads;
      }
      rex::ColdSort(regs.begin(), regs.end(), [](const Region& a, const Region& b) { return a.samples > b.samples; });
      u32 uncached = 0, device = 0;
      for (const Region& r : regs) {
        if (r.attr & MemAttr_IsUncached) uncached += r.samples;
        if (r.attr & MemAttr_IsDeviceMapped) device += r.samples;
      }
      std::fprintf(f, "   the rest by region (%zu regions, %u samples; uncached %u, device-mapped %u):", regs.size(),
                   rest, uncached, device);
      for (size_t k = 0; k < regs.size() && k < 8; ++k) {
        const Region& r = regs[k];
        std::fprintf(f, " %u (%u loads) 0x%" PRIx64 "+%" PRIu64 " KB type %u attr %X perm %X;", r.samples, r.loads,
                     r.addr, r.size >> 10, r.type, r.attr, r.perm);
      }
      std::fputc('\n', f);
    }
    // ssasr-nx (2026-11-27, loads batch M5): the distinct lines of the three busiest sets, with their samples and
    // places (guest address, image+offset, stack, or the host address): one line many times is a hot line; three or
    // more, each often, in a 2-way set is a conflict.
    for (size_t k = 0; k < top.size() && k < 3; ++k) {
      std::vector<std::pair<u64, u32>> lines;  // (line address, samples)
      u8 line_class[16]{};
      for (const Sample* m : mems) {
        if (((m->ea >> 6) & 255) != top[k].second) continue;
        const u64 line = m->ea >> 6;
        auto it = std::find_if(lines.begin(), lines.end(), [line](const auto& p) { return p.first == line; });
        if (it != lines.end()) {
          ++it->second;
        } else if (lines.size() < 16) {
          line_class[lines.size()] = m->ea_class;
          lines.push_back({line, 1});
        }
      }
      std::fprintf(f, "   set %02X: %zu lines:", top[k].second, lines.size());
      for (size_t j = 0; j < lines.size() && j < 8; ++j) {
        const u64 a = lines[j].first << 6;
        const u8 c = line_class[j];
        if (c >= 1 && c <= 7) {
          std::fprintf(f, " %u guest %08X;", lines[j].second, u32(a - gm));
        } else if (c == 10) {
          std::fprintf(f, " %u image+0x%" PRIx64 ";", lines[j].second, a - g_base);
        } else {
          std::fprintf(f, " %u %s 0x%" PRIx64 ";", lines[j].second, c < kAddrClasses ? kAddrClassNames[c] : "?", a);
        }
      }
      std::fputc('\n', f);
    }
  }
}

// Port 792 (pgr3-nx's finding): the interval from the last read of the ticks and counters, not from the end of the
// last report (rex/perf/report_interval.h); the key switch_profile_exact_interval = false gives the old figure.
rex::perf::ReportInterval g_report_interval;
bool g_report_exact_interval = true;

void Report(u64 elapsed_ticks, u64 tick_freq, u64 counters_last[kCounterCount],
            const char* mode) {
  elapsed_ticks = g_report_interval.Take(elapsed_ticks, armGetSystemTick(), g_report_exact_interval);
  const double seconds = double(elapsed_ticks) / double(tick_freq);

  u64 counters_now[kCounterCount];
  for (unsigned i = 0; i < kCounterCount; ++i) {
    counters_now[i] = CounterRead(i);
  }

  // CPU of each thread over the interval, as % of one core.
  std::vector<size_t> order;
  for (size_t i = 0; i < kMaxThreads; ++i) {
    Slot& s = g_slots[i];
    const u32 h = s.handle.load();
    if (!h) {
      s.seen = 0;
      continue;
    }
    u64 ticks = 0;
    if (R_FAILED(svcGetInfo(&ticks, InfoType_ThreadTickCount, h, UINT64_MAX))) {
      continue;
    }
    if (s.seen != h) {  // new thread: no interval yet
      s.seen = h;
      s.last_ticks = ticks;
      s.idle = false;
      s.cpu = 0.0;
      continue;
    }
    s.cpu = double(ticks - s.last_ticks) * 100.0 / double(elapsed_ticks);
    s.last_ticks = ticks;
    {  // blur-nx (2026-11-13, M-44): the thread's sleeps and yields in the interval
      const double seconds = double(elapsed_ticks) / double(armGetSystemTickFreq());
      const u64 y = YieldsOf(s), n = s.sleeps.load(std::memory_order_relaxed);
      const u64 t = s.sleep_ticks.load(std::memory_order_relaxed), l = s.long_sleeps.load(std::memory_order_relaxed);
      s.yields_s = double(y - s.last_yields) / seconds;
      s.sleeps_s = double(n - s.last_sleeps) / seconds;
      s.sleep_ms = n != s.last_sleeps ? double(t - s.last_sleep_ticks) * 1000.0 / double(armGetSystemTickFreq()) /
                                            double(n - s.last_sleeps)
                                      : 0.0;
      s.long_s = double(l - s.last_long) / seconds;
      s.last_yields = y;
      s.last_sleeps = n;
      s.last_sleep_ticks = t;
      s.last_long = l;
    }
    /*
     * All threads are sampled, including those that use no CPU. In a hang caused by
     * a wait, the thread that matters is exactly that one: the stopped one.
     */
    s.idle = false;
    order.push_back(i);
  }
  rex::ColdSort(order.begin(), order.end(),
            [](size_t a, size_t b) { return g_slots[a].cpu > g_slots[b].cpu; });

  FILE* f = g_write_reports ? std::fopen(ReportPath().c_str(), "a") : nullptr;  // banjo-nx (port 230)
  if (!f) {
    g_sample_count = 0;
    return;
  }

  ApplyExclusiveCore(f, order);

  u64 lim_used = 0, lim_cap = 0, proc_used = 0, proc_total = 0;
  LimitOfMapping(&lim_used, &lim_cap, &proc_used, &proc_total);

  double total_cpu = 0.0;
  for (size_t i : order) {
    total_cpu += g_slots[i].cpu;
  }
  std::fprintf(f,
               "==== %.1f s | mode: %s | game %.1f fps | CPU total %.0f%% (400%% = 4 cores) | faults/s: "
               "emulated read %.0f, SDK handler %.0f, emulated retry %.0f, SEH %.0f, "
               "physical committed %.0f, views %.0f | guest %zu/%zu MB (backing/mapped) | "
               "mapping limit %llu/%llu MB, process %llu/%llu MB | "
               "samples %zu | watching: %s | samplers: %.0f new/s, %.0f stalls/s\n",
               seconds, mode, double(counters_now[0] - counters_last[0]) / seconds, total_cpu,
               double(counters_now[1] - counters_last[1]) / seconds,
               double(counters_now[2] - counters_last[2]) / seconds,
               double(counters_now[3] - counters_last[3]) / seconds,
               double(counters_now[4] - counters_last[4]) / seconds,
               double(counters_now[17] - counters_last[17]) / seconds,
               double(counters_now[18] - counters_last[18]) / seconds,
               RexGmCommittedBytes() >> 20, RexGmMappedBytes() >> 20,
               (u64)lim_used, (u64)lim_cap, (u64)proc_used, (u64)proc_total, g_sample_count,
                (RexGmProtectionMode() == 1   ? "permissions (readable pages)"
                 : RexGmProtectionMode() == 2 ? "unmapping (every read faults)"
                                              : "untested"),
                double(counters_now[20] - counters_last[20]) / seconds,
                double(counters_now[19] - counters_last[19]) / seconds);
  // Work the game sends to the GPU, per presented frame. One screen is
  RexSpecLoadReport(f);  // game-code ideas 174 to 177 (exception_handler_switch.cpp): the prefetch rules' guesses that fault
  RexReadCensusDump(f);  // kanelynch-nx (2026-12-05): switch_read_fault_census (exception_handler_switch.cpp)
  // 1280x720 = 921,600 pixels.
  const auto delta = [&](unsigned id) { return double(counters_now[id] - counters_last[id]); };
  const double frames = delta(0);
  // Mix clipping before conversion to 16 bits (21 samples above 1.0, 22 buffers with a peak of 0.98 or
  // more, 23 maximum peak of the interval in ten-thousandths) and the console mode, for the crackling
  // in handheld mode.
  const u64 audio_peak = g_counter_shards[0].c[23].exchange(0, std::memory_order_relaxed);  // a max: set 0's
  std::fprintf(f,
               "     audio: %.0f client blocks mixed, %.0f requests without data, "
               "%.0f silent gaps inside sound in the game's own blocks (%.0f blocks, up to 256 ms each), "
               "%.0f/%.0f audout buffers with non-zero PCM, %.0f saturated samples (above 1.0 before clipping), "
               "%.0f non-finite, %.0f buffers with a peak of 0.98 or more, maximum peak %.3f | audout played %.0f samples (%.0f Hz), "
               "%.0f wakes with every buffer released | console in %s mode\n",
               delta(24), delta(25), delta(34), delta(33), delta(26), delta(27), delta(21), delta(59), delta(22),
               double(audio_peak) / 10000.0, delta(57), delta(57) / seconds, delta(58),
               rex::ui::switch_saltynx::BaseMode(appletGetOperationMode() == AppletOperationMode_Console)
                   ? "docked"
                   : "handheld");
  // Reverse-NX state as is, without interpretation. A whole test session was wasted because its
  // overlay said "Docked" while "Controlled by system" was Yes, and in that case its mode does not
  // rule: it only mirrors the console's. This shows at a glance which of the two is happening.
  {
    const auto reverse = rex::ui::switch_saltynx::ReverseState();
    const bool real = appletGetOperationMode() == AppletOperationMode_Console;
    if (!reverse.has) {
      std::fprintf(f, "     Reverse-NX: no block (console %s, it rules)\n",
                   real ? "docked" : "in hand");
    } else {
      std::fprintf(f,
                   "     Reverse-NX: says %s, rules %s (Controlled by system %s), the game has asked: %s; "
                   "real console %s -> obeying %s\n",
                   reverse.in_base ? "docked" : "handheld", reverse.by_default ? "the console" : "Reverse-NX",
                   reverse.by_default ? "Yes" : "No", reverse.plugin_active ? "yes" : "no",
                   real ? "docked" : "in hand",
                   rex::ui::switch_saltynx::BaseMode(real) ? "docked" : "handheld");
    }
  }
  // Real console clocks (clkrst, 8.0.0+) and the cores the process may use. It tells whether the
  // session ran overclocked and with which CPU limit it was measured: performance tests run without
  // overclock.
  {
    static bool started = false;
    static bool has_clkrst = false;
    static u64 cores_mask = 0;
    if (!started) {
      started = true;
      if (R_FAILED(svcGetInfo(&cores_mask, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0))) {
        cores_mask = 0;
      }
    }
    u32 hz[3] = {0, 0, 0};
    if (R_SUCCEEDED(clkrstInitialize())) {
      static const PcvModuleId modules[3] = {PcvModuleId_CpuBus, PcvModuleId_GPU, PcvModuleId_EMC};
      has_clkrst = true;
      for (unsigned i = 0; i < 3; ++i) {
        static ClkrstSession session{};
        if (R_SUCCEEDED(clkrstOpenSession(&session, modules[i], 3))) {
          clkrstGetClockRate(&session, &hz[i]);
          clkrstCloseSession(&session);
        }
        else {
          has_clkrst = false;
          break;
        }
      }
      clkrstExit();
    }
    else has_clkrst = false;
    unsigned cores = 0;
    for (unsigned i = 0; i < 64; ++i) {
      cores += unsigned((cores_mask >> i) & 1);
    }
    // SoC and board temperature (ts service, sessions on [10.0.0+]). The system lowers clocks around
    // 70 degrees and Erista gets there before Mariko: without this, "it is slow" cannot be told apart
    // from "it is hot". On the OLED model the board sensor reads wrong, because it sits next to the
    // charging IC.
    static bool has_ts = false;
    static TsSession ts{};
    float degrees_soc = 0.0f, degrees_board = 0.0f;
    if (R_SUCCEEDED(tsInitialize())) {
      if (R_SUCCEEDED(tsOpenSession(&ts, TsDeviceCode_LocationExternal))) {
        tsSessionGetTemperature(&ts, &degrees_soc);
        tsSessionClose(&ts);
        if (R_SUCCEEDED(tsOpenSession(&ts, TsDeviceCode_LocationInternal))) {
          tsSessionGetTemperature(&ts, &degrees_board);
          tsSessionClose(&ts);
          has_ts = true;
        }
        else has_ts = false;
      }
      else has_ts = false;
      tsExit();  // the service too (tsInitialize counts its users): one was left open at each report
    }
    std::fprintf(f,
                 "     clocks: CPU %.1f MHz, GPU %.1f MHz, memory %.1f MHz%s | process cores %u "
                 "(mask 0x%llX) | SoC %.1f C, board %.1f C%s\n",
                 double(hz[0]) / 1.0e6, double(hz[1]) / 1.0e6, double(hz[2]) / 1.0e6,
                 has_clkrst ? "" : " (clkrst not available)", cores,
                 (unsigned long long)cores_mask, double(degrees_soc), double(degrees_board),
                 has_ts ? "" : " (ts not available)");
    // banjo-nx (2026-10-27): the system core (4-core mode, threading_switch.h): how much of it nobody used over the
    // interval (sampled by the audio output thread, which runs there), and the mode.
    const int system_core = RexSwitchSystemCore();
    if (system_core >= 0) {
      static unsigned long long last_idle = 0, last_at = 0;
      unsigned long long idle = 0, at = 0;
      if (RexSwitchCoreIdleSample(system_core, &idle, &at)) {
        if (last_at != 0 && at > last_at) {
          std::fprintf(f, "     system core %d: idle %.1f%% (banjo_system_core %d; game threads on 0x%X)\n",
                       system_core, 100.0 * double(idle - last_idle) / double(at - last_at),
                       RexSwitchSystemCoreMode(), RexSwitchAppCoreMask());
        }
        last_idle = idle;
        last_at = at;
      }
    }
    // Port 1223 (fh1-nx's idea): every core, read by this thread just before the report.
    {
      static rex::CoreIdle cores_idle[4];
      std::string line;
      for (int core = 0; core < 4; ++core) {
        unsigned long long idle = 0, at = 0;
        if (!RexSwitchCoreIdleSample(core, &idle, &at)) continue;
        const double share = cores_idle[core].Take(idle, at);
        if (share < 0.0) continue;
        char part[32];
        std::snprintf(part, sizeof(part), "%s%d: %.1f%%", line.empty() ? "" : ", ", core, share);
        line += part;
      }
      if (!line.empty()) std::fprintf(f, "     cores idle: %s\n", line.c_str());
    }
  }
  // libnx calls: per second, with the ms per second the calling threads spend inside.
  {
    static u64 last[kCallsCount][3];
    double n[kCallsCount], ms[kCallsCount], mb[kCallsCount];
    for (unsigned i = 0; i < kCallsCount; ++i) {
      u64 vn = 0, vt = 0, vb = 0;  // blur-nx (2026-11-13): the sets summed (CallShard)
      for (const CallShard& shard : g_call_shards) {
        vn += shard.calls[i].n.load(std::memory_order_relaxed);
        vt += shard.calls[i].ticks.load(std::memory_order_relaxed);
        vb += shard.calls[i].bytes.load(std::memory_order_relaxed);
      }
      // Port 1690: the sleeps are counted in the threads' slots (a slot keeps its counts when its thread ends), and in the sets for a
      // thread that has none. The time in them is printed for the short ones alone.
      if (i >= kSleep0 && i <= kSleepLong) {
        for (const Slot& s : g_slots) {
          vn += (i == kSleep0 ? s.zeros : i == kSleepYield ? s.yields : i == kSleepShort ? s.sleeps : s.long_sleeps)
                    .load(std::memory_order_relaxed);
          if (i == kSleepShort) vt += s.sleep_ticks.load(std::memory_order_relaxed);
        }
      }
      n[i] = double(vn - last[i][0]) / seconds;
      ms[i] = double(vt - last[i][1]) * 1000.0 / double(tick_freq) / seconds;
      mb[i] = double(vb - last[i][2]) / 1048576.0 / seconds;
      last[i][0] = vn;
      last[i][1] = vt;
      last[i][2] = vb;
    }
    std::fprintf(f,
                 "     libnx per second (calls and ms inside): fences queried %.0f (%.1f ms), waited %.0f "
                 "(%.1f ms) | kickoff %.0f (%.1f ms) | NvMap new %.1f cached (%.1f MB) and %.1f uncached "
                 "(%.1f MB), %.1f ms, %u alive (most %u) | GPU addresses %.1f (%.1f ms), mappings %.1f (%.1f MB, %.1f ms) | "
                 "armDCacheClean %.0f (%.1f MB, %.1f ms) | window queue %.1f (%.1f ms), dequeue buffer %.1f "
                 "(%.1f ms) | svcSleepThread: 0 %.0f, yield %.0f, up to 1 ms %.0f (%.1f ms), more %.0f\n",
                 n[kFenceQuery], ms[kFenceQuery], n[kFenceWait], ms[kFenceWait], n[kKickoff],
                 ms[kKickoff], n[kNvMapCached], mb[kNvMapCached], n[kNvMapNoCache], mb[kNvMapNoCache],
                 ms[kNvMapCached] + ms[kNvMapNoCache], g_nvmaps_alive.load(std::memory_order_relaxed),
                 g_nvmaps_most.load(std::memory_order_relaxed), n[kReserveAddress], ms[kReserveAddress],
                 n[kMappingGpu], mb[kMappingGpu], ms[kMappingGpu], n[kCacheClean], mb[kCacheClean], ms[kCacheClean],
                 n[kQueueBuffer], ms[kQueueBuffer], n[kDequeueBuffer], ms[kDequeueBuffer], n[kSleep0],
                 n[kSleepYield], n[kSleepShort], ms[kSleepShort], n[kSleepLong]);
  }
  // Host-runtime overhead (rex/sys_counters.h): wake-ups spent polling and lock stalls, per second.
  std::fprintf(f,
               "     system per second: alertable waits: %.0f poll-slice wakes, %.0f woken by APC hint | "
               "WaitMultiple: %.0f parked, %.0f woken by signal, %.0f safety re-polls, %.0f legacy 1 ms polls | "
               "timestamp timer ticks %.0f | UpdateGuestClock %.0f calls, %.0f contended | ObjectTable lookups "
               "%.0f, %.0f contended | VolumeChangeMask %.0f | vblank thread wakes %.0f | native audio DSP calls "
               "%.0f, %.0f mismatches | critical-section host waits %.0f | signals with nobody blocked (no wake "
               "syscall, thread_signal_skip_idle) %.0f | in the window (port 405): event releases taken by a thread "
               "that began waiting after them %.0f (thread_event_pulse_exact's case), PulseEvent %.0f, "
               "SignalObjectAndWait on an event %.0f | notifies with nobody waiting (no call, port 1698) %.0f per second\n",
               delta(40) / seconds, delta(41) / seconds, delta(42) / seconds, delta(43) / seconds,
               delta(44) / seconds, delta(45) / seconds, delta(46) / seconds, delta(47) / seconds,
               delta(48) / seconds, delta(49) / seconds, delta(50) / seconds, delta(51) / seconds,
               delta(52) / seconds, delta(53) / seconds, delta(54) / seconds, delta(55) / seconds,
               delta(56) / seconds, delta(60), delta(61), delta(62), delta(63) / seconds);
  if (frames > 0) {
    std::fprintf(f,
                 "     per frame: %.0f draws | scissor %.1f screens | %.1f submits | "
                 "%.1f resolves (%.2f screens) | transfers: %.1f calls, %.1f render "
                 "targets, %.1f draws | %.1f textures loaded | %.2f MB of shared "
                 "memory uploaded | pipelines created in the interval: %.0f\n",
                 delta(5) / frames, delta(6) / frames / 921600.0, delta(7) / frames,
                 delta(9) / frames, delta(10) / frames / 921600.0, delta(11) / frames,
                 delta(12) / frames, delta(13) / frames, delta(14) / frames,
                 delta(15) / frames / 1048576.0, delta(16));
    std::fprintf(f,
                 "     draws by surface width: 1600+ %.0f | 1280-1599 %.0f | "
                 "640-1279 %.0f | 256-639 %.0f | under 256 %.0f\n",
                 delta(28) / frames, delta(29) / frames, delta(30) / frames, delta(31) / frames,
                 delta(32) / frames);
  }

  for (unsigned i = 0; i < kCounterCount; ++i) {
    counters_last[i] = counters_now[i];
  }

  std::vector<Sample> samples(g_samples.Made(), g_samples.Made() + g_sample_count);  // (none made: 0 of them)
  g_sample_count = 0;
  rex::ColdSort(samples.begin(), samples.end(),
            [](const Sample& a, const Sample& b) { return a.slot < b.slot; });

  // What each thread was doing during the long frames of this interval.
  {
    const u32 nt = std::min<u32>(g_num_hitches.exchange(0), kMaxHitches);
    if (nt && !samples.empty()) {
      std::vector<WindowHitch> v(g_hitches, g_hitches + nt);
      rex::ColdSort(v.begin(), v.end(), [](const WindowHitch& a, const WindowHitch& b) { return a.start < b.start; });
      double ms_total = 0.0;
      for (const WindowHitch& w : v) {
        ms_total += double(w.end - w.start) * 1000.0 / double(tick_freq);
      }
      const auto inside = [&v](u64 t) {
        auto it = std::upper_bound(v.begin(), v.end(), t, [](u64 x, const WindowHitch& w) { return x < w.start; });
        return it != v.begin() && t <= (it - 1)->end;
      };
      std::fprintf(f, "\n== during the hitches: %u long frames (%.0f ms in total) ==\n", nt, ms_total);
      for (size_t i : order) {
        std::vector<u64> pcs;
        std::vector<const Sample*> all;
        size_t inside_svc = 0;
        for (const Sample& m : samples) {
          if (m.slot != i || !inside(m.tick)) {
            continue;
          }
          all.push_back(&m);
          if (AfterSvc(m.pc)) {
            ++inside_svc;
          } else {
            pcs.push_back(m.pc);
          }
        }
        if (all.size() < 5) {
          continue;
        }
        const Slot& s = g_slots[i];
        std::fprintf(f, "-- thread \"%s\": %zu samples during the hitches, %.0f%% waiting in the kernel\n",
                     s.name[0] ? s.name : "?", all.size(), double(inside_svc) * 100.0 / double(all.size()));
        const auto h = Histogram(pcs);
        for (size_t k = 0; k < h.size() && k < 25; ++k) {
          std::fprintf(f, "   %5.1f%%  pc ", double(h[k].n) * 100.0 / double(all.size()));
          PrintAddr(f, h[k].addr);
          std::fputc('\n', f);
        }
        rex::ColdSort(all.begin(), all.end(), [](const Sample* a, const Sample* b) {
          return std::memcmp(a->frames, b->frames, sizeof(a->frames)) < 0;
        });
        std::vector<std::pair<const Sample*, u32>> stack_groups;
        for (const Sample* m : all) {
          if (stack_groups.empty() || std::memcmp(stack_groups.back().first->frames, m->frames, sizeof(m->frames)) != 0) {
            stack_groups.push_back({m, 1});
          } else {
            ++stack_groups.back().second;
          }
        }
        rex::ColdSort(stack_groups.begin(), stack_groups.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
        for (size_t k = 0; k < stack_groups.size() && k < 10; ++k) {
          std::fprintf(f, "   %5.1f%%  stack", double(stack_groups[k].second) * 100.0 / double(all.size()));
          for (size_t j = 0; j < kFrames && stack_groups[k].first->frames[j]; ++j) {
            std::fputs(j == 0 ? " " : " <- ", f);
            PrintAddr(f, stack_groups[k].first->frames[j]);
          }
          std::fputc('\n', f);
        }
      }
    }
  }

  if (g_addr_census) AddressCensus(f, samples, order);  // ssasr-nx (loads batch M1)

  for (size_t i : order) {
    const Slot& s = g_slots[i];
    /*
     * Threads that use no CPU are listed too, with less detail: in a hang their
     * stacks are needed to know what they are waiting for.
     */
    const bool active = s.cpu >= 1.0;
    u64 tid = 0;
    svcGetThreadId(&tid, s.handle.load());
    // Horizon priority, preferred core and allowed cores: who can take the CPU from whom.
    s32 priority = -1;
    s32 preferred = -1;
    u64 mask = 0;
    svcGetThreadPriority(&priority, s.handle.load());
    svcGetThreadCoreMask(&preferred, &mask, s.handle.load());
    std::fprintf(f,
                 "\n-- thread %" PRIu64 " \"%s\": CPU %.1f%% | priority 0x%X, preferred core %d, "
                 "mask 0x%llX | stack %llu KB deepest sampled (all threads %llu KB) | per second: yields %.0f, "
                 "sleeps up to 1 ms %.0f (%.2f ms each), longer sleeps %.1f\n",
                 tid, s.name[0] ? s.name : "?", s.cpu, static_cast<unsigned>(priority),
                 static_cast<int>(preferred), static_cast<unsigned long long>(mask),
                 static_cast<unsigned long long>(s.stack_deepest.load(std::memory_order_relaxed) >> 10),
                 static_cast<unsigned long long>(g_stack_deepest_all.load(std::memory_order_relaxed) >> 10),
                 s.yields_s, s.sleeps_s, s.sleep_ms, s.long_s);

    auto lo = std::lower_bound(samples.begin(), samples.end(), i,
                               [](const Sample& a, size_t v) { return a.slot < v; });
    auto hi = std::upper_bound(samples.begin(), samples.end(), i,
                               [](size_t v, const Sample& a) { return v < a.slot; });
    const size_t n = size_t(hi - lo);
    if (n == 0) {
      std::fprintf(f, "   no samples\n");
      continue;
    }
    std::vector<u64> pcs, lrs;
    size_t in_svc = 0;
    for (auto it = lo; it != hi; ++it) {
      if (AfterSvc(it->pc)) {
        ++in_svc;
        continue;
      }
      pcs.push_back(it->pc);
      lrs.push_back(it->lr);
    }
    std::fprintf(f, "   %zu samples, %.0f%% waiting in the kernel\n", n,
                 double(in_svc) * 100.0 / double(n));
    const auto pc_hist = Histogram(pcs);
    const size_t busy = pcs.size();
    // banjo-nx (as futari-nx): every pc of an active thread with its raw count, so tools/switch_hot_functions.py can
    // add a function's addresses up into its self time (the top 80 split hot functions and dropped their tail).
    for (size_t k = 0; k < pc_hist.size() && k < (active ? 100000u : 3u); ++k) {
      std::fprintf(f, "   %5.1f%%  pc ", double(pc_hist[k].n) * 100.0 / double(busy));
      PrintAddr(f, pc_hist[k].addr);
      std::fprintf(f, " x%u\n", unsigned(pc_hist[k].n));
    }
    const auto lr_hist = Histogram(lrs);
    for (size_t k = 0; k < lr_hist.size() && k < (active ? 40u : 3u); ++k) {
      std::fprintf(f, "   %5.1f%%  lr ", double(lr_hist[k].n) * 100.0 / double(busy));
      PrintAddr(f, lr_hist[k].addr);
      std::fputc('\n', f);
    }
    // banjo-nx (2026-10-28): who calls the C library's copies (a leaf keeps its caller in lr): the samples whose pc is
    // in memcpy, memmove or memset (their first 0x800 bytes), by lr, as "lrleaf image+0x... xN" lines.
    if (active) {
      static const u64 kLeaf[3] = {reinterpret_cast<u64>(&std::memcpy), reinterpret_cast<u64>(&std::memmove),
                                   reinterpret_cast<u64>(&std::memset)};
      std::vector<u64> leaf_lrs;
      for (auto it = lo; it != hi; ++it) {
        for (const u64 start : kLeaf) {
          if (it->pc - start < 0x800) {
            leaf_lrs.push_back(it->lr);
            break;
          }
        }
      }
      const auto leaf_hist = Histogram(leaf_lrs);
      for (size_t k = 0; k < leaf_hist.size() && k < 30u; ++k) {
        std::fprintf(f, "   %5.1f%%  lrleaf ", double(leaf_hist[k].n) * 100.0 / double(busy));
        PrintAddr(f, leaf_hist[k].addr);
        std::fprintf(f, " x%u\n", unsigned(leaf_hist[k].n));
      }
    }

    // Full stacks, waits included: they say what the thread is waiting for.
    std::vector<const Sample*> by_stack;
    for (auto it = lo; it != hi; ++it) {
      by_stack.push_back(&*it);
    }
    rex::ColdSort(by_stack.begin(), by_stack.end(), [](const Sample* a, const Sample* b) {
      return std::memcmp(a->frames, b->frames, sizeof(a->frames)) < 0;
    });
    struct StackCount {
      const Sample* s;
      u32 n;
    };
    std::vector<StackCount> stacks;
    for (const Sample* s : by_stack) {
      if (stacks.empty() ||
          std::memcmp(stacks.back().s->frames, s->frames, sizeof(s->frames)) != 0) {
        stacks.push_back({s, 1});
      } else {
        ++stacks.back().n;
      }
    }
    rex::ColdSort(stacks.begin(), stacks.end(),
              [](const StackCount& a, const StackCount& b) { return a.n > b.n; });
    for (size_t k = 0; k < stacks.size() && k < (active ? 30u : 3u); ++k) {
      std::fprintf(f, "   %5.1f%%  stack", double(stacks[k].n) * 100.0 / double(n));
      for (size_t j = 0; j < kFrames && stacks[k].s->frames[j]; ++j) {
        std::fputs(j == 0 ? " " : " <- ", f);
        PrintAddr(f, stacks[k].s->frames[j]);
      }
      std::fputc('\n', f);
    }
    // Kernel waits (svc) grouped by their first callers only: full stacks of waits are scattered across many
    // distinct stacks and never reach the list above, so a contended lock had no visible owner.
    if (active && in_svc) {
      struct Wait {
        u64 frames[5];
        u32 n;
      };
      std::vector<Wait> waits;
      for (auto it = lo; it != hi; ++it) {
        if (!AfterSvc(it->pc)) continue;
        Wait e{};
        for (size_t j = 0; j < 5 && j < kFrames; ++j) e.frames[j] = it->frames[j];
        auto same = std::find_if(waits.begin(), waits.end(), [&](const Wait& o) {
          return std::memcmp(o.frames, e.frames, sizeof(e.frames)) == 0;
        });
        if (same == waits.end()) {
          e.n = 1;
          waits.push_back(e);
        } else {
          ++same->n;
        }
      }
      rex::ColdSort(waits.begin(), waits.end(), [](const Wait& a, const Wait& b) { return a.n > b.n; });
      for (size_t k = 0; k < waits.size() && k < 12; ++k) {
        std::fprintf(f, "   %5.1f%%  wait", double(waits[k].n) * 100.0 / double(n));
        for (size_t j = 0; j < 5 && waits[k].frames[j]; ++j) {
          std::fputs(j == 0 ? " " : " <- ", f);
          PrintAddr(f, waits[k].frames[j]);
        }
        std::fputc('\n', f);
      }
    }
  }
  std::fputc('\n', f);
  std::fclose(f);
}

/*
 * The one-second tick for the console overlays, separate from the profile loop.
 *
 * Two loops use it: the warm-up one (from second zero) and the normal one (from kStartDelayNs on).
 * When it lived only in the normal loop there was neither FPS nor resolution until 8 seconds had
 * passed: they appeared with the EA logo instead of with the first splash screen, which comes much
 * earlier.
 *
 * It is cheap: two counter reads and a few bytes in shared memory. Update also re-attaches the
 * block if it is missing, so the overlay can be opened at any time.
 */
struct TicOverlay {
  u64 tic = 0;
  u64 presented = 0;
  double media[10] = {};
  size_t pos = 0;
  unsigned last_title = 0;  // nfsmw-nx (2026-12-08): the title's last published second

  void Boot(u64 now) {
    tic = now;
    presented = CounterRead(0);
    // Publish what is known right away: the resolution is valid from the first instant (g_resolution
    // starts at 1280x720 and the game corrects it when choosing the video mode), so the overlay's RES
    // row can show up even before the first frame.
    const uint32_t res = g_resolution.load(std::memory_order_relaxed);
    rex::ui::switch_saltynx::Update(0.0, 0.0, res >> 16, res & 0xFFFF, presented);
  }

  // Once per second. `with_clocks` turns off the Reverse-NX and clock sysmodule part, which is better
  // left alone during warm-up.
  void Step(u64 now, u64 freq, bool with_clocks) {
    // nfsmw-nx (2026-12-08): the title's frames of the last second as of now (a window that moves with the game, the
    // user's choice), published at every pass of this loop (100 ms, or 1 ms while sampling stacks) when it changes;
    // the frames of the last finished second where the title has no moving count.
    if (RexTitleFramesSliding || RexTitleFramesLastSecond) {
      const unsigned title = RexTitleFramesSliding ? RexTitleFramesSliding() : RexTitleFramesLastSecond();
      if (title != 0 && title != last_title) {
        last_title = title;
        const uint32_t res = g_resolution.load(std::memory_order_relaxed);
        rex::ui::switch_saltynx::Update(double(title), double(title), res >> 16, res & 0xFFFF, CounterRead(0));
      }
    }
    if (now - tic < freq) {
      // nfsmw-nx (2026-12-29): not over a title's own count, published above: Slide sees the game's presents alone, and
      // with LSFG on the overlay said 30 for the 60 on the screen.
      if (!RexTitleFramesSliding && !RexTitleFramesLastSecond)
        rex::ui::switch_saltynx::Slide(now);  // port 1243: the presents of the last second, at every pass
      return;
    }
    const double seconds = double(now - tic) / double(freq);
    const u64 presented_now = CounterRead(0);
    double fps = seconds > 0.0 ? double(presented_now - presented) / seconds : 0.0;
    // nfsmw-nx (2026-12-08): the title's frames of the last finished second, the number its log writes, when it
    // counts them (0 until its first second closes, or no such count in the title).
    if (RexTitleFramesSliding || RexTitleFramesLastSecond) {
      if (const unsigned title = RexTitleFramesSliding ? RexTitleFramesSliding() : RexTitleFramesLastSecond())
        fps = double(title);
    }
    media[pos] = fps;
    pos = (pos + 1) % 10;
    double sum = 0.0;
    size_t how_many = 0;
    for (double v : media) {
      if (v > 0.0) {
        sum += v;
        ++how_many;
      }
    }
    const uint32_t res = g_resolution.load(std::memory_order_relaxed);
    rex::ui::switch_saltynx::Update(fps, how_many ? sum / double(how_many) : fps, res >> 16, res & 0xFFFF,
                                        presented_now);
    // Reverse-NX is also told that the game keeps asking for the mode (its overlay requires it to show
    // the controls) and, if the system rules, the real mode is mirrored.
    // And if requested, the clock sysmodule is asked for its docked clocks.
    if (with_clocks) {
      const bool docked_real = appletGetOperationMode() == AppletOperationMode_Console;
      const bool docked = rex::ui::switch_saltynx::BaseMode(docked_real);
      rex::ui::switch_sysclk::FollowMode(docked, docked_real);
    }
    /*
     * The memory clock is watched here too. It is outside the if above on purpose: the
     * system raises the EMC right after we request the GPU profile, that is, during
     * warm-up, which is when with_clocks is false. It is one clkrst read per second for
     * the first 20 and one every 30 after that; when we have not changed anything it
     * does not even do that.
     */
    RexSwitchApmWatch();
    presented = presented_now;
    tic = now;
  }
};

// sa2-nx, second CPU round (2026-10-12): what one access of FPCR costs on this CPU. The recompiled code switches the
// host's float flush mode with `msr fpcr`, and every choice between "a test in each conversion" and "a switch" (the
// generator's fp_moves_modeless, fp_mode_lookahead and fp_copy_pairs) hangs on that cost, which had never been
// measured on the A57. Four loops of the same shape, the best of five runs each: empty, a read, a write of the
// value already there, a write that toggles FZ (what a real switch does). Run once, for the report's header.
// renut-ultimate (2026-11-13, from sasrt-nx's handoff of 2026-11-13): also FPSR's read and clear, and one exclusive
// increment of a cache-resident word, relaxed (ldxr/stxr) and acquire/release (ldaxr/stlxr): what a guest lwarx/stwcx.
// pair costs in each form (sasrt-nx's A57, handheld: 17.6 and 26.4 ns).
struct FpcrCost {
  double read_ns, write_same_ns, write_toggle_ns;
  double fpsr_read_ns = 0, fpsr_clear_ns = 0;
  double llsc_relaxed_ns = 0, llsc_acqrel_ns = 0;
};
FpcrCost MeasureFpcrCost(u64 tick_freq) {
  constexpr int kCount = 200000;
  u64 saved;
  asm volatile("mrs %0, fpcr" : "=r"(saved));
  const auto loop = [&](int kind) {
    u64 best = ~u64(0);
    for (int run = 0; run < 5; ++run) {
      u64 v = saved;
      const u64 t0 = armGetSystemTick();
      for (int i = 0; i < kCount; ++i) {
        if (kind == 1) {
          asm volatile("mrs %0, fpcr" : "=r"(v));
        } else if (kind == 2) {
          asm volatile("msr fpcr, %0" : : "r"(v));
        } else if (kind == 3) {
          v ^= u64(1) << 24;  // FZ
          asm volatile("msr fpcr, %0" : : "r"(v));
        } else if (kind == 4) {
          asm volatile("mrs %0, fpsr" : "=r"(v));
        } else if (kind == 5) {
          asm volatile("msr fpsr, %0" : : "r"(u64(0)));
        } else if (kind == 6 || kind == 7) {  // an exclusive increment, as a guest lwarx/stwcx.
          static u32 word = 0;
          u32 t, fail;
          if (kind == 6)
            asm volatile("1: ldxr %w0, [%2]\n add %w0, %w0, #1\n stxr %w1, %w0, [%2]\n cbnz %w1, 1b"
                         : "=&r"(t), "=&r"(fail) : "r"(&word) : "memory");
          else
            asm volatile("1: ldaxr %w0, [%2]\n add %w0, %w0, #1\n stlxr %w1, %w0, [%2]\n cbnz %w1, 1b"
                         : "=&r"(t), "=&r"(fail) : "r"(&word) : "memory");
        } else {
          asm volatile("" : "+r"(v));
        }
      }
      const u64 t = armGetSystemTick() - t0;
      if (t < best) best = t;
      asm volatile("msr fpcr, %0" : : "r"(saved));
    }
    return double(best) * 1e9 / double(tick_freq) / double(kCount);
  };
  const double empty = loop(0);
  u64 fpsr_saved;
  asm volatile("mrs %0, fpsr" : "=r"(fpsr_saved));
  FpcrCost out{loop(1) - empty, loop(2) - empty, loop(3) - empty};
  out.fpsr_read_ns = loop(4) - empty;
  out.fpsr_clear_ns = loop(5) - empty;
  out.llsc_relaxed_ns = loop(6) - empty;
  out.llsc_acqrel_ns = loop(7) - empty;
  asm volatile("msr fpsr, %0" : : "r"(fpsr_saved));
  return out;
}

/*
 * nfsmw-nx (2026-12-09): the overlay on a thread of its own. It shared the profiler's loop, and every 10 s the report
 * drops that thread to 0x3B (the game's lowest priority) to write the SD: in a race, with the cores full, it waited
 * seconds for a turn and the Status Monitor number froze, then crawled. Here it stays at 0x2A and only sleeps 100 ms
 * between passes: a few bytes of shared memory, and once a second the clock sysmodule's mode (after the warm-up).
 */
Thread g_overlay_thread;

void OverlayMain(void*) {
  const u64 tick_freq = armGetSystemTickFreq();
  /*
   * The overlay first, without waiting for kStartDelayNs. Those 8 seconds are for stack sampling and
   * the first report (which read the SD and pause threads), not for this: publishing FPS and
   * resolution is a few bytes in shared memory, and it has to show already at the first splash screen.
   * During warm-up the tick keeps running every second, so attaching the block is also retried if
   * SaltyNX is slow.
   */
  TicOverlay overlay;
  const u64 start = armGetSystemTick();
  overlay.Boot(start);
  const u64 warmup = (kStartDelayNs / 1000000ULL) * tick_freq / 1000ULL;
  /*
   * nfsmw-nx (2026-12-09, the user's screenshots: Status Monitor's FPS and RAM rows frozen for seconds in races). The
   * overlay computes all its data on a thread of priority 0x3F, and an Ultrahand overlay only runs on core 3; the title's
   * heavy core-3 thread (NFSMW's preparer, 0x3B, 56-60 % of the core) left core 3 0.5 % idle, so that thread almost never
   * ran. Every fifth pass (500 ms) the heavy thread leaves core 3 for switch_overlay_core3_gap_ms (the title's cvar; 20
   * by default, 0 = never): it keeps running on cores 0-2 (mask 0x7) and core 3 goes idle long enough for a whole pass of
   * the overlay's thread, which blocks several times per pass (IPC, short sleeps) and needs the core after each. The
   * first form paused the heavy thread 4 ms every 200 ms: the number moved, but 15-40 s late (Heritage, 09/12).
   */
  u64 gap_ns = 20000000;
  bool gap_read = false;
  // nfsmw-nx (2026-12-20): a capture tool attached (Switch Frame Tap streams through a debug handle and works on core 3):
  // the title's heavy core-3 thread runs on cores 0-2 while it is, and goes back when it lets go. Looked at once a second
  // (one system call). The title's cvar switch_stream_free_core3: 1 automatic (default), 2 always, 0 never.
  bool streaming = false;
  u32 stream_thread = 0;
  s32 stream_pref = 3;
  u64 stream_mask = 0x8;
  int stream_mode = 1;
  for (unsigned pass = 1;; ++pass) {
    __real_svcSleepThread(kPassiveIntervalNs);
    const u64 now = armGetSystemTick();
    if (gap_read && pass % 10 == 0 && RexSwitchCore3HeavyThread) {
      u64 attached = 0;
      if (R_FAILED(svcGetInfo(&attached, InfoType_DebuggerAttached, INVALID_HANDLE, 0))) attached = 0;
      const bool want = stream_mode == 2 || (stream_mode == 1 && attached != 0);
      const u32 heavy = RexSwitchCore3HeavyThread();
      if (want && heavy && heavy != stream_thread) {
        if (R_SUCCEEDED(svcGetThreadCoreMask(&stream_pref, &stream_mask, heavy)) && (stream_mask & 0x8) &&
            R_SUCCEEDED(svcSetThreadCoreMask(heavy, -1, 0x7))) {
          stream_thread = heavy;
          if (RexSwitchStreamChanged) RexSwitchStreamChanged(true, attached != 0);
        }
      } else if (!want && stream_thread) {
        if (stream_thread == heavy) __real_svcSetThreadCoreMask(heavy, stream_pref, u32(stream_mask));
        stream_thread = 0;
        if (RexSwitchStreamChanged) RexSwitchStreamChanged(false, false);
      }
      streaming = stream_thread != 0;
    }
    overlay.Step(now, tick_freq, now - start >= warmup);
    if (pass % 100 == 0) rex::ui::switch_saltynx::DiagReport();  // every 10 s, to rex_stderr.log
    if (!gap_read && now - start >= warmup) {  // the cvars are applied by then
      gap_read = true;
      const std::string value = rex::cvar::GetFlagByName("switch_overlay_core3_gap_ms");
      if (!value.empty()) gap_ns = u64(std::strtol(value.c_str(), nullptr, 10)) * 1000000ULL;
      const std::string stream = rex::cvar::GetFlagByName("switch_stream_free_core3");
      if (!stream.empty()) stream_mode = int(std::strtol(stream.c_str(), nullptr, 10));
      std::fprintf(stderr, "[saltynx] core-3 gap for the overlay: %llu ms every 500 ms (the heavy thread on cores 0-2)\n",
                   (unsigned long long)(gap_ns / 1000000ULL));
    }
    if (gap_read && gap_ns && !streaming && pass % 5 == 0 && RexSwitchCore3HeavyThread) {
      const u32 heavy = RexSwitchCore3HeavyThread();
      // -1: no ideal core (the mask it had before it was pinned); then back to the core and mask it had (core 3 alone, or
      // all four with core 3 preferred: nfsmw_nucleo3_mascara), through the real call, which keeps core 3 in a wide mask.
      s32 pref = 3;
      u64 mask = 0x8;
      if (heavy && R_SUCCEEDED(svcGetThreadCoreMask(&pref, &mask, heavy)) &&
          R_SUCCEEDED(svcSetThreadCoreMask(heavy, -1, 0x7))) {
        __real_svcSleepThread(s64(gap_ns));
        __real_svcSetThreadCoreMask(heavy, pref, u32(mask));
      }
    }
  }
}

void ProfilerMain(void*) {
  const u64 tick_freq = armGetSystemTickFreq();

  // The overlay runs on its own thread (OverlayMain); this one only waits out the warm-up.
  const u64 start = armGetSystemTick();
  const u64 warmup = (kStartDelayNs / 1000000ULL) * tick_freq / 1000ULL;
  while (armGetSystemTick() - start < warmup) {
    __real_svcSleepThread(kPassiveIntervalNs);
  }

  // blur-nx (2026-11-17, audit #29): switch_perf_count_calls (the title's cvar; true when it has none).
  {
    const std::string value = rex::cvar::GetFlagByName("switch_perf_count_calls");
    if (value == "false" || value == "0") g_count_calls.store(false, std::memory_order_relaxed);
  }
  // Invasive sampling is only enabled explicitly, for diagnostics.
  // The normal mode keeps FPS, CPU and counters, without stopping the game.
  bool sample_stacks = false;
  const std::string flag_path = FindStackProfileFlag();  // asura-nx
  if (!flag_path.empty()) {
    sample_stacks = true;
  }
  // banjo-nx (as futari-nx): also from the config, so a profiling config works without copying the flag file to
  // the SD card (the title defines the cvar switch_profile_stacks).
  {
    const std::string value = rex::cvar::GetFlagByName("switch_profile_stacks");
    if (value == "true" || value == "1") sample_stacks = true;
  }
  const bool no_sample_memory = sample_stacks && !g_samples.Get();  // port 1921
  if (no_sample_memory) sample_stacks = false;
  g_stacks_active.store(sample_stacks, std::memory_order_relaxed);  // asura-nx (RexSwitchPerfStacksActive)
  {  // port 792: the reports' interval from the last read (default), or from the end of the last report (false)
    const std::string value = rex::cvar::GetFlagByName("switch_profile_exact_interval");
    g_report_exact_interval = !(value == "false" || value == "0");
  }
  {  // ssasr-nx (2026-11-27, loads batch M1): the address census (the title's cvar switch_profile_addresses)
    const std::string value = rex::cvar::GetFlagByName("switch_profile_addresses");
    g_addr_census = sample_stacks && (value == "true" || value == "1");
  }
  {  // kanelynch-nx (2026-12-05): the emulated-read census (the title's cvar switch_read_fault_census)
    const std::string value = rex::cvar::GetFlagByName("switch_read_fault_census");
    if (value == "true" || value == "1") g_rex_read_census = 1;
  }
  // blur-nx (2026-11-16, the 15 ms batch): the interval between two stack samples, from the title's cvar
  // switch_profile_stacks_ms (1 when it has none). Each sample pauses one game thread (svcSetThreadActivity), reads its
  // context and stack and resumes it, from a thread above every game thread: at 1 ms that is ~1,000 pauses and ~5,000
  // system calls a second, which no report counts (the sampler leaves itself out).
  u64 sample_interval_ns = kSampleIntervalNs;
  {
    const std::string value = rex::cvar::GetFlagByName("switch_profile_stacks_ms");
    const long ms = value.empty() ? 0 : std::strtol(value.c_str(), nullptr, 10);
    if (ms >= 1 && ms <= 100) sample_interval_ns = u64(ms) * 1000000ULL;
  }
  // renut-ultimate (2026-12-14, game-code batch 6): switch_profile_stacks_thread (the title's cvar): every sample from the
  // threads whose name starts so, for a thread whose instructions are to be told apart (a thousand a second instead of
  // a share of them).
  const std::string sample_thread = rex::cvar::GetFlagByName("switch_profile_stacks_thread");

  u64 counters_last[kCounterCount]{};
  for (unsigned i = 0; i < kCounterCount; ++i) {
    counters_last[i] = CounterRead(i);
  }
  // banjo-nx (2026-11-01, the public build; port 230): rex_profile.log only with logging on (log_level not "off"),
  // or with stack sampling; port 193's copy of the last one only then too.
  // Port 1157 (tekken6-nx, 2026-12-26): not at log_level "warn", "error" or "critical" either: a report is a write to the SD card
  // every 10 s during play, and a player's log asks for errors only. With the stack sampling on: always.
  const std::string log_level = rex::cvar::GetFlagByName("log_level");
  g_write_reports = sample_stacks || !(log_level == "off" || log_level == "warn" || log_level == "error" || log_level == "critical");
  g_perf_add_on.store(g_write_reports, std::memory_order_relaxed);  // port 459
  rex::syscount::g_frame_reports.store(g_write_reports || rex::cvar::GetFlagByName("renut_report_pacing_only") == "true",
                                       std::memory_order_relaxed);  // port 1696
  // Port 1690 (host code round, 2026-12-27): the wrapped calls' counts are read by the report alone too, so without one they are not made,
  // whatever switch_perf_count_calls says.
  if (!g_write_reports) g_count_calls.store(false, std::memory_order_relaxed);
  // Port 193 (TFU-nx's): the last launch's report kept as rex_profile.prev.log, and the build stamp first.
  if (g_write_reports) {
    const std::string prev = std::string(RexSwitchLogDir()) + "rex_profile.prev.log";
    std::remove(prev.c_str());
    if (std::rename(ReportPath().c_str(), prev.c_str()) != 0) std::remove(ReportPath().c_str());
  }
  if (FILE* f = g_write_reports ? std::fopen(ReportPath().c_str(), "w") : nullptr) {
    std::fprintf(f, "%s\n", RexAppBuildStamp());
    std::fprintf(f, "image 0x%016" PRIx64 ", code up to 0x%016" PRIx64 "\n\n", g_base,
                 g_text_hi);
    std::fprintf(f, "Stack sampling: %s (%u ms)\n", sample_stacks ? "active" : no_sample_memory ? "no memory for the samples" : "disabled",
                 unsigned(sample_interval_ns / 1000000ULL));
    const FpcrCost fpcr = MeasureFpcrCost(tick_freq);
    std::fprintf(f,
                 "FPCR on this CPU (per access, loop overhead taken off): read %.1f ns, write of the same value "
                 "%.1f ns, write that toggles the flush mode %.1f ns (one cycle is 0.98 ns at 1020 MHz); FPSR: read "
                 "%.1f ns, write of zero %.1f ns; an exclusive increment: relaxed (ldxr/stxr) %.1f ns, acquire/release "
                 "(ldaxr/stlxr) %.1f ns\n",
                 fpcr.read_ns, fpcr.write_same_ns, fpcr.write_toggle_ns, fpcr.fpsr_read_ns, fpcr.fpsr_clear_ns,
                 fpcr.llsc_relaxed_ns, fpcr.llsc_acqrel_ns);
    std::fclose(f);
  }

  // The console overlays read from SaltyNX's shared memory. That is already running from second
  // zero (see the warm-up loop above); only the normal loop continues here.

  // A short first report just to set the starting CPU time.
  u64 report_start = armGetSystemTick();
  if (g_write_reports) RexSwitchSampleEveryCoreIdle();  // port 1223
  Report(1, tick_freq, counters_last, "startup");
  report_start = armGetSystemTick();

  size_t rr = 0;
  size_t mode_index = 0;
  while (true) {
    __real_svcSleepThread(sample_stacks ? sample_interval_ns : kPassiveIntervalNs);

    for (size_t tries = 0; sample_stacks && tries < kMaxThreads; ++tries) {
      const size_t idx = rr;
      rr = (rr + 1) % kMaxThreads;
      Slot& s = g_slots[idx];
      const u32 h = s.handle.load();
      if (!h || s.idle) {
        continue;
      }
      if (!sample_thread.empty() && std::strncmp(s.name, sample_thread.c_str(), sample_thread.size()) != 0) {
        continue;
      }
      if (R_FAILED(svcSetThreadActivity(h, ThreadActivity_Paused))) {
        break;
      }
      ThreadContext ctx;
      const Result rc = svcGetThreadContext3(&ctx, h);
      if (R_SUCCEEDED(rc)) {  // sasrt-nx (2026-11-09; port 58): the stack's depth at this sample (top: the mapping's end)
        MemoryInfo dmi;
        u32 dpi = 0;
        if (R_SUCCEEDED(svcQueryMemory(&dmi, &dpi, ctx.sp)) && (dmi.perm & Perm_R)) {
          const u64 top = dmi.addr + dmi.size;
          const u64 depth = top > ctx.sp ? top - ctx.sp : 0;
          if (depth > s.stack_deepest.load(std::memory_order_relaxed)) {
            s.stack_deepest.store(depth, std::memory_order_relaxed);
            if (depth > g_stack_deepest_all.load(std::memory_order_relaxed))
              g_stack_deepest_all.store(depth, std::memory_order_relaxed);
          }
        }
      }
      if (R_SUCCEEDED(rc) && g_sample_count < kMaxSamples) {
        Sample& out = g_samples.Made()[g_sample_count++];
        out = {};
        out.pc = ctx.pc.x;
        out.lr = ctx.lr;
        out.slot = static_cast<u16>(idx);
        out.tick = armGetSystemTick();
        // ssasr-nx (loads batch M1): the sampled instruction's access (it has not run yet: its registers are its inputs)
        if (g_addr_census && InText(out.pc) && (out.pc & 3) == 0) {
          out.ea_kind = DecodeAccess(*reinterpret_cast<const u32*>(out.pc), out.pc, ctx, out.ea, out.ea_size);
          if (out.ea_kind)
            out.ea_class = AddrClass(out.ea, ctx.sp, reinterpret_cast<u64>(RexGmBase()), g_base);
        }
        // The stack, with the thread still paused: it is our own memory and
        // there are no locks. Only frames within the region of its sp.
        MemoryInfo smi;
        u32 spi = 0;
        if (R_SUCCEEDED(svcQueryMemory(&smi, &spi, ctx.sp)) && (smi.perm & Perm_R)) {
          const u64 lo = smi.addr, hi = smi.addr + smi.size;
          u64 fp = ctx.fp;
          // banjo-nx (2026-10-20, SASRT's report): x29 can hold anything (recompiled code uses it as a general
          // register); fp + 16 wrapped past 2^64 for fp near it and passed, and the walk read 0xFFFFFFFFFFFFFFF8.
          for (size_t k = 0; k < kFrames && fp >= lo && fp < hi && hi - fp >= 16 && (fp & 7) == 0; ++k) {
            out.frames[k] = reinterpret_cast<const u64*>(fp)[1];
            const u64 next = reinterpret_cast<const u64*>(fp)[0];
            if (next <= fp) {
              break;
            }
            fp = next;
          }
        }
      }
      svcSetThreadActivity(h, ThreadActivity_Runnable);
      break;
    }

    const u64 now = armGetSystemTick();
    if (now - report_start >= kReportSeconds * tick_freq) {
      // sasrt-nx (2026-11-11, port 71): the report sorts and groups up to 32k stack samples and writes ~800 lines to
      // the SD, and it ran here at 0x2A, above every game thread, on a core the game's threads use. Only the 1 ms
      // samples need 0x2A (to be on time): the report is written at the game's lowest priority (0x3B), from the system
      // core when the process has one (RexSwitchSystemCore, four-core mode), then the sampler goes back to its priority
      // and core. Very likely this removed a ~100 ms render stall in every 10 s window: sasrt-nx's fixed-resolution
      // races at the handheld clocks, stack sampling off, had a ~105 ms worst frame in 5 of 7 windows before the move and
      // 17-28 ms in every window after (different builds and drivers, not a same-build A/B). Its earlier long frames
      // every 10 s with screenshots were the test bot's own (sys-botbase's pixelPeek stalls the game ~250 ms a capture).
      if (g_write_reports) RexSwitchSampleEveryCoreIdle();  // port 1223: still at 0x2A, so no core makes it wait
      s32 report_core = -2;
      u64 report_mask = 0;
      const int system_core = RexSwitchSystemCore();
      const bool moved = system_core >= 0 &&
                         R_SUCCEEDED(svcGetThreadCoreMask(&report_core, &report_mask, CUR_THREAD_HANDLE)) &&
                         R_SUCCEEDED(svcSetThreadCoreMask(CUR_THREAD_HANDLE, system_core, 1ull << system_core));
      svcSetThreadPriority(CUR_THREAD_HANDLE, 0x3B);
      Report(now - report_start, tick_freq, counters_last, kModes[mode_index].name);
      if (moved) svcSetThreadCoreMask(CUR_THREAD_HANDLE, report_core, report_mask);
      svcSetThreadPriority(CUR_THREAD_HANDLE, 0x2A);
      if (g_ab_active.load(std::memory_order_relaxed)) {
        mode_index = (mode_index + 1) % kModeCount;
        g_skip_mask.store(kModes[mode_index].mask, std::memory_order_relaxed);
        if (mode_index == 0) {
          // Full cycle: it turns itself off and the game looks right again.
          g_ab_active.store(false, std::memory_order_relaxed);
        }
      }
      report_start = armGetSystemTick();
    }
  }
}

/* Priority 102: after switch_crash_hooks.c, before the SDK. */
__attribute__((constructor(102))) void StartProfiler() {
  g_base = reinterpret_cast<u64>(&_start);
  MemoryInfo mi;
  u32 page_info = 0;
  if (R_SUCCEEDED(svcQueryMemory(&mi, &page_info, g_base))) {
    g_text_lo = mi.addr;
    g_text_hi = mi.addr + mi.size;
  }
  Register(envGetMainThreadHandle());
  std::strncpy(g_slots[0].name, "main (UI)", sizeof(g_slots[0].name) - 1);
  // 0x2A: above everything in the game (audio runs at 0x2B), so the samples
  // are taken on time. It sleeps almost all the time.
  if (R_SUCCEEDED(__real_threadCreate(&g_thread, ProfilerMain, nullptr, nullptr, 0x10000, 0x2A,
                                      -2))) {
    RexSwitchKeepThreadOffCore3(g_thread.handle);  // nfsmw-nx (its SDK of 08/10, rebase 2026-12-03)
    threadStart(&g_thread);
  }
  // nfsmw-nx (2026-12-09): the Status Monitor's FPS, never held up by the report (see OverlayMain).
  if (R_SUCCEEDED(__real_threadCreate(&g_overlay_thread, OverlayMain, nullptr, nullptr, 0x10000, 0x2A, -2))) {
    RexSwitchKeepThreadOffCore3(g_overlay_thread.handle);
    threadStart(&g_overlay_thread);
  }
}

}  // namespace

extern "C" {

/*
 * banjo-nx: optional per-thread hooks for an app-side profiler (app/src/profiler, ported from
 * UnleashedRecomp-NX). Weak: titles that do not define them pay one null check per thread event.
 */
void RexSwitchAppThreadCreated(u32 handle) __attribute__((weak));
void RexSwitchAppThreadNamed(u32 handle, const char* name) __attribute__((weak));
void RexSwitchAppThreadClosed(u32 handle) __attribute__((weak));

// Port 1261: 0 = the answer handed on at once, as before (memory_switch.cpp: switch_thread_blocks_wait).
u32 g_rex_thread_blocks_wait = 1;

Result __wrap_threadCreate(Thread* t, ThreadFunc entry, void* arg, void* stack_mem,
                           size_t stack_sz, int prio, int cpuid) {
  // Port 1261 (MPayne3-nx, maafeu, 2026-12-26; thread_blocks_rule.h): out of the kernel's memory blocks: tried again.
  static std::atomic<bool> in_vain{false};
  u32 waits = 0;
  const Result rc = rex::ui::CreateThreadWaitingForBlocks(
      g_rex_thread_blocks_wait != 0, in_vain, &waits,
      [&] { return u32(__real_threadCreate(t, entry, arg, stack_mem, stack_sz, prio, cpuid)); },
      [](int64_t ns) { __real_svcSleepThread(ns); });
  if (waits)
    std::fprintf(stderr, "[threads] the kernel was out of memory blocks (0xCE01) for a new thread: %u waits of 100 ms, then 0x%X\n",
                 waits, u32(rc));
  if (R_SUCCEEDED(rc) && t) {
    // nfsmw-nx (its SDK of 08/10, rebase 2026-12-03): cpuid -2 does not go through svcSetThreadCoreMask's wrap. An
    // explicit cpuid 3 is a deliberate pin (nfsmw_perfil_anillo.cpp) and is left alone.
    if (cpuid == -2) {
      RexSwitchKeepThreadOffCore3(t->handle);
    }
    Register(t->handle);
    if (RexSwitchAppThreadCreated) {
      RexSwitchAppThreadCreated(t->handle);
    }
  }
  return rc;
}

Result __wrap_threadClose(Thread* t) {
  if (t) {
    Unregister(t->handle);
    if (RexSwitchAppThreadClosed) {
      RexSwitchAppThreadClosed(t->handle);
    }
  }
  return __real_threadClose(t);
}

/* libnx calls that cost IPC or walk memory. See CallShard. */
Result __wrap_nvFenceWait(NvFence* f, s32 timeout_us) {
  const u64 from = armGetSystemTick();
  const Result rc = __real_nvFenceWait(f, timeout_us);
  Note(timeout_us == 0 ? kFenceQuery : kFenceWait, from);
  return rc;
}

// Port 167 (from fnxf_xiii): plume_deko3d_commands.cpp, the channel's report of a failed kickoff (weak: a build
// without plume's deko3d back end has none).
extern "C" __attribute__((weak)) void RexSwitchGpuKickoffFailed(NvGpuChannel* channel, uint32_t rc);

Result __wrap_nvGpuChannelKickoff(NvGpuChannel* c) {
  const u64 from = armGetSystemTick();
  const Result rc = __real_nvGpuChannelKickoff(c);
  Note(kKickoff, from);
  if (R_FAILED(rc) && RexSwitchGpuKickoffFailed)
    RexSwitchGpuKickoffFailed(c, rc);
  return rc;
}

/*
 * blur-nx (2026-11-23, the boot crash of 17:32:19): deko3d's dkMemBlockCreate aborts the
 * process when nvMapCreate or the GPU mapping (nvAddressSpaceMap -> nvioctlNvhostAsGpu_MapBufferEx) fails: its
 * MemBlock::initialize returns DkResult_Fail and dkMemBlockCreate calls RaiseError -> diagAbortWithResult (2359-0001),
 * with no failure path for the caller. It failed as the title screen loaded, three audout appends refused as ring-full
 * (0x1099: the audio service had stopped taking buffers) just before, as in the 11-13 21:16 crash during a race load.
 * So a failed call is made again, after waits of 1, 2, 4 ... 250 ms, for up to switch_nv_map_retry_ms (libnx's
 * nvMapCreate closes its handle when it fails; a GPU mapping that failed leaves nothing behind), and each failure, saved
 * or not, is reported through RexSwitchNvRetryLogHook (plume's deko3d log) with the result codes, the time, the
 * process's unused memory and its count of memory regions. The last one is kept for __wrap_diagAbortWithResult below.
 */
void (*RexSwitchNvRetryLogHook)(const char* line) = nullptr;

struct RexNvFailure {
  u32 seq, which;           // which: 1 nvMapCreate, 2 the GPU mapping (MapBufferEx)
  u32 rc_first, rc_last;    // the first failure, the last call's result
  u32 calls, ok, ms;        // calls made, whether the last succeeded, the time from the first failure
  u32 flags_kind;           // nvMapCreate: kind | cacheable << 31; MapBufferEx: flags | kind << 16
  u64 size, addr;           // nvMapCreate: the CPU address; MapBufferEx: the nvmap handle
};
static std::atomic<u32> g_rex_nv_fail_seq{0};
static RexNvFailure g_rex_nv_last_fail{};
static std::atomic<s64> g_rex_nv_retry_ms{-1};

static u32 RexNvRetryBudgetMs(void) {
  s64 v = g_rex_nv_retry_ms.load(std::memory_order_relaxed);
  if (v < 0) {
    const std::string s = rex::cvar::GetFlagByName("switch_nv_map_retry_ms");
    v = s.empty() ? 10000 : std::strtol(s.c_str(), nullptr, 10);
    if (v < 0) v = 0;
    g_rex_nv_retry_ms.store(v, std::memory_order_relaxed);
  }
  return static_cast<u32>(v);
}

// blur_nv_fail_inject (Blur's cvar, a test): every this many pins and GPU mappings, the first call is failed here
// (LibnxNvidiaError_Timeout, without reaching nvservices) so the second tries above are seen to work. Read at the first
// call (the config is loaded before deko3d's device is made).
static std::atomic<s64> g_rex_nv_inject{-1};
static std::atomic<u32> g_rex_nv_inject_calls{0};
static bool RexNvInjectFailure(void) {
  s64 k = g_rex_nv_inject.load(std::memory_order_relaxed);
  if (k < 0) {
    const std::string s = rex::cvar::GetFlagByName("blur_nv_fail_inject");
    k = s.empty() ? 0 : std::strtol(s.c_str(), nullptr, 10);
    if (k < 0) k = 0;
    g_rex_nv_inject.store(k, std::memory_order_relaxed);
  }
  return k > 0 && (g_rex_nv_inject_calls.fetch_add(1, std::memory_order_relaxed) + 1) % static_cast<u32>(k) == 0;
}

// The process's memory regions as svcQueryMemory lists them (the kernel's blocks after merging), and those with an
// attribute set (device-shared, uncached, locked).
static void RexCountMemoryRegions(u32& regions, u32& with_attr) {
  regions = with_attr = 0;
  MemoryInfo mi;
  u32 page_info = 0;
  u64 addr = 0;
  while (regions < 200000) {
    if (R_FAILED(svcQueryMemory(&mi, &page_info, addr)) || mi.size == 0) break;
    ++regions;
    if (mi.type != MemType_Unmapped && mi.attr != 0) ++with_attr;
    const u64 next = mi.addr + mi.size;
    if (next <= addr) break;
    addr = next;
  }
}

}  // extern "C" (a template cannot have C linkage)
template <typename Call>
static Result RexNvRetry(u32 which, Result rc, u64 size, u64 addr, u32 flags_kind, Call&& call) {
  const u64 t0 = armGetSystemTick();
  const u32 budget = RexNvRetryBudgetMs();
  const Result first = rc;
  u32 calls = 1;
  u64 wait_ms = 1;
  while (R_FAILED(rc)) {
    const u64 spent = armTicksToNs(armGetSystemTick() - t0) / 1000000ULL;
    if (spent >= budget) break;
    __real_svcSleepThread(static_cast<s64>(std::min<u64>(wait_ms, budget - spent)) * 1000000LL);
    wait_ms = std::min<u64>(wait_ms * 2, 250);
    rc = call();
    ++calls;
  }
  RexNvFailure f{};
  f.seq = g_rex_nv_fail_seq.fetch_add(1, std::memory_order_relaxed) + 1;
  f.which = which;
  f.rc_first = first;
  f.rc_last = rc;
  f.calls = calls;
  f.ok = R_SUCCEEDED(rc) ? 1 : 0;
  f.ms = static_cast<u32>(armTicksToNs(armGetSystemTick() - t0) / 1000000ULL);
  f.flags_kind = flags_kind;
  f.size = size;
  f.addr = addr;
  g_rex_nv_last_fail = f;
  if (RexSwitchNvRetryLogHook) {
    u64 total = 0, used = 0;
    svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
    svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0);
    u32 regions = 0, with_attr = 0;
    RexCountMemoryRegions(regions, with_attr);
    char line[416];
    snprintf(line, sizeof(line),
             "nv failure %u: %s of %" PRIu64 " KiB (%s 0x%" PRIx64 ", 0x%X) failed with 0x%X (%04u-%04u): %s after "
             "%u calls in %u ms (the last 0x%X); process %" PRIu64 " MB unused, %u memory regions (%u with an attribute), %u NvMaps alive",
             f.seq, which == 1 ? "nvMapCreate" : "the GPU mapping", size >> 10, which == 1 ? "at" : "nvmap handle",
             addr, flags_kind, first, 2000 + R_MODULE(first), R_DESCRIPTION(first),
             f.ok ? "made" : "STILL FAILING", calls, f.ms, rc, total > used ? (total - used) >> 20 : 0, regions,
             with_attr, g_nvmaps_alive.load(std::memory_order_relaxed));
    RexSwitchNvRetryLogHook(line);
    // Port 1241 (nfsmw-nx): this one is not out of memory, and asking again cannot help it.
    if (first == MAKERESULT(Module_LibnxNvidia, LibnxNvidiaError_SharedMemoryTooSmall))
      RexSwitchNvRetryLogHook("nv failure: 0x235C is nvservices' own transfer memory, full (too many GPU allocations): raise "
                              "switch_nv_transfer_mb in the toml (32 was enough for Need for Speed Most Wanted)");
  }
  return rc;
}
extern "C" {

Result __wrap_nvMapCreate(NvMap* m, void* cpu_addr, u32 size, u32 align, NvKind kind, bool is_cpu_cacheable) {
  const u64 from = armGetSystemTick();
  Result rc = RexNvInjectFailure() ? MAKERESULT(Module_LibnxNvidia, LibnxNvidiaError_Timeout)
                                   : __real_nvMapCreate(m, cpu_addr, size, align, kind, is_cpu_cacheable);
  if (R_FAILED(rc)) {
    rc = RexNvRetry(1, rc, size, reinterpret_cast<u64>(cpu_addr),
                    static_cast<u32>(kind) | (is_cpu_cacheable ? 0x80000000u : 0u),
                    [&] { return __real_nvMapCreate(m, cpu_addr, size, align, kind, is_cpu_cacheable); });
  }
  Note(is_cpu_cacheable ? kNvMapCached : kNvMapNoCache, from, size);
  if (R_SUCCEEDED(rc)) {  // port 1280
    const u32 alive = g_nvmaps_alive.fetch_add(1, std::memory_order_relaxed) + 1;
    u32 most = g_nvmaps_most.load(std::memory_order_relaxed);
    while (alive > most && !g_nvmaps_most.compare_exchange_weak(most, alive, std::memory_order_relaxed)) {
    }
  }
  return rc;
}

/*
 * Port 1280 (nfsmw-nx's S3, 2026-12-26): how many NvMaps are alive, in the 10 s line and in a failure's line. nvservices' transfer
 * memory (switch_nv_transfer_mb, port 1241) is full at about 4,000 with libnx's 8 MB. nvMapClose does nothing with a map that is
 * not open; nvMapCreate's own close of a failed one stays inside libnx and was never counted.
 */
void __wrap_nvMapClose(NvMap* m) {
  if (m->has_init && m->cpu_addr) {  // one of ours, not another process's (nvMapLoadRemote)
    u32 alive = g_nvmaps_alive.load(std::memory_order_relaxed);
    while (alive != 0 && !g_nvmaps_alive.compare_exchange_weak(alive, alive - 1, std::memory_order_relaxed)) {
    }
  }
  __real_nvMapClose(m);
}

/*
 * blur-nx (2026-11-23): deko3d's errors end in diagAbortWithResult, which writes nothing: the 17:32:19 crash left an
 * empty rex_crash.log, and Atmosphère's report dumps only the first 0x100 bytes of the thread's TLS (plume's DKBLOCK1
 * crumb is at 0x138). Here rex_crash.log is written first (the reason with the last nv failure, the stack, the recent
 * stderr), and a record ("RXABORT1": the result, the last nv failure, the crumb) is left in this frame, which the
 * report's stack dump (0x100 bytes from the break's stack pointer, 32 below this frame) shows. abort and the exit hook
 * (Module_Libnx 101 and 103) have written rex_crash.log already.
 */
void __real_diagAbortWithResult(Result res) NX_NORETURN;
void RexSwitchCrashLog(const char* reason, const ThreadExceptionDump* ctx, u64 stack, u64 pc);

static __attribute__((noinline)) void RexAbortReport(Result res, u64 frame, u64 pc) {
  if (R_MODULE(res) == Module_Libnx && (R_DESCRIPTION(res) == 101 || R_DESCRIPTION(res) == 103)) return;
  const RexNvFailure f = g_rex_nv_last_fail;
  char reason[320];
  if (f.seq) {
    snprintf(reason, sizeof(reason),
             "diagAbortWithResult(0x%X = %04u-%04u); the last nv failure (%u): %s of %" PRIu64 " KiB, 0x%" PRIx64
             ", 0x%X: 0x%X first, 0x%X last, %u calls, %u ms, %s",
             res, 2000 + R_MODULE(res), R_DESCRIPTION(res), f.seq, f.which == 1 ? "nvMapCreate" : "the GPU mapping",
             f.size >> 10, f.addr, f.flags_kind, f.rc_first, f.rc_last, f.calls, f.ms, f.ok ? "made" : "not made");
  } else {
    snprintf(reason, sizeof(reason), "diagAbortWithResult(0x%X = %04u-%04u); no nv failure before it", res,
             2000 + R_MODULE(res), R_DESCRIPTION(res));
  }
  RexSwitchCrashLog(reason, NULL, frame, pc);
}

NX_NORETURN void __wrap_diagAbortWithResult(Result res) {
  struct Record {
    char magic[8];
    u32 res;
    RexNvFailure nv;
    u8 crumb[0x44];
  };
  volatile Record r;
  const char magic[8] = {'R', 'X', 'A', 'B', 'O', 'R', 'T', '1'};
  for (int i = 0; i < 8; ++i) r.magic[i] = magic[i];
  r.res = res;
  const RexNvFailure f = g_rex_nv_last_fail;
  const u8* fb = reinterpret_cast<const u8*>(&f);
  volatile u8* rb = reinterpret_cast<volatile u8*>(&r.nv);
  for (size_t i = 0; i < sizeof(f); ++i) rb[i] = fb[i];
  const volatile u8* tls = static_cast<const volatile u8*>(armGetTls()) + 0x138;
  for (size_t i = 0; i < sizeof(r.crumb); ++i) r.crumb[i] = tls[i];
  RexAbortReport(res, reinterpret_cast<u64>(__builtin_frame_address(0)),
                 reinterpret_cast<u64>(__builtin_return_address(0)));
  __asm__ volatile("" : : "r"(&r) : "memory");
  __real_diagAbortWithResult(res);
}

Result __wrap_nvAddressSpaceAllocFixed(NvAddressSpace* a, bool sparse, u64 size, iova_t iova) {
  const u64 from = armGetSystemTick();
  const Result rc = __real_nvAddressSpaceAllocFixed(a, sparse, size, iova);
  Note(kReserveAddress, from, size);
  return rc;
}

Result __wrap_nvioctlNvhostAsGpu_MapBufferEx(u32 fd, u32 flags, u32 kind, u32 nvmap_handle, u32 page_size,
                                             u64 buffer_offset, u64 mapping_size, u64 input_offset, u64* offset) {
  const u64 from = armGetSystemTick();
  Result rc = RexNvInjectFailure() ? MAKERESULT(Module_LibnxNvidia, LibnxNvidiaError_Timeout)
                                   : __real_nvioctlNvhostAsGpu_MapBufferEx(fd, flags, kind, nvmap_handle, page_size,
                                                                           buffer_offset, mapping_size, input_offset,
                                                                           offset);
  if (R_FAILED(rc)) {  // blur-nx (2026-11-23): see RexNvRetry
    rc = RexNvRetry(2, rc, mapping_size, nvmap_handle, (flags & 0xFFFF) | (kind << 16), [&] {
      return __real_nvioctlNvhostAsGpu_MapBufferEx(fd, flags, kind, nvmap_handle, page_size, buffer_offset,
                                                   mapping_size, input_offset, offset);
    });
  }
  Note(kMappingGpu, from, mapping_size);
  return rc;
}

void __wrap_armDCacheClean(void* addr, size_t size) {
  const u64 from = armGetSystemTick();
  __real_armDCacheClean(addr, size);
  Note(kCacheClean, from, size);
}

/*
 * The presentation interval (masseffect_interval_swap).
 *
 * It is reapplied on every present, not when the chain is created, on purpose: the WSI sets it to 1
 * when creating the swapchain, and the chain is recreated when switching from docked to handheld.
 * With 0 nothing is touched and the swapchain mode rules (IMMEDIATE -> interval 0).
 *
 * libnx only accepts interval 0 if the NWindow has three or more buffers; the Horizon WSI always
 * configures exactly 3, so the condition holds. 2 is always accepted.
 *
 * Warning: it is 0 and must stay that way. Measured: with the current frame time, setting 2 sends
 * 22 % of the frames to 66.7 ms. It only makes sense with a median frame time below 31 ms.
 */
std::atomic<unsigned> g_interval_swap{0};

/*
 * renut-ultimate (2026-11-16, port 145; tw2de_nx's tw2de_async_present of 2026-11-13, ON at the user's word: "port the
 * speed ups as on by default"; the key banjo_async_present, app/src/renut_engine/gpu/banjo_renut_tuning.cpp): the
 * window's two binder calls off the presenting thread.
 *
 * nwindowQueueBuffer and the bqDequeueBuffer inside nwindowDequeueBuffer are binder transactions answered by the
 * compositor's process: tw2de_nx measured 1.40 and 1.33 ms a call in its heaviest 10 s, 2.7 ms a frame in which the
 * renderer's feed thread only waits. With the key on, a helper thread makes them: the queue call returns at once, the
 * helper queues the buffer and right away dequeues the next one, which the next nwindowDequeueBuffer call takes
 * (waiting for the helper if it is not there yet). The same calls on the window in the same order (queue N, dequeue,
 * queue N+1, ...), so the same buffers at the same vblanks; only the caller no longer waits for the answers. A dequeue
 * that finds no free buffer blocks the helper as it blocked the caller, and the caller then waits at its next dequeue:
 * the pacing at the frame cap is the same. RexSwitchPerfPresentQuiesce: before a swapchain lets go of the window
 * (libnx refuses to release its buffers while one is dequeued), the buffer dequeued ahead is cancelled (plume).
 */
struct AsyncPresent {
  Mutex mutex = 0;
  CondVar work = 0, done = 0;
  int done_waiters = 0;        // port 1696: in condvarWait(&done), under mutex
  Thread thread{};
  std::atomic<int> state{0};   // 0 not asked yet, 1 on (the helper runs), -1 off
  bool queue_pending = false;  // a queue call the helper has not finished (the dequeue after it included)
  NWindow* nw = nullptr;
  s32 queue_slot = -1;
  bool queue_has_fence = false;
  NvMultiFence queue_fence{};
  bool held = false;           // the dequeue made ahead, not yet taken by a caller
  Result held_rc = 0;
  s32 held_slot = -1;
  NvMultiFence held_fence{};
};
static AsyncPresent g_async;

static inline void WaitQueued(AsyncPresent& a) {  // (a.mutex held)
  const rex::helper_rest::Blocked blocked(a.queue_pending);  // port 1733 (without a render thread the game's drawing thread waits here)
  while (a.queue_pending) {
    ++a.done_waiters;
    condvarWait(&a.done, &a.mutex);
    --a.done_waiters;
  }
}

static void AsyncPresentMain(void*) {
  AsyncPresent& a = g_async;
  mutexLock(&a.mutex);
  for (;;) {
    while (!a.queue_pending) condvarWait(&a.work, &a.mutex);
    NWindow* const nw = a.nw;
    const s32 slot = a.queue_slot;
    const bool has_fence = a.queue_has_fence;
    const NvMultiFence fence = a.queue_fence;
    mutexUnlock(&a.mutex);
    const u64 from = armGetSystemTick();
    __real_nwindowQueueBuffer(nw, slot, has_fence ? &fence : nullptr);
    Note(kQueueBuffer, from);
    s32 next = -1;
    NvMultiFence next_fence{};
    const Result rc = __real_nwindowDequeueBuffer(nw, &next, &next_fence);
    mutexLock(&a.mutex);
    a.held = true;
    a.held_rc = rc;
    a.held_slot = next;
    a.held_fence = next_fence;
    a.queue_pending = false;
    if (a.done_waiters) condvarWakeAll(&a.done);  // port 1696: a call to the kernel, for nobody at nearly every frame
  }
}

// Whether the helper makes the calls (decided at the first queue call: the config is read by then).
static bool AsyncPresentOn() {
  AsyncPresent& a = g_async;
  int state = a.state.load(std::memory_order_acquire);
  if (state == 0) [[unlikely]] {
    const std::string value = rex::cvar::GetFlagByName("banjo_async_present");
    state = -1;
    if (value == "true" || value == "1") {
      // Cores 0 and 2 (not the feed thread's core 1), at the top priority the process may use: it runs for
      // microseconds between its waits.
      if (R_SUCCEEDED(threadCreate(&a.thread, AsyncPresentMain, nullptr, nullptr, 0x10000, 0x2C, 2))) {
        svcSetThreadCoreMask(a.thread.handle, 2, 0x5);
        if (R_SUCCEEDED(threadStart(&a.thread))) state = 1;
      }
    }
    a.state.store(state, std::memory_order_release);
  }
  return state > 0;
}

// The queue call handed to the helper. False: not handed (the caller makes it).
static bool AsyncPresentQueue(NWindow* nw, s32 slot, const NvMultiFence* fence) {
  AsyncPresent& a = g_async;
  mutexLock(&a.mutex);
  WaitQueued(a);
  if (a.held) {
    // A buffer dequeued ahead that no caller took: this slot did not come from it. Not expected (a caller dequeues
    // before it queues); the caller makes this call itself.
    mutexUnlock(&a.mutex);
    return false;
  }
  a.nw = nw;
  a.queue_slot = slot;
  a.queue_has_fence = fence != nullptr;
  if (fence) a.queue_fence = *fence;
  a.queue_pending = true;
  condvarWakeOne(&a.work);
  mutexUnlock(&a.mutex);
  return true;
}

// Port 1111 (nfsmw-nx 2.0.1, its issue 38, and tekken6-nx 2.1.0, 2026-12-26): a dequeue made ahead that failed. The helper
// asks for the next buffer while the window may still be changing hands (the console docked or undocked, an applet closing), and
// kept a refusal for the next caller, frames later: deko3d ends the game on a failed dequeue (2359-0001), for an answer
// that no longer held. The caller asks the window itself then, as it would have without banjo_async_present; that answer is
// the one that counts. A buffer dequeued ahead (every normal present) is given as before. A refusal is said with the window's
// state, the first 8 times, on stderr, whose last lines a crash report carries: deko3d's error names neither.
static bool DequeueRetryOn() {
  static const bool on = [] {
    const std::string value = rex::cvar::GetFlagByName("switch_dequeue_retry");
    return value.empty() || value == "true" || value == "1";
  }();
  return on;
}
static void NoteDequeueRefused(const NWindow* nw, Result rc, bool ahead) {
  static std::atomic<u32> said{0};
  if (!nw || said.fetch_add(1, std::memory_order_relaxed) >= 8) return;
  std::fprintf(stderr,
               "[window] a dequeue%s was refused: 0x%X (%04u-%04u); %ux%u format %u usage 0x%X, slot held %d, configured "
               "0x%" PRIx64 ", requested 0x%" PRIx64 ", connected %d\n",
               ahead ? " made ahead" : "", unsigned(rc), 2000 + unsigned(R_MODULE(rc)), unsigned(R_DESCRIPTION(rc)),
               unsigned(nw->width), unsigned(nw->height), unsigned(nw->format), unsigned(nw->usage), int(nw->cur_slot),
               nw->slots_configured, nw->slots_requested, nw->is_connected ? 1 : 0);
}
static Result DequeueNow(NWindow* nw, s32* out_slot, NvMultiFence* out_fence) {
  const Result rc = __real_nwindowDequeueBuffer(nw, out_slot, out_fence);
  if (R_FAILED(rc)) [[unlikely]] NoteDequeueRefused(nw, rc, false);
  return rc;
}

Result __wrap_nwindowDequeueBuffer(NWindow* nw, s32* out_slot, NvMultiFence* out_fence) {
  AsyncPresent& a = g_async;
  if (a.state.load(std::memory_order_acquire) <= 0) return DequeueNow(nw, out_slot, out_fence);
  mutexLock(&a.mutex);
  WaitQueued(a);
  if (a.held && a.nw == nw) {
    a.held = false;
    const Result rc = a.held_rc;
    if (R_SUCCEEDED(rc)) {
      if (out_slot) *out_slot = a.held_slot;
      if (out_fence) *out_fence = a.held_fence;
      mutexUnlock(&a.mutex);
      return rc;
    }
    mutexUnlock(&a.mutex);
    if (R_SUCCEEDED(rc)) return rc;
    NoteDequeueRefused(nw, rc, true);
    return DequeueRetryOn() ? DequeueNow(nw, out_slot, out_fence) : rc;  // port 1111
  }
  mutexUnlock(&a.mutex);
  return DequeueNow(nw, out_slot, out_fence);
}

void RexSwitchPerfPresentQuiesce(NWindow* nw) {
  AsyncPresent& a = g_async;
  if (a.state.load(std::memory_order_acquire) <= 0) return;
  mutexLock(&a.mutex);
  WaitQueued(a);
  if (a.held && a.nw == nw) {
    a.held = false;
    if (R_SUCCEEDED(a.held_rc)) nwindowCancelBuffer(nw, a.held_slot, &a.held_fence);
  }
  mutexUnlock(&a.mutex);
}

// Port 1821 (renut_direct, 2026-12-27): until the helper has the window's next buffer, without taking it: the dequeue behind it returns at
// once then (or waits as ever, if another thread was quicker). False: nothing is dequeued ahead, so nothing was waited for.
bool RexSwitchPerfPresentAhead(void) {
  AsyncPresent& a = g_async;
  if (a.state.load(std::memory_order_acquire) <= 0) return false;
  mutexLock(&a.mutex);
  WaitQueued(a);
  mutexUnlock(&a.mutex);
  return true;
}

Result __wrap_nwindowQueueBuffer(NWindow* nw, s32 slot, const NvMultiFence* fence) {
  const u64 from = armGetSystemTick();
  const unsigned request = g_interval_swap.load(std::memory_order_relaxed);
  if (request != 0 && nw != nullptr && nw->swap_interval != request) {
    nwindowSetSwapInterval(nw, request);
  }
  // Port 145 (banjo_async_present): handed to the helper when it runs.
  if (AsyncPresentOn() && AsyncPresentQueue(nw, slot, fence))
    return 0;
  const Result rc = __real_nwindowQueueBuffer(nw, slot, fence);
  Note(kQueueBuffer, from);
  return rc;
}

Result __wrap_bqDequeueBuffer(Binder* b, bool async, u32 width, u32 height, s32 format, u32 usage, s32* buf,
                              NvMultiFence* fence) {
  const u64 from = armGetSystemTick();
  const Result rc = __real_bqDequeueBuffer(b, async, width, height, format, usage, buf, fence);
  Note(kDequeueBuffer, from);
  return rc;
}

// blur-nx (2026-11-13, M-44): the calling thread's slot, found once (none: not registered, e.g. the main thread).
// Port 1690: its address, not its number (a multiplication and two tests less at every sleep), and the search out of the way.
static thread_local Slot* t_slot;
static thread_local bool t_no_slot;  // (looked for, and it has none)

static inline void AddOwn(std::atomic<u64>& counter, u64 value) {  // one writer: a load and a store
  counter.store(counter.load(std::memory_order_relaxed) + value, std::memory_order_relaxed);
}

static inline void Slept(Slot* slot, s64 nano, u64 from) {
  if (nano > 0 && nano <= 1000000) [[likely]] {
    AddOwn(slot->sleeps, 1);
    AddOwn(slot->sleep_ticks, armGetSystemTick() - from);
  } else {
    AddOwn(nano > 0 ? slot->long_sleeps : nano ? slot->yields : slot->zeros, 1);
  }
}

[[gnu::noinline, gnu::cold]] static void SleptNoSlot(s64 nano, u64 from) {
  if (!t_no_slot) {
    const u32 h = threadGetCurHandle();
    for (Slot& s : g_slots) {
      if (s.handle.load(std::memory_order_relaxed) == h) {
        t_slot = &s;
        return Slept(&s, nano, from);
      }
    }
    t_no_slot = true;
  }
  Note(nano == 0 ? kSleep0 : nano < 0 ? kSleepYield : nano <= 1000000 ? kSleepShort : kSleepLong, from);
}

// Port 1690 (host code round, 2026-12-27): the helpers and the stage thread sleep some 250 times a frame. A sleep was counted twice: in
// the sets that threads may share (two exclusive pairs) and in the thread's slot. The slot's count is enough: one plain addition to a line
// that is the thread's own, and one more look at the clock instead of two.
void __wrap_svcSleepThread(s64 nano) {
  if (!g_count_calls.load(std::memory_order_relaxed)) {  // blur-nx (2026-11-17, audit #29)
    __real_svcSleepThread(nano);
    return;
  }
  const u64 from = armGetSystemTick();
  __real_svcSleepThread(nano);
  if (Slot* const slot = t_slot) [[likely]] return Slept(slot, nano, from);
  SleptNoSlot(nano, from);
}

/*
 * Counters: 0 = guest present, 1 = read emulated through the shadow,
 * 2 = fault resolved by an SDK handler, 3 = retry emulated through the
 * shadow, 4 = SEH. 28..32 = draws per surface width from IssueDraw
 * (1600 or more, 1280-1599, 640-1279, 256-639, under 256).
 */
// asura-nx: whether stack sampling runs (the profiler overlay's pacing panel says it).
bool RexSwitchPerfStacksActive(void) {
  return g_stacks_active.load(std::memory_order_relaxed);
}

// A long frame, in armGetSystemTick ticks (see WindowHitch).
void RexSwitchPerfHitch(u64 start, u64 end) {
  const u32 i = g_num_hitches.fetch_add(1);
  if (i < kMaxHitches) {
    g_hitches[i] = {start, end};
  }
}

void RexSwitchPerfExclusiveCore(int core) {
  // 10 + K: core K, light guest threads allowed on it too.
  // 10 + K: light guest threads allowed on K; 20 + K: the render thread raised above the ring thread.
  // Both may be combined: 30 + K.
  if (core < 0) return;
  g_core_render.store(core >= 20, std::memory_order_relaxed);
  g_light_core.store((core % 20) >= 10, std::memory_order_relaxed);
  g_exclusive_core.store(core % 10, std::memory_order_relaxed);
}

void RexSwitchPerfResolution(unsigned w, unsigned h) {
  g_resolution.store(((w & 0xFFFF) << 16) | (h & 0xFFFF), std::memory_order_relaxed);
}

// See g_interval_swap, next to the nwindowQueueBuffer wrapper. 0 = touch nothing (the normal case).
void RexSwitchPerfIntervalSwap(unsigned vblanks) {
  g_interval_swap.store(vblanks, std::memory_order_relaxed);
}

void RexSwitchPerfCount(unsigned id) {
  if (id < kCounterCount) {
    CounterOf(id).fetch_add(1, std::memory_order_relaxed);
  }
  if (id == 0) {
    // Counter 0 is presents. The console overlay clears the "alive" mark and the resolution mark and
    // only waits 100 ms, so it has to be answered on every frame, not once per second. It is writing a
    // few bytes to shared memory.
    const uint32_t res = g_resolution.load(std::memory_order_relaxed);
    rex::ui::switch_saltynx::Beat(res >> 16, res & 0xFFFF);
  }
}

/*
 * 5 draws, 6 scissor area of the draws (pixels), 7 queue submissions,
 * 9 resolves, 10 resolve area, 11 render target transfer calls,
 * 12 render targets transferred, 13 transfer draws, 14 textures loaded,
 * 15 shared memory bytes uploaded, 16 pipelines created, 17 physical memory
 * chunks committed on touch, 18 chunks mapped into a view on touch,
 * 21 clipped audio samples, 22 audio buffers with a peak of 0.98 or more.
 */
// Port 459 (2026-11-30; a sweep of the tree for hot-path costs): false once the profiler has found that it writes no
// report (log_level "off" and no stack sampling, a release's): the counters RexSwitchPerfAdd adds to are read only by
// the report (Report returns before reading them without one), so their atomic adds (object lookups, critical-section
// waits, clock reads: ~20,000 a second in Blur) are left out (g_perf_add_on, beside g_write_reports). RexSwitchPerfCount
// (the overlay's frames) is unchanged.
void RexSwitchPerfAdd(unsigned id, u64 value) {
  if (id < kCounterCount && g_perf_add_on.load(std::memory_order_relaxed)) {
    CounterOf(id).fetch_add(value, std::memory_order_relaxed);
  }
}

// Port 542: whether RexSwitchPerfAdd counts (a report reads the counters). The audio gap counter scans mixed frames
// only while this is true.
bool RexSwitchPerfAddOn(void) {
  return g_perf_add_on.load(std::memory_order_relaxed);
}

/* max counter (23 = audio mix peak in ten-thousandths; the report resets it to 0). */
void RexSwitchPerfMax(unsigned id, u64 value) {
  if (id >= kCounterCount) {
    return;
  }
  std::atomic<u64>& max = g_counter_shards[0].c[id];  // blur-nx (2026-11-13): set 0's (CounterShard)
  u64 actual = max.load(std::memory_order_relaxed);
  while (value > actual && !max.compare_exchange_weak(actual, value, std::memory_order_relaxed)) {
  }
}

/* nfsmw-nx (its SDK of 29/10, rebase 2026-12-02): a counter read without touching it, for NFSMW's audio panel
 * (nfsmw_panel_audio.h): 24 frames mixed, 25 frames missing when an audout buffer was filled, 21 clipped samples, 23
 * the mix's peak. With no report written (port 459, g_perf_add_on) the added ones stay 0. */
u64 RexSwitchPerfLeer(unsigned id) {
  return id < kCounterCount ? CounterRead(id) : 0;
}

// nfsmw-nx (its SDK of 04/11): the threads the profiler knows, for NFSMW's performance panels. Copies handles and names
// and nothing else.
size_t RexSwitchPerfListaHilos(u32* handles, char (*names)[32], size_t max) {
  size_t n = 0;
  for (size_t i = 0; i < kMaxThreads && n < max; ++i) {
    const u32 h = g_slots[i].handle.load();
    if (h) {
      handles[n] = h;
      std::memcpy(names[n], g_slots[i].name, sizeof(g_slots[i].name));
      names[n][31] = 0;
      ++n;
    }
  }
  return n;
}

/* nfsmw-nx (its SDK of 07/10, build 227): THE PANEL'S REAL VSYNC. NFSMW's renderer's vblank thread counted with a
 * timer of its own, another clock than the panel's: with a 30 FPS cap the two beat and every few seconds a 50 ms frame
 * came out. This waits for the display's vsync event (viGetDisplayVsyncEvent). Only the vblank thread calls it. Three
 * results, so an error is not taken for a timeout: 1 = vsync, 0 = timed out, -1 = no event or an error (the caller
 * goes back to its timer). */
int RexSwitchEsperarVsyncPanel(u64 timeout_ns) {
  static bool tried = false;
  static bool available = false;
  static ViDisplay display;
  static Event vsync;
  if (!tried) {
    tried = true;
    if (R_SUCCEEDED(viInitialize(ViServiceType_Default))) {
      if (R_SUCCEEDED(viOpenDefaultDisplay(&display))) {
        available = R_SUCCEEDED(viGetDisplayVsyncEvent(&display, &vsync));
        if (!available) {
          viCloseDisplay(&display);
        }
      }
      if (!available) {
        viExit();  // its own reference; the default window's stays
      }
    }
  }
  if (!available) {
    return -1;
  }
  const Result rc = eventWait(&vsync, timeout_ns);
  if (R_SUCCEEDED(rc)) {
    return 1;
  }
  return R_VALUE(rc) == KERNELRESULT(TimedOut) ? 0 : -1;
}

/*
 * Bits: 1 draws, 2 transfers, 4 resolves, 8 texture loads,
 * 16 presentation effect, 32 tiled dispatch.
 */
bool RexSwitchPerfSkip(unsigned bit) {
  return (g_skip_mask.load(std::memory_order_relaxed) & bit) != 0;
}

/* Port 1540 (renut_mem_where): the handle of the thread that has run longest of those whose name begins with 'prefix'; 0: none. */
extern "C" unsigned RexSwitchPerfBusiest(const char* prefix) {
  const size_t length = std::strlen(prefix);
  u32 best = 0;
  u64 most = 0;
  for (auto& s : g_slots) {
    const u32 h = s.handle.load();
    u64 ticks = 0;
    if (h && !std::strncmp(s.name, prefix, length) && R_SUCCEEDED(svcGetInfo(&ticks, InfoType_ThreadTickCount, h, UINT64_MAX)) && ticks >= most) most = ticks, best = h;
  }
  return best;
}

void RexSwitchPerfSetThreadName(u32 handle, const char* name) {
  if (!handle || !name) {
    return;
  }
  // blur-nx (2026-11-12, CPU batch 3): a named thread's priority from switch_thread_priorities (threading_switch.cpp).
  RexSwitchApplyNamedPriority(handle, name);
  if (RexSwitchAppThreadNamed) {
    RexSwitchAppThreadNamed(handle, name);
  }
  for (auto& s : g_slots) {
    if (s.handle.load() == handle) {
      char tmp[sizeof(s.name)]{};
      std::strncpy(tmp, name, sizeof(tmp) - 1);
      std::memcpy(s.name, tmp, sizeof(tmp));
      return;
    }
  }
}

/*
 * Port 935 (mua2-nx d16a208d, 2026-12-14, the second quit-to-main-menu crash; Atmosphere's report 01797272591: an Instruction Abort at
 * renut + 0x0 of the reloaded NRO, 25 threads alive): port 205's relaunch paused the guest threads only, and the host's
 * (renderer, audio, log writer, workers, this profiler) ran on while hbloader unmapped the NRO and mapped it again.
 * Every thread created through threadCreate is in g_slots (the main thread too), plus this profiler's own: each one
 * but the caller is paused. No lock is taken and nothing allocated (a paused thread may hold the allocator's lock).
 * Returns how many were paused.
 */
unsigned int RexSwitchPauseOtherThreads(void) {
  const Handle self = threadGetCurHandle();
  unsigned int paused = 0;
  const auto pause = [&](Handle h) {
    if (h && h != self && R_SUCCEEDED(svcSetThreadActivity(h, ThreadActivity_Paused))) ++paused;
  };
  pause(g_thread.handle);
  for (auto& s : g_slots) pause(s.handle.load(std::memory_order_relaxed));
  return paused;
}

}  // extern "C"
