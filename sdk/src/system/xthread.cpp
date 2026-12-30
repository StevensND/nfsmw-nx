/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2022 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <fmt/format.h>

#include <rex/chrono/clock.h>
#include <rex/cvar.h>
#include <rex/helper_rest.h>  // port 1733
#include <rex/hot_data.h>  // port 1463
#include <rex/latched_switch.h>  // port 1178
#include <rex/dbg.h>
#include <rex/perf/counter.h>
#include <rex/literals.h>
#include <rex/logging.h>
#include <rex/math.h>
#include <rex/ppc/context.h>
#include <rex/platform/exceptions.h>
#include <rex/runtime.h>
#include <rex/stream.h>
#include <rex/thread/zero_sleep_rule.h>  // port 1227
#include <rex/system/kernel_state.h>
#include <rex/system/function_dispatcher.h>
#include <rex/system/thread_state.h>
#include <rex/system/user_module.h>
#include <rex/kernel/xboxkrnl/threading.h>
#include <rex/system/xevent.h>
#include <rex/system/xmutant.h>
#include <rex/system/xthread.h>
#include <rex/kernel/guest_block_hook.h>  // game-code batch 4, idea 256
#include <rex/system/thread_cpu_rule.h>  // port 531
#include <rex/system/thread_name_rule.h>  // port 1271
#include <rex/runahead.h>
#include <rex/trail.h>
#include <rex/thread.h>
#include <rex/thread/yield_rules.h>  // port 998
#include <rex/vec128.h>

#if REX_PLATFORM_SWITCH
#include <string_view>

#include "../core/threading_switch.h"
extern "C" [[gnu::nothrow]] void svcSleepThread(int64_t ns);  // port 1912 (libnx's)
#endif

#include <rex/system/kernel_exact_rules.h>  // port 579
REXCVAR_DECLARE(bool, kernel_suspend_counts_exact);  // port 579 (xboxkrnl_threading.cpp)
REXCVAR_DECLARE(bool, kernel_suspend_counts_signed);  // port 978 (xboxkrnl_threading.cpp)

// asura-nx (v1.0.0), off by default (Asura's own layout): with the guest core layout (banjo_renut_core_layout), the
// main XThread raised to 0x30 (above the 0x3B workers and the timer queue, below the render thread 0x2C and audio), and
// the other guest threads spread round-robin over the layout's cores instead of all on its preferred core.
// ssasr-nx (2026-11-26; renut-ultimate's key): an unnamed guest thread named XT@<start address>#<id>, so
// switch_thread_cores / _priorities can place it by its start ("@XXXXXXXX=..."). false: XThread<id>, as before.
REXCVAR_DEFINE_BOOL(ssasr_thread_start_names, true, "Threading",
                    "An unnamed guest thread named XT@<start address>#<id> (switch_thread_cores / _priorities "
                    "entries \"@XXXXXXXX=...\" place it by its start); false: XThread<id>, as before");
// Port 1271 (MPayne3-nx, maafeu, 2026-12-26): rex/system/thread_name_rule.h.
REXCVAR_DEFINE_STRING(switch_thread_name_trampoline, "", "Threading",
                      "With ssasr_thread_start_names: the guest function (hexadecimal, as in the name XT@...) an engine starts "
                      "all its threads at; such a thread is named by the function its context's first word points to, so the "
                      "profile and switch_thread_cores / _priorities tell them apart (Max Payne 3's, RAGE: 82C65A78). Names "
                      "only; guest_thread_entry_cores still goes by the start address. Empty: by the start address")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 484 (pgr3-nx's 2026-12-01 hand-off, hardened 2026-12-02): XHostThread::Execute seeds its context's FPSCR.
REXCVAR_DEFINE_BOOL(pgr3_xhostthread_fpscr_host, true, "Threading",
                    "A host thread that runs guest code (an audio worker) starts its context's FPSCR from the host's "
                    "word, as a guest thread does (PGR3's audio worker stopped the PC build with C000008F without it). "
                    "false: left as made, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(asura_guest_main_priority_30, false, "Threading",
                    "Guest core layout: the main XThread at priority 0x30 (asura-nx). false: as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(asura_guest_workers_round_robin, false, "Threading",
                    "Guest core layout: the other guest threads' preferred cores taken in turn over the mask "
                    "(asura-nx). false: all on the layout's preferred core, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1006 (Enslaved-NX): XThread::BeforeCloseOfHandle says how.
REXCVAR_DEFINE_INT32(thread_self_close_min_age_ms, 0, "Threading",
                     "Enslaved-NX (Unreal Engine 3 games: 20): a guest thread that closes its own handle sooner than this many "
                     "ms after it began waits until then, once. Unreal's threads that delete themselves close their handle and "
                     "free their object at the end of their work, while the thread that made them may still have to read it "
                     "(a call to address 0 follows). 0 = no wait, as before: a change of timing, and only some games need it")
    .range(0, 1000);
#if REX_PLATFORM_SWITCH
// Port 998 (cars2-nx): rex_spin_hint below says how.
REXCVAR_DEFINE_INT32(switch_spin_hint_every, 1, "Kernel",
                     "Switch (cars2-nx; timing only; codegen's spin_hint_yield): one of this many spin-wait hints (db16cyc) "
                     "of a thread yields its core, the others are the CPU's own hint. For a game whose spin locks give many "
                     "hints between two looks (Cars 2: 100, use 100): every one a yield, they run into "
                     "switch_yield_backoff's 100 us sleeps, about 8 ms a look. 1 = every hint yields, as before: right for "
                     "a loop with one hint a look, which with more would keep its core that many looks longer")
    .range(1, 10000);
#endif
// Port 996 (clos2-nx): XThread::QueryPriority says how.
REXCVAR_DEFINE_BOOL(thread_query_guest_priority, true, "Threading",
                    "KeQueryBasePriorityThread, and the previous value KeSetBasePriorityThread returns, are the priority "
                    "the game set (0 at the start), as on the 360. false: the host thread's priority in the host's scale "
                    "(59 on the Switch), as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(ignore_thread_priorities, true, "Kernel",
                    "Ignores game-specified thread priorities");

REXCVAR_DEFINE_BOOL(ignore_thread_affinities, true, "Kernel",
                    "Ignores game-specified thread affinities");

// Port 531 (mw3-nx v1.0.1; rex/system/thread_cpu_rule.h): a guest thread made by a guest thread without a processor
// mask reports its parent's hardware thread, as the XDK says the console keeps it. Off by default: see the header.
REXCVAR_DEFINE_BOOL(mw3_thread_cpu_inherit, false, "Kernel",
                    "A guest thread created without a processor mask reports its creator's hardware thread "
                    "(KeGetCurrentProcessorNumber), as on the console, instead of the next of 0-5 in turn (Modern "
                    "Warfare 3's main thread on 4 overwrote memory). Changes every unpinned thread's number: for a game "
                    "that needs it, with kernel_main_thread_cpu0. false: in turn, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// sasrt-nx (2026-11-09; port 58): a guest thread's host stack, 16 MB (Xenia's) unless the key says less: on the Switch
// it is heap (SASRT's 31 guest threads at once held ~500 MB). The profiler's thread lines give each thread's deepest
// sampled stack (switch_profile_stacks) to choose from: measure a game before lowering it. threading_posix.cpp pools
// stacks of this size and more.
// renut-ultimate (2026-11-12, port 112, the user's choice: "8mb is meant to be a good trade off for the base"): 8 MB by
// default, half the heap a guest thread held (SASRT's 31 threads at once: ~250 MB instead of ~500). A game that needs
// more (a deep recursion: its deepest sampled stack near 8 MB) sets 16, Xenia's, in its toml.
REXCVAR_DEFINE_INT32(switch_guest_stack_mb, 8, "Threading",
                     "The host stack of each guest thread, in MB (8 by default, the base's trade-off; 16 as Xenia for a "
                     "game that needs more; heap on the Switch). Lower only after the profiler's deepest sampled stack "
                     "says so, with a wide margin")
    .range(2, 64)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
static size_t GuestHostStackBytes() {
  static const size_t bytes = size_t(REXCVAR_GET(switch_guest_stack_mb)) << 20;
  return bytes;
}

// Port 1227 (rex/thread/zero_sleep_rule.h). Off: the wait's timing changes, and a loop that has work between its sleeps gets longer.
REXCVAR_DEFINE_INT32(guest_alertable_zero_sleep_us, 0, "Threading",
                     "A thread that calls an alertable sleep of zero again and again (SleepEx(0, TRUE) in a waiting loop) sleeps "
                     "this many microseconds each time from the second on, an APC wakes it at once. 0 (the default): it gets its "
                     "answer at once and takes the whole core, as before. fh1-nx uses 200 for its render thread. At most 1000")
    .range(0, 1000)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// gears-nx (2026-11-20): guest threads placed by their entry point. Their names (XThread<id>) change from run to run,
// so switch_thread_cores cannot name them; their start addresses do not. Each guest thread logs its start address as
// it starts (to find the one to place: match its name with the profiler's thread lines of the same run) and takes the
// mask listed for it here, set by the thread itself (no svcSetThreadCoreMask on another thread: port 103). A mask with
// core 3 (the system's core) is taken only by a thread at the game threads' 0x3B or lower (a larger number).
REXCVAR_DEFINE_STRING(guest_thread_entry_cores, "", "Threading",
                      "Host core masks for guest threads by their entry point, taken as each starts: a comma-separated "
                      "list of ADDRESS=MASK in hex (bits 0-3 = cores 0-3, within the process's; the highest core "
                      "preferred). Example: \"829D1000=0xF\". Empty: no change")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
#if REX_PLATFORM_SWITCH
namespace {
struct EntryCores {
  uint32_t address;
  uint32_t mask;
};
const std::vector<EntryCores>& GuestEntryCores() {
  static const std::vector<EntryCores> table = [] {
    std::vector<EntryCores> t;
    const std::string spec = REXCVAR_GET(guest_thread_entry_cores);
    size_t at = 0;
    while (at < spec.size()) {
      size_t end = spec.find(',', at);
      if (end == std::string::npos) end = spec.size();
      const std::string item = spec.substr(at, end - at);
      const size_t eq = item.find('=');
      if (eq != std::string::npos) {
        const uint32_t address = uint32_t(std::strtoul(item.substr(0, eq).c_str(), nullptr, 16));
        const uint32_t mask = uint32_t(std::strtoul(item.substr(eq + 1).c_str(), nullptr, 16)) & 0xF;
        if (address && mask) t.push_back({address, mask});
      }
      at = end + 1;
    }
    return t;
  }();
  return table;
}
void PlaceGuestThreadByEntry(const std::string& name, uint32_t entry) {
  uint32_t mask = 0;
  for (const EntryCores& e : GuestEntryCores())
    if (e.address == entry) mask = e.mask;
  if (!mask) {
    // Port 455 (2026-11-30): the first 64 a run (a game that keeps starting threads wrote one line each).
    static std::atomic<uint32_t> logged{0};
    if (logged.fetch_add(1, std::memory_order_relaxed) < 64)
      REXLOG_INFO("[threads] guest thread {} starts at {:08X}", name, entry);
    return;
  }
  const int priority = RexSwitchCurrentThreadPriority();
  const int preferred = 31 - __builtin_clz(mask);
  const bool ok = (!(mask & 0x8) || priority >= 0x3B) && RexSwitchSetCurrentThreadCores(preferred, mask);
  REXLOG_INFO("[threads] guest thread {} starts at {:08X}: cores {:#x} preferring {} {} (priority {:#x}; "
              "guest_thread_entry_cores)", name, entry, mask, preferred, ok ? "taken" : "not taken", priority);
}
}  // namespace
#endif

#if REX_PLATFORM_SWITCH
namespace {
// banjo-nx (2026-10-20, from sa2-nx, RexSetGuestThreadCoreLayout): the guest threads' cores besides the main thread's (0: the
// process's, as before), and the preferred one among them, for the threads created from then on.
std::atomic<uint32_t> g_guest_core_mask{0};
std::atomic<int32_t> g_guest_core_preferred{-1};
// bejeweled3-nx (2026-10-22, RexSetGuestThreadCoresAtStart): the core the guest main thread pins itself to when it
// starts (-1: none).
std::atomic<int32_t> g_guest_main_core{-1};
// dishonored-nx (sa2-nx's, 2026-10-20; port 103): each guest thread applies RexSetGuestThreadCoreLayout's layout itself:
// the layout's generation (0: none set), and per thread the generation it applied and what it is (0 not a guest thread,
// 1 the main thread, 2 another guest thread).
// (Port 1911: the generation a thread applied is its OwnLine's layout_applied.)
thread_local uint8_t t_guest_kind = 0;
thread_local bool t_layout_locked = false;  // asura-nx
}  // namespace
#endif

// culdcept-nx (2026-11-19): the guest wait hook (SetGuestWaitHook, ApplyGuestCoreLayoutAtWait) and whether this
// thread is a game thread that runs it.
static std::atomic<void (*)()> g_guest_wait_hook{nullptr};
// Port 1822: SetGuestSuspendHook's.
static std::atomic<void (*)(bool (*)(void*, bool, const void*), void*)> g_guest_suspend_hook{nullptr};
void rex::system::SetGuestSuspendHook(void (*hook)(bool (*stop)(void* arg, bool last, const void* taken), void* arg)) {
  g_guest_suspend_hook.store(hook, std::memory_order_release);
}
static thread_local bool t_guest_wait_hook_ok = false;

// renut-ultimate (2026-11-16, port 144; tw2de_nx's rex_spin_hint of 2026-10-22): the Xenon's spin-wait hints with the
// codegen option spin_hint_yield (off by default; rex/ppc/context.h). The base's yield: on the Switch MaybeYield, whose
// backoff (switch_yield_backoff) turns a long run of them into short sleeps, so a spinning thread gives its core to the
// one it waits for.
// Port 998 (cars2-nx, Bizzerowasnotavailable, 2026-12-26; switch_spin_hint_every): one hint in N yields. A spin lock with 100
// hints between two looks (Cars 2's, 0x822F59B0) made 100 yields a look, which the backoff took for a polling loop: 84 of
// them slept 100 us, 8 ms for half a microsecond on the 360. 1 (as before) for a loop with one hint a look, Katamari's.
extern "C" void rex_spin_hint(void) {
#if REX_PLATFORM_SWITCH
  const int32_t every = REXCVAR_GET(switch_spin_hint_every);
  if (every > 1) [[unlikely]] {
    thread_local uint32_t hints = 0;
    if (!rex::thread::SpinHintYields(hints, uint32_t(every))) {
      __asm__ __volatile__("yield");
      return;
    }
  }
#endif
  rex::thread::MaybeYield();
}

// Port 424 (2026-11-30; Theft4-NX's guest thread start hook, its U20 commit 0216cef0): the app sees each XThread once,
// on that thread, before its guest code runs (XThread::Execute): entry and context are the start address and parameter
// as the guest created the thread, base the guest memory, name the XThread's name so far, game_cpu the hardware thread
// the game asked for (0-5, active_cpu). Theft4's app names and places GTA IV's threads by entry there. This weak
// empty definition stands in when the app defines none (as port 258's RenutCountShownFrame in display_sync.cpp: a
// weak definition links with lld-link on the PC and with ld on the Switch, where an undefined weak reference would
// not be safe on the PC's COFF), so the base and every app without one run as before: one empty call a thread start.
// An app overrides it with its own extern "C" definition of the same signature (Theft4's links unchanged).
extern "C" void RexAppGuestThreadStarting(uint32_t entry, uint32_t context, uint8_t* base, const char* name,
                                          uint32_t game_cpu);
extern "C" __attribute__((weak)) void RexAppGuestThreadStarting(uint32_t, uint32_t, uint8_t*, const char*, uint32_t) {}

namespace rex::system {

const uint32_t XAPC::kSize;
const uint32_t XAPC::kDummyKernelRoutine;
const uint32_t XAPC::kDummyRundownRoutine;

using namespace rex::literals;

uint32_t next_xthread_id_ = 0;

XThread::XThread(KernelState* kernel_state)
    : XObject(kernel_state, kObjectType), guest_thread_(true) {}

XThread::XThread(KernelState* kernel_state, uint32_t stack_size, uint32_t xapi_thread_startup,
                 uint32_t start_address, uint32_t start_context, uint32_t creation_flags,
                 bool guest_thread, bool main_thread, uint32_t guest_process)
    : XObject(kernel_state, kObjectType),
      thread_id_(++next_xthread_id_),
      guest_thread_(guest_thread),
      main_thread_(main_thread),
      apc_lock_old_irql_(0) {
  creation_params_.stack_size = stack_size;
  creation_params_.xapi_thread_startup = xapi_thread_startup;
  creation_params_.start_address = start_address;
  creation_params_.start_context = start_context;

  // top 8 bits = processor ID (or 0 for default)
  // bit 0 = 1 to create suspended
  creation_params_.creation_flags = creation_flags;
  creation_params_.guest_process = guest_process;

  // Adjust stack size - min of 16k.
  if (creation_params_.stack_size < 16 * 1024) {
    creation_params_.stack_size = 16 * 1024;
  }

  if (!guest_thread_) {
    host_object_ = true;
  }

  // The kernel does not take a reference. We must unregister in the dtor.
  kernel_state_->RegisterThread(this);
}

XThread::~XThread() {
  if (thread_state_) rex::trail::ThreadEnds(thread_state_->context());  // port 779 (one that never reached Exit)
  if (thread_state_) rex::runahead::ThreadEnds(thread_state_->context());  // T14
  if (thread_state_) rex::helper_rest::ThreadEnds(thread_state_->context());  // port 1733
  if (main_fiber_) {
    main_fiber_->Destroy();
    main_fiber_ = nullptr;
  }

  // Unregister first to prevent lookups while deleting.
  kernel_state_->UnregisterThread(this);

  thread_.reset();

  kernel_state_->memory()->SystemHeapFree(scratch_address_);
  kernel_state_->memory()->SystemHeapFree(tls_static_address_);
  kernel_state_->memory()->SystemHeapFree(pcr_address_);
  FreeStack();

  if (thread_) {
    // TODO(benvanik): platform kill
    REXSYS_ERROR("Thread disposed without exiting");
  }
}

}  // namespace rex::system
#if defined(__SWITCH__) && defined(__aarch64__)
// Port 1911 (rex/thread/own_line.h). `used`: Own()'s assembly names it, which the compiler does not see.
[[gnu::used]] REX_IN_PROGRAM constinit thread_local rex::thread::OwnLine rex::thread::t_own_line;
#endif
namespace rex::system {
#if REX_PLATFORM_SWITCH
REX_IN_PROGRAM std::atomic<uint32_t> g_guest_layout_gen{0};  // port 103 (port 1911: seen by GuestCoreLayoutAtWait)
#endif

// Port 1227: an alertable sleep of zero (XThread::Delay).
static rex::thread::SleepResult AlertableZeroSleep() {
  static const int64_t wanted = REXCVAR_GET(guest_alertable_zero_sleep_us);
  if (wanted <= 0)
    return rex::thread::AlertableSleep(std::chrono::microseconds(0));
  static thread_local rex::thread::ZeroSleepRule rule;
  const auto now_us = [] {
    return int64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
  };
  const auto result = rex::thread::AlertableSleep(std::chrono::microseconds(rule.Sleep(now_us(), wanted)));
  rule.Done(now_us());
  return result;
}

namespace {

XThread* GetBoundCurrentXThread() {
  return rex::thread::Own().xthread;
}

}  // namespace

bool XThread::IsInThread() {
  return GetBoundCurrentXThread() != nullptr;
}

bool XThread::IsInThread(XThread* other) {
  return GetBoundCurrentXThread() == other;
}

XThread* XThread::GetCurrentThread() {
  XThread* thread = GetBoundCurrentXThread();
  if (!thread) {
    assert_always("Attempting to use kernel stuff from a non-kernel thread");
  }
  return thread;
}

void XThread::CheckTitleTermination() {
  XThread* self = GetBoundCurrentXThread();
  if (self && self->is_guest_thread() && self->is_running() &&
      self->kernel_state()->is_terminating_title()) {
    // Unwind cleanly at this safe point. Does not return.
    self->Exit(0);
  }
}

uint32_t XThread::GetCurrentThreadHandle() {
  XThread* thread = XThread::GetCurrentThread();
  return thread->handle();
}

uint32_t XThread::GetCurrentThreadId() {
  XThread* thread = XThread::GetCurrentThread();
  return thread->guest_object<X_KTHREAD>()->thread_id;
}

uint32_t XThread::GetLastError() {
  XThread* thread = XThread::GetCurrentThread();
  return thread->last_error();
}

void XThread::SetLastError(uint32_t error_code) {
  XThread* thread = XThread::GetCurrentThread();
  thread->set_last_error(error_code);
}

uint32_t XThread::last_error() {
  return guest_object<X_KTHREAD>()->last_error;
}

void XThread::set_last_error(uint32_t error_code) {
  guest_object<X_KTHREAD>()->last_error = error_code;
}

void XThread::set_name(const std::string_view name) {
  std::lock_guard<std::mutex> lock(thread_lock_);
  thread_name_ = fmt::format("{} ({:08X})", name, handle());

  if (thread_) {
    // May be getting set before the thread is created.
    // One the thread is ready it will handle it.
    thread_->set_name(thread_name_);
  }
}

static uint8_t next_cpu = 0;
static uint8_t GetFakeCpuNumber(uint8_t proc_mask) {
  // NOTE: proc_mask is logical processors, not physical processors or cores.
  if (!proc_mask) {
    next_cpu = (next_cpu + 1) % 6;
    return next_cpu;  // is this reasonable?
    // TODO(Triang3l): Does the following apply here?
    // https://docs.microsoft.com/en-us/windows/win32/dxtecharts/coding-for-multiple-cores
    // "On Xbox 360, you must explicitly assign software threads to a particular
    //  hardware thread by using XSetThreadProcessor. Otherwise, all child
    //  threads will stay on the same hardware thread as the parent."
  }
  assert_false(proc_mask & 0xC0);

  uint8_t cpu_number = 7 - rex::lzcnt(proc_mask);
  assert_true(1 << cpu_number == proc_mask);
  assert_true(cpu_number < 6);
  return cpu_number;
}

// pokersmash-nx (kernel_main_thread_cpu0, kernel_state.cpp's PrepareModuleLaunch): the main thread given hardware
// thread 0 leaves the round-robin where it would have been, so no other thread's number changes.
void XThread::SkipFakeCpuNumber() { (void)GetFakeCpuNumber(0); }

void XThread::InitializeGuestObject() {
  auto guest_thread = guest_object<X_KTHREAD>();
  uint32_t guest_ptr = guest_object();

  guest_thread->header.type = 6;  // ThreadObject
  guest_thread->suspend_count = (creation_params_.creation_flags & X_CREATE_SUSPENDED) ? 1 : 0;

  // Self-referencing pointers for wait timeout timer/block
  guest_thread->unk_10 = guest_ptr + 0x010;
  guest_thread->unk_14 = guest_ptr + 0x010;

  guest_thread->wait_timeout_block.wait_list_entry.flink_ptr = guest_ptr + 0x20;
  guest_thread->wait_timeout_block.wait_list_entry.blink_ptr = guest_ptr + 0x20;
  guest_thread->wait_timeout_block.thread = guest_ptr;
  guest_thread->wait_timeout_block.object = guest_ptr + 0x18;
  guest_thread->wait_timeout_block.wait_result_xstatus = 0x0100;
  guest_thread->wait_timeout_block.wait_type = 0x0201;

  guest_thread->stack_base = stack_base_;
  guest_thread->stack_limit = stack_limit_;
  guest_thread->stack_kernel = stack_base_ - 240;
  guest_thread->tls_address = tls_dynamic_address_;
  guest_thread->thread_state = 0;

  // Initialize APC lists (kernel + user mode)
  guest_thread->apc_lists[0].Initialize(memory());
  guest_thread->apc_lists[1].Initialize(memory());

  // Set process pointer - use guest_process if provided, else default to title process.
  uint32_t process_ptr = creation_params_.guest_process
                             ? creation_params_.guest_process
                             : kernel_state_->process_info_block_address();
  guest_thread->process = process_ptr;
  guest_thread->may_queue_apcs = 1;

  // Set PRCB pointers (derived from this thread's PCR).
  uint32_t kpcrb = pcr_address_ + offsetof(X_KPCR, prcb_data);
  guest_thread->a_prcb_ptr = kpcrb;
  guest_thread->another_prcb_ptr = kpcrb;

  // PPCContext for spinlock helpers (valid before thread runs; r13 set at construction).
  auto* ctx = thread_state_->context();

  // Set per-thread process type and link into process thread list.
  if (process_ptr) {
    auto target_process = memory()->TranslateVirtual<X_KPROCESS*>(process_ptr);
    guest_thread->process_type = target_process->process_type;
    guest_thread->process_type_dup = target_process->process_type;

    auto old_irql =
        kernel::xboxkrnl::xeKeKfAcquireSpinLock(ctx, &target_process->thread_list_spinlock);
    util::XeInsertTailList(&target_process->thread_list, &guest_thread->process_threads, memory());
    target_process->thread_count = target_process->thread_count + 1;
    kernel::xboxkrnl::xeKeKfReleaseSpinLock(ctx, &target_process->thread_list_spinlock, old_irql);
  } else {
    guest_thread->process_type = X_PROCTYPE_USER;
    guest_thread->process_type_dup = X_PROCTYPE_USER;
  }

  guest_thread->msr_mask = 0xFDFFD7FF;
  // current_cpu is expected to be initialized externally via SetActiveCpu.
  guest_thread->stack_alloc_base = stack_base_;
  guest_thread->create_time = chrono::Clock::QueryGuestSystemTime();

  // Initialize timer_list as self-referencing
  guest_thread->timer_list.flink_ptr = guest_ptr + offsetof(X_KTHREAD, timer_list);
  guest_thread->timer_list.blink_ptr = guest_ptr + offsetof(X_KTHREAD, timer_list);

  guest_thread->thread_id = thread_id_;
  guest_thread->start_address = creation_params_.start_address;

  // Initialize unk_154 list as self-referencing
  guest_thread->unk_154.flink_ptr = guest_ptr + offsetof(X_KTHREAD, unk_154);
  guest_thread->unk_154.blink_ptr = guest_ptr + offsetof(X_KTHREAD, unk_154);

  guest_thread->last_error = 0;
  guest_thread->creation_flags = creation_params_.creation_flags;
  guest_thread->unk_17C = 1;
}

bool XThread::AllocateStack(uint32_t size) {
  auto heap = memory()->LookupHeap(kStackAddressRangeBegin);

  auto alignment = heap->page_size();
  auto padding = heap->page_size() * 2;  // Guard page size * 2
  size = rex::round_up(size, alignment);
  auto actual_size = size + padding;

  uint32_t address = 0;
  if (!heap->AllocRange(kStackAddressRangeBegin, kStackAddressRangeEnd, actual_size, alignment,
                        memory::kMemoryAllocationReserve | memory::kMemoryAllocationCommit,
                        memory::kMemoryProtectRead | memory::kMemoryProtectWrite, memory::StacksTopDown(),
                        &address)) {  // port 994
    return false;
  }

  stack_alloc_base_ = address;
  stack_alloc_size_ = actual_size;
  stack_limit_ = address + (padding / 2);
  stack_base_ = stack_limit_ + size;

  // Initialize the stack with junk
  memory()->Fill(stack_alloc_base_, actual_size, 0xBE);

  // Setup the guard pages
  heap->Protect(stack_alloc_base_, padding / 2, memory::kMemoryProtectNoAccess);
  heap->Protect(stack_base_, padding / 2, memory::kMemoryProtectNoAccess);

  return true;
}

void XThread::FreeStack() {
  if (stack_alloc_base_) {
    auto heap = memory()->LookupHeap(kStackAddressRangeBegin);
    heap->Release(stack_alloc_base_);

    stack_alloc_base_ = 0;
    stack_alloc_size_ = 0;
    stack_base_ = 0;
    stack_limit_ = 0;
  }
}

#if REX_PLATFORM_SWITCH
namespace {

// Horizon only time-slices threads at the preemption priority, 0x3B; every
// other priority is cooperative, and a thread that never blocks keeps its core
// from every other thread of the same or lower priority. Recompiled guest code
// spin-waits constantly, so guest threads run at 0x3B and host service threads
// above it (a lower number), able to preempt the spinners: audio first, then
// the GPU and the kernel's own workers. This is the scheme MarathonRecomp-NX
// ships with. Host threads are told apart by the name their owner gives them
// before Create.
int SwitchPriorityFor(bool guest_thread, std::string_view name) {
  if (guest_thread) {
    return REX_SWITCH_PRIO_GUEST;
  }
  // set_name stores the name with the handle appended ("Audio Worker (F8000014)"),
  // so the prefix is compared. With an exact comparison the Audio Worker and the
  // XMA Decoder stayed at the presentation priority (0x2C) instead of the audio one
  // (0x2B), as rex_profile.log showed on the console.
  if (name.starts_with("Audio Worker") || name.starts_with("XMA Decoder")) {
    return REX_SWITCH_PRIO_AUDIO;
  }
  return REX_SWITCH_PRIO_PRESENT;  // GPU Commands, GPU VSync, Kernel Dispatch
}

}  // namespace
#endif

X_STATUS XThread::Create() {
  // Thread kernel object.
  if (!CreateNative<X_KTHREAD>()) {
    REXSYS_WARN("Unable to allocate thread object");
    return X_STATUS_NO_MEMORY;
  }

  // Allocate a stack.
  if (!AllocateStack(creation_params_.stack_size)) {
    return X_STATUS_NO_MEMORY;
  }

  // Allocate thread scratch.
  // This is used by interrupts/APCs/etc so we can round-trip pointers through.
  scratch_size_ = 4 * 16;
  scratch_address_ = memory()->SystemHeapAlloc(scratch_size_);

  // Allocate TLS block.
  // Games will specify a certain number of 4b slots that each thread will get.
  xex2_opt_tls_info* tls_header = nullptr;
  auto module = kernel_state_->GetExecutableModule();
  if (module) {
    module->GetOptHeader(XEX_HEADER_TLS_INFO, &tls_header);
  }

  const uint32_t kDefaultTlsSlotCount = 1024;
  uint32_t tls_slots = kDefaultTlsSlotCount;
  uint32_t tls_extended_size = 0;
  if (tls_header && tls_header->slot_count) {
    tls_slots = tls_header->slot_count;
    tls_extended_size = tls_header->data_size;
  }

  // Allocate both the slots and the extended data.
  // Some TLS is compiled with the binary (declspec(thread)) vars. The game
  // will directly access those through 0(r13).
  uint32_t tls_slot_size = tls_slots * 4;
  tls_total_size_ = tls_slot_size + tls_extended_size;
  tls_static_address_ = memory()->SystemHeapAlloc(tls_total_size_);
  tls_dynamic_address_ = tls_static_address_ + tls_extended_size;
  if (!tls_static_address_) {
    REXSYS_WARN("Unable to allocate thread local storage block");
    return X_STATUS_NO_MEMORY;
  }

  // Zero all of TLS.
  memory()->Fill(tls_static_address_, tls_total_size_, 0);
  if (tls_extended_size) {
    // If game has extended data, copy in the default values.
    assert_not_zero(tls_header->raw_data_address);
    memory()->Copy(tls_static_address_, tls_header->raw_data_address, tls_header->raw_data_size);
  }

  // Allocate thread state block from heap.
  // https://web.archive.org/web/20170704035330/https://www.microsoft.com/msj/archive/S2CE.aspx
  // This is set as r13 for user code and some special inlined Win32 calls
  // (like GetLastError/etc) will poke it directly.
  // We try to use it as our primary store of data just to keep things all
  // consistent.
  // 0x000: pointer to tls data
  // 0x100: pointer to TEB(?)
  // 0x10C: Current CPU(?)
  // 0x150: if >0 then error states don't get set (DPC active bool?)
  // TEB:
  // 0x14C: thread id
  // 0x160: last error
  // So, at offset 0x100 we have a 4b pointer to offset 200, then have the
  // structure.
  pcr_address_ = memory()->SystemHeapAlloc(0x2D8);
  if (!pcr_address_) {
    REXSYS_WARN("Unable to allocate thread state block");
    return X_STATUS_NO_MEMORY;
  }

  // Create thread state - needed for interrupt callbacks and kernel exports
  thread_state_ =
      std::make_unique<runtime::ThreadState>(thread_id_, stack_base_, pcr_address_, memory());

  REXSYS_NOISY_DEBUG("XThread{:08X} ({:X}) Stack: {:08X}-{:08X}", handle(), thread_id_,
                     stack_limit_, stack_base_);

  const uint8_t proc_mask = static_cast<uint8_t>(creation_params_.creation_flags >> 24);
  // Port 531 (mw3_thread_cpu_inherit, off): no mask, made by a guest thread: the parent's number (this runs on the
  // parent's thread). Otherwise, and for anything the rule refuses, the mask or the next in turn as before.
  static std::atomic<int8_t> inherit_on_slot{0};  // port 1178
  const bool inherit_on = ::rex::LatchedFlag(inherit_on_slot, [] { return bool(REXCVAR_GET(mw3_thread_cpu_inherit)); });
  int inherited = -1;
  if (inherit_on && guest_thread_ && !proc_mask) [[unlikely]] {
    XThread* parent = XThread::IsInThread() ? XThread::GetCurrentThread() : nullptr;
    inherited = InheritedThreadCpu(true, proc_mask, parent && parent->is_guest_thread(),
                                   parent ? uint32_t(parent->active_cpu()) : kGuestHardwareThreads);
    static std::atomic<uint32_t> logged{0};
    if (inherited >= 0 && logged.fetch_add(1, std::memory_order_relaxed) < 16)
      REXSYS_INFO("[threads] mw3_thread_cpu_inherit: thread {:X} on hardware thread {} (its creator's)", thread_id_,
                  inherited);
  }
  uint8_t cpu_index = inherited >= 0 ? static_cast<uint8_t>(inherited) : GetFakeCpuNumber(proc_mask);

  // Initialize the KTHREAD object.
  InitializeGuestObject();

  X_KPCR* pcr = memory()->TranslateVirtual<X_KPCR*>(pcr_address_);

  pcr->tls_ptr = tls_static_address_;
  pcr->pcr_ptr = pcr_address_;
  pcr->prcb_data.current_thread = guest_object();
  pcr->prcb = pcr_address_ + offsetof(X_KPCR, prcb_data);
  pcr->host_stash = reinterpret_cast<uint64_t>(thread_state_->context());
  pcr->current_irql = 0;

  pcr->stack_base_ptr = stack_base_;
  pcr->stack_end_ptr = stack_limit_;

  pcr->prcb_data.dpc_active = 0;

  // Always retain when starting - the thread owns itself until exited.
  RetainHandle();

  rex::thread::Thread::CreationParameters params;
  params.stack_size = GuestHostStackBytes();  // Allocate a big host stack (port 58: switch_guest_stack_mb).
  params.create_suspended = true;
  thread_ = rex::thread::Thread::Create(params, [this]() {
    rex::initialize_seh_thread();
#if REX_PLATFORM_SWITCH
    std::string initial_name;
    {
      std::lock_guard<std::mutex> lock(thread_lock_);
      initial_name = thread_name_;
    }
    RexSwitchSetCurrentThreadPriority(SwitchPriorityFor(guest_thread_, initial_name));
    // banjo-nx (2026-10-27): with four cores granted, the audio threads go to the system core (NetherSX2_nx's
    // layout: threading_switch.h, banjo_system_core), at the same priority (0x2B; the output thread is above them).
    // (The XMA Decoder only with banjo_system_core_xma: the first four-core console run had core 3 full.)
    if (!guest_thread_ && (std::string_view(initial_name).starts_with("Audio Worker") ||
                           (std::string_view(initial_name).starts_with("XMA Decoder") && RexSwitchSystemCoreXma()))) {
      (void)RexSwitchMoveCurrentThreadToSystemCore(REX_SWITCH_PRIO_AUDIO);
    }
    // banjo-nx (2026-10-20, from sa2-nx): known to the pthread layer by its kernel handle, so another thread can set its cores
    // (RexSetGuestThreadCoreLayout: the registry was empty, and setting another thread's mask failed quietly).
    RexSwitchRegisterCurrentThread();
    // banjo-nx (2026-10-20, from sa2-nx): a guest thread made after the layout was set takes the other guest threads' cores.
    if (guest_thread_ && !main_thread_) {
      rex::thread::Own().layout_applied = g_guest_layout_gen.load(std::memory_order_acquire);  // dishonored-nx (port 103): applied here
      const uint32_t mask = g_guest_core_mask.load(std::memory_order_acquire);
      if (mask)
        RexSwitchSetCurrentThreadMask(g_guest_core_preferred.load(std::memory_order_relaxed), mask);
    }
    // bejeweled3-nx (2026-10-22): the guest main thread takes its own core, set by itself as it starts (no thread is
    // moved while it runs: RexSetGuestThreadCoreLayout's way of moving them hung Peggle and Banjo on the console).
    if (guest_thread_ && main_thread_) {
      const int32_t core = g_guest_main_core.load(std::memory_order_acquire);
      if (core >= 0) RexSwitchSetCurrentThreadMask(core, uint64_t(1) << core);
    }
    t_guest_kind = guest_thread_ ? (main_thread_ ? 1 : 2) : 0;  // dishonored-nx (port 103): ApplyGuestCoreLayoutAtWait
#endif
    t_guest_wait_hook_ok = guest_thread_;  // culdcept-nx: game threads run the wait hook (SetGuestWaitHook)
    runtime::ThreadState::Bind(thread_state_.get());

    // Set thread ID override. This is used by logging.
    rex::thread::set_current_thread_id(handle());

    std::string active_name;
    {
      std::lock_guard<std::mutex> lock(thread_lock_);
      active_name = thread_name_;
    }
    // Set name immediately, if we have one.
    thread_->set_name(active_name);

    PROFILE_THREAD_ENTER(active_name.c_str());
    PROFILE_THREAD_CREATED();

    // Execute user code.
    rex::thread::Own().xthread = this;
    running_ = true;
    Execute();
    running_ = false;
    rex::thread::Own().xthread = nullptr;

    PROFILE_THREAD_EXITED();
    PROFILE_THREAD_EXIT();

#if REX_PLATFORM_SWITCH
    RexSwitchUnregisterCurrentThread();  // banjo-nx (2026-10-20, from sa2-nx): see RexSwitchRegisterCurrentThread above
#endif

    // Release the self-reference to the thread.
    ReleaseHandle();
  });

  if (!thread_) {
    // TODO(benvanik): translate error?
    REXSYS_ERROR("CreateThread failed");
    return X_STATUS_NO_MEMORY;
  }

  // Set the thread name based on host ID (for easier debugging).
  if (thread_name_.empty()) {
    // ssasr-nx (2026-11-26): the start address in the name, so switch_thread_cores / switch_thread_priorities can place
    // an unnamed guest thread by it ("@XXXXXXXX=..."); first, because the Switch keeps a thread's first 15 characters
    // (threading_posix.cpp set_name). The log names each such thread once.
    if (REXCVAR_GET(ssasr_thread_start_names)) {
      // Port 1271 (MPayne3-nx): by the thread's own function where the engine starts them all at one.
      static const uint32_t trampoline =
          uint32_t(std::strtoul(REXCVAR_GET(switch_thread_name_trampoline).c_str(), nullptr, 16));
      const uint32_t named_by = ThreadNameStart(
          trampoline, creation_params_.start_address, creation_params_.start_context,
          [this](uint32_t address, uint32_t* word) {
            auto* heap = memory()->LookupHeap(address);
            uint32_t protect = 0;
            if (!heap || !heap->QueryProtect(address, &protect) || !(protect & memory::kMemoryProtectRead))
              return false;
            *word = memory::load_and_swap<uint32_t>(memory()->TranslateVirtual(address));
            return true;
          },
          [this](uint32_t address) {
            auto* dispatcher = kernel_state_->function_dispatcher();
            return dispatcher && dispatcher->GetFunction(address) != nullptr;
          });
      set_name(fmt::format("XT@{:08X}#{:04X}", named_by, thread_->system_id()));
      REXSYS_INFO("[threads] guest thread {} starts at {:08X} (xapi startup {:08X})", thread_name_,
                  creation_params_.start_address, creation_params_.xapi_thread_startup);
    } else {
      set_name(fmt::format("XThread{:04X}", thread_->system_id()));
    }
  }

#if !REX_PLATFORM_SWITCH
  // On Switch the scheme in SwitchPriorityFor decides instead: this value would
  // reach svcSetThreadPriority as 0 or 1, outside an application's range.
  if (creation_params_.creation_flags & 0x60) {
    thread_->set_priority(creation_params_.creation_flags & 0x20 ? 1 : 0);
  }
#endif

  // Assign the newly created thread to the logical processor, and also set up
  // the current CPU in KPCR and KTHREAD.
  SetActiveCpu(cpu_index);

  // TODO(tomc): do we need thread notifications (related to processor thread management)?

  if ((creation_params_.creation_flags & X_CREATE_SUSPENDED) == 0) {
    // Start the thread now that we're all setup.
    thread_->Resume();
  }

  return X_STATUS_SUCCESS;
}

X_STATUS XThread::Exit(int exit_code) {
  // This may only be called on the thread itself.
  assert_true(XThread::GetCurrentThread() == this);
  // Keep the object alive until Thread::Exit transitions the host thread
  // into pthread_exit. Otherwise ReleaseHandle below may delete `this`
  // while this method is still running.
  auto self = retain_object(this);
  rex::trail::ThreadEnds(thread_state_->context());  // port 779
  rex::runahead::ThreadEnds(thread_state_->context());  // T14
  rex::helper_rest::ThreadEnds(thread_state_->context());  // port 1733

  // Mark as terminated before running down APCs.
  auto kthread = guest_object<X_KTHREAD>();
  kthread->terminated = 1;

  // TODO(benvanik): dispatch events? waiters? etc?
  RundownAPCs();

  // Set exit code.
  X_KTHREAD* thread = guest_object<X_KTHREAD>();
  thread->header.signal_state = 1;
  thread->exit_status = exit_code;

  // Unlink thread from process thread list.
  uint32_t process_guest = thread->process;
  if (process_guest) {
    auto* ctx = thread_state_->context();
    auto kprocess = memory()->TranslateVirtual<X_KPROCESS*>(process_guest);
    auto old_irql = kernel::xboxkrnl::xeKeKfAcquireSpinLock(ctx, &kprocess->thread_list_spinlock);
    util::XeRemoveEntryList(&thread->process_threads, memory());
    kprocess->thread_count = kprocess->thread_count - 1;
    kernel::xboxkrnl::xeKeKfReleaseSpinLock(ctx, &kprocess->thread_list_spinlock, old_irql);
  }

  kernel_state_->OnThreadExit(this);

  // TODO(tomc): do we need thread notifications (related to processor thread management)?

  // The guest stack belongs to the thread's execution lifetime, not the handle
  // lifetime. Games can keep thread handles after exit; holding the stack until
  // object destruction leaks the reserved stack range and eventually makes
  // ExCreateThread fail even though the old threads are no longer running.
  FreeStack();

  // NOTE: unless PlatformExit fails, expect it to never return!
  rex::thread::Own().xthread = nullptr;
  PROFILE_THREAD_EXIT();

  running_ = false;
  ReleaseHandle();

  // NOTE: this does not return!
  rex::thread::Thread::Exit(exit_code);
  return X_STATUS_SUCCESS;
}

X_STATUS XThread::Terminate(int exit_code) {
  // TODO(benvanik): inform the profiler that this thread is exiting.
  rex::trail::ThreadEnds(thread_state_->context());  // port 779
  rex::runahead::ThreadEnds(thread_state_->context());  // T14
  rex::helper_rest::ThreadEnds(thread_state_->context());  // port 1733

  // Set exit code.
  X_KTHREAD* thread = guest_object<X_KTHREAD>();
  thread->header.signal_state = 1;
  thread->exit_status = exit_code;

  // TODO(tomc): do we need thread notifications (related to processor thread management)?

  running_ = false;
  if (XThread::IsInThread(this)) {
    // Same lifetime rule as Exit: don't allow ReleaseHandle to destroy
    // the thread object before Thread::Exit reaches pthread_exit.
    auto self = retain_object(this);
    FreeStack();
    ReleaseHandle();
    rex::thread::Thread::Exit(exit_code);
  } else {
    thread_->Terminate(exit_code);
    FreeStack();
    ReleaseHandle();
  }

  return X_STATUS_SUCCESS;
}

void XThread::Execute() {
  REXSYS_NOISY_DEBUG("Execute thid {} (handle={:08X}, '{}', native={:08X})", thread_id_, handle(),
                     thread_name_, thread_->system_id());

  // Let the kernel know we are starting.
  kernel_state_->OnThreadExecute(this);

  // Dispatch any APCs that were queued before the thread was created first.
  DeliverAPCs();

  uint32_t address;
  std::vector<uint64_t> args;
  bool want_exit_code;
  int exit_code = 0;

  // If a XapiThreadStartup value is present, we use that as a trampoline.
  // Otherwise, we are a raw thread.
  if (creation_params_.xapi_thread_startup) {
    address = creation_params_.xapi_thread_startup;
    args.push_back(creation_params_.start_address);
    args.push_back(creation_params_.start_context);
    want_exit_code = false;
  } else {
    // Run user code.
    address = creation_params_.start_address;
    args.push_back(creation_params_.start_context);
    want_exit_code = true;
  }

  // NOTE(tomc): JIT execution replaced with direct function calls
  // In rexglue, guest code is compiled ahead of time and called directly.
  // The start_address points to a 32bit guest address, for which the function
  // dispatcher maintains a lookup table to retrieve the host function pointer.
  auto* runtime = Runtime::instance();
  if (!runtime || !runtime->function_dispatcher()) {
    REXSYS_ERROR("XThread::Execute - Runtime not initialized");
    return;
  }

  auto* dispatcher = runtime->function_dispatcher();
  auto* memory = runtime->memory();
  PPCFunc* func = dispatcher->GetFunction(address);
  if (!func) {
    REXSYS_ERROR("XThread::Execute - No function registered at {:08X}", address);
    return;
  }

#if REX_PLATFORM_SWITCH
  if (guest_thread_) PlaceGuestThreadByEntry(thread_name_, creation_params_.start_address);  // gears-nx (2026-11-20)
#endif
  auto* ctx = thread_state_->context();
  uint8_t* base = memory->virtual_membase();

  // Pass arguments in r3, r4, ... per PPC calling convention
  if (args.size() > 0)
    ctx->r3.u64 = args[0];
  if (args.size() > 1)
    ctx->r4.u64 = args[1];
  if (args.size() > 2)
    ctx->r5.u64 = args[2];
  if (args.size() > 3)
    ctx->r6.u64 = args[3];
  if (args.size() > 4)
    ctx->r7.u64 = args[4];
  if (args.size() > 5)
    ctx->r8.u64 = args[5];
  if (args.size() > 6)
    ctx->r9.u64 = args[6];
  if (args.size() > 7)
    ctx->r10.u64 = args[7];

  ctx->fpscr.InitHost();

  // Convert this host thread to a fiber so SwitchTo works bidirectionally.
  // Required on Windows before any CreateFiber; provides the fallback handle
  // when another fiber switches back to the main execution context.
  main_fiber_ = rex::thread::Fiber::ConvertCurrentThread();

  // Port 424 (Theft4-NX's U20): the app's hook (above: a weak empty one unless the app defines it), on this thread,
  // before the guest code runs. Every XThread that runs guest code, as Theft4's: the app tells them apart by entry.
  RexAppGuestThreadStarting(creation_params_.start_address, creation_params_.start_context, base,
                            thread_name_.c_str(), active_cpu());

  if (guest_thread_) rex::helper_rest::ThreadStarts(ctx);  // port 1733 (before the two below, which take it over)
  if (guest_thread_) rex::trail::ThreadStarts(ctx, thread_name_.c_str(), base);  // port 779
  if (guest_thread_) rex::runahead::ThreadStarts(ctx, thread_name_.c_str());  // T14 (rex/runahead.h)

  guest_started_ = std::chrono::steady_clock::now();  // port 1006
  // Execute the function
  REXSYS_NOISY_DEBUG("XThread::Execute - Calling function at {:08X}", address);
  rex::ppc::CallGuest(func, *ctx, base);

  exit_code = static_cast<int>(ctx->r3.u32);

  // If we got here it means the execute completed without an exit being called.
  // Treat the return code as an implicit exit code (if desired).
  Exit(!want_exit_code ? 0 : exit_code);
}

// Port 1006 (Enslaved-NX, BlackDes1, 2026-12-26; the peer hooks the game's own thread procedure by its address): Unreal's
// FRunnableThreadWin::Create waits for the event its new thread sets first, then uses the thread object again: the event to
// destroy, the handle (0: not made). A thread that deletes itself and whose work is over at once has closed its handle, set
// it to 0 and freed the object by then when the creator does not run right after the event; the creator takes it for not made
// and deletes the freed object. The close of its own handle comes first of the three, so holding that back until the thread
// has some age gives the creator the time it has on the 360, in any game and without an address of it. Bounded: one sleep of
// at most the key's time per close, and only of threads younger than that; nothing is held meanwhile.
void XThread::BeforeCloseOfHandle(uint32_t handle) {
  const int32_t min_age_ms = REXCVAR_GET(thread_self_close_min_age_ms);
  if (min_age_ms <= 0) return;
  XThread* self = GetBoundCurrentXThread();  // null on a host thread
  if (!self || !self->guest_thread_ || self->handle() != handle) return;
  const auto age = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - self->guest_started_);
  const auto wait = rex::thread::SelfCloseWait(age, uint32_t(min_age_ms));
  if (wait.count() > 0) rex::thread::Sleep(wait);
}

void XThread::EnterCriticalRegion() {
  guest_object<X_KTHREAD>()->apc_disable_count--;
}

void XThread::LeaveCriticalRegion() {
  auto kthread = guest_object<X_KTHREAD>();
  auto apc_disable_count = ++kthread->apc_disable_count;
  if (apc_disable_count == 0) {
    // NOTE: intentionally not calling CheckApcs here.
    // Delivering APCs here can cause them to fire in wrong contexts.
  }
}

void XThread::LockApc() {
  auto kthread = guest_object<X_KTHREAD>();
  apc_lock_old_irql_ =
      kernel::xboxkrnl::xeKeKfAcquireSpinLock(thread_state_->context(), &kthread->apc_lock);
}

void XThread::UnlockApc(bool queue_delivery) {
  auto kthread = guest_object<X_KTHREAD>();
  auto mem = memory();
  bool needs_apc = !kthread->apc_lists[0].empty(mem) || !kthread->apc_lists[1].empty(mem);
  kernel::xboxkrnl::xeKeKfReleaseSpinLock(thread_state_->context(), &kthread->apc_lock,
                                          apc_lock_old_irql_);
  if (needs_apc && queue_delivery) {
    // Match Edge/Canary behavior: callback is only a wakeup hint.
    // User APC execution happens on alertable wait return paths.
    thread_->QueueUserCallback([]() {});
  }
}

void XThread::EnqueueApc(uint32_t normal_routine, uint32_t normal_context, uint32_t arg1,
                         uint32_t arg2) {
  uint32_t apc_ptr = memory()->SystemHeapAlloc(XAPC::kSize);
  if (!apc_ptr) {
    REXSYS_WARN("EnqueueApc: allocation failed (thid={}, normal={:08X})", thread_id_,
                normal_routine);
    return;
  }
  auto apc = memory()->TranslateVirtual<XAPC*>(apc_ptr);
  kernel::xboxkrnl::xeKeInitializeApc(apc, guest_object(), XAPC::kDummyKernelRoutine,
                                      XAPC::kDummyRundownRoutine, normal_routine,
                                      1 /* user apc mode */, normal_context);

  // Important: use the caller PPC context when queuing to another thread.
  // Using the target thread context here can corrupt APC lock/IRQL bookkeeping.
  PPCContext* queue_ctx =
      runtime::ThreadState::Get() ? runtime::current_ppc_context() : thread_state_->context();

  if (!kernel::xboxkrnl::xeKeInsertQueueApc(apc, arg1, arg2, 0, queue_ctx)) {
    memory()->SystemHeapFree(apc_ptr);
    REXSYS_ERROR(
        "EnqueueApc: queue rejected (thid={}, normal={:08X}, ctx={:08X}, arg1={:08X}, "
        "arg2={:08X})",
        thread_id_, normal_routine, normal_context, arg1, arg2);
    return;
  }
  // Match Edge/Canary behavior: callback is only a wakeup hint.
  // APCs are delivered via alertable wait handling.
  thread_->QueueUserCallback([]() {});
}

void XThread::DeliverAPCs() {
  auto mem = memory();
  auto* ctx = thread_state_->context();
  auto kthread = guest_object<X_KTHREAD>();
  auto* dispatcher = kernel_state_->function_dispatcher();

  // blur-nx (2026-11-16, the 15 ms batch, #171): every alertable wait calls this twice, almost always with nothing
  // queued, and the guest spinlock (an interlocked loop on the KTHREAD plus the PCR's IRQL bookkeeping, twice) was
  // taken just to see that. An empty queue is now seen by one read of its head's forward link first. Exact: a read
  // that sees it empty is the same as taking the lock just before another thread queues an APC (the queueing thread
  // holds the lock while it links the entry, and the link word changes in one aligned store); one that sees an entry
  // takes the locked path below, which checks again.
  if (kthread->apc_lists[1].empty(mem)) {
    return;
  }

  auto old_irql = kernel::xboxkrnl::xeKeKfAcquireSpinLock(ctx, &kthread->apc_lock);
  auto& user_apc_queue = kthread->apc_lists[1];

  while (!user_apc_queue.empty(mem) && kthread->apc_disable_count == 0) {
    PERF_counter_inc(kApcQueueDepth);
    XAPC* apc = user_apc_queue.HeadObject(mem);
    uint32_t apc_ptr = mem->HostToGuestVirtual(apc);
    bool needs_freeing = apc->kernel_routine != XAPC::kDummyKernelRoutine;

    util::XeRemoveEntryList(&apc->list_entry, mem);
    apc->enqueued = 0;

    kernel::xboxkrnl::xeKeKfReleaseSpinLock(ctx, &kthread->apc_lock, old_irql);

    uint8_t* scratch_ptr = mem->TranslateVirtual(scratch_address_);
    memory::store_and_swap<uint32_t>(scratch_ptr + 0, apc->normal_routine);
    memory::store_and_swap<uint32_t>(scratch_ptr + 4, apc->normal_context);
    memory::store_and_swap<uint32_t>(scratch_ptr + 8, apc->arg1);
    memory::store_and_swap<uint32_t>(scratch_ptr + 12, apc->arg2);

    if (apc->kernel_routine != XAPC::kDummyKernelRoutine) {
      if (dispatcher->GetFunction(apc->kernel_routine)) {
        uint64_t kernel_args[] = {apc_ptr, scratch_address_ + 0, scratch_address_ + 4,
                                  scratch_address_ + 8, scratch_address_ + 12};
        dispatcher->ExecuteTrap(thread_state_.get(), apc->kernel_routine, kernel_args,
                                rex::countof(kernel_args));
      } else {
        REXSYS_ERROR("DeliverAPCs: kernel_routine {:08X} not found", uint32_t(apc->kernel_routine));
      }
    } else {
      mem->SystemHeapFree(apc_ptr);
      needs_freeing = false;
    }

    uint32_t normal_routine = memory::load_and_swap<uint32_t>(scratch_ptr + 0);
    uint32_t normal_context = memory::load_and_swap<uint32_t>(scratch_ptr + 4);
    uint32_t arg1 = memory::load_and_swap<uint32_t>(scratch_ptr + 8);
    uint32_t arg2 = memory::load_and_swap<uint32_t>(scratch_ptr + 12);

    if (normal_routine) {
      if (dispatcher->GetFunction(normal_routine)) {
        uint64_t normal_args[] = {normal_context, arg1, arg2};
        dispatcher->ExecuteTrap(thread_state_.get(), normal_routine, normal_args,
                                rex::countof(normal_args));
      } else {
        REXSYS_ERROR("DeliverAPCs: normal_routine {:08X} not found", normal_routine);
      }
    }

    REXSYS_DEBUG("Completed delivery of APC to {:08X} ({:08X}, {:08X}, {:08X})", normal_routine,
                 normal_context, arg1, arg2);

    if (needs_freeing) {
      mem->SystemHeapFree(apc_ptr);
    }

    old_irql = kernel::xboxkrnl::xeKeKfAcquireSpinLock(ctx, &kthread->apc_lock);
  }

  kernel::xboxkrnl::xeKeKfReleaseSpinLock(ctx, &kthread->apc_lock, old_irql);
}

void XThread::RundownAPCs() {
  assert_true(XThread::GetCurrentThread() == this);
  auto mem = memory();
  auto kthread = guest_object<X_KTHREAD>();
  auto* ctx = thread_state_->context();

  // Rundown both user (1) and kernel (0) APC lists.
  for (int mode = 1; mode >= 0; --mode) {
    auto old_irql = kernel::xboxkrnl::xeKeKfAcquireSpinLock(ctx, &kthread->apc_lock);
    auto& apc_queue = kthread->apc_lists[mode];

    while (!apc_queue.empty(mem)) {
      XAPC* apc = apc_queue.HeadObject(mem);
      uint32_t apc_ptr = mem->HostToGuestVirtual(apc);
      bool needs_freeing = apc->kernel_routine == XAPC::kDummyKernelRoutine;

      util::XeRemoveEntryList(&apc->list_entry, mem);
      apc->enqueued = 0;

      kernel::xboxkrnl::xeKeKfReleaseSpinLock(ctx, &kthread->apc_lock, old_irql);

      if (apc->rundown_routine == XAPC::kDummyRundownRoutine) {
        // No-op.
      } else if (apc->rundown_routine) {
        auto* dispatcher = kernel_state_->function_dispatcher();
        if (dispatcher->GetFunction(apc->rundown_routine)) {
          uint64_t rundown_args[] = {apc_ptr};
          dispatcher->Execute(thread_state_.get(), apc->rundown_routine, rundown_args,
                              rex::countof(rundown_args));
        } else {
          REXSYS_WARN("RundownAPCs: rundown_routine {:08X} not found",
                      uint32_t(apc->rundown_routine));
        }
      }

      if (needs_freeing) {
        mem->SystemHeapFree(apc_ptr);
      }

      old_irql = kernel::xboxkrnl::xeKeKfAcquireSpinLock(ctx, &kthread->apc_lock);
    }
    kernel::xboxkrnl::xeKeKfReleaseSpinLock(ctx, &kthread->apc_lock, old_irql);
  }
}

// Port 996 (clos2-nx, jetstrike94, 2026-12-26): KeQueryBasePriorityThread and the old value KeSetBasePriorityThread returns
// were the host thread's priority, in the host's own scale: on the Switch Horizon's (0x3B = 59 for a game thread that
// never asked for one), on the PC Windows' (0 for every increment of -17 to 17). The 360 returns the increment the title
// set last, 0 at the start. A game that saves the old priority and puts it back (GetThreadPriority, SetThreadPriority)
// handed the 59 back, which SetPriority reads as "highest". Now the increment itself (priority_, what SetPriority keeps).
int32_t XThread::QueryPriority() {
  if (REXCVAR_GET(thread_query_guest_priority)) return priority_;
  return thread_->priority();
}

void XThread::SetPriority(int32_t increment) {
  priority_ = increment;

  // Write priority to guest X_KTHREAD struct.
  auto kthread = guest_object<X_KTHREAD>();
  kthread->priority = static_cast<uint8_t>(std::clamp(increment, 0, 31));

  int32_t target_priority = 0;
  if (increment > 0x22) {
    target_priority = rex::thread::ThreadPriority::kHighest;
  } else if (increment > 0x11) {
    target_priority = rex::thread::ThreadPriority::kAboveNormal;
  } else if (increment < -0x22) {
    target_priority = rex::thread::ThreadPriority::kLowest;
  } else if (increment < -0x11) {
    target_priority = rex::thread::ThreadPriority::kBelowNormal;
  } else {
    target_priority = rex::thread::ThreadPriority::kNormal;
  }
  if (!REXCVAR_GET(ignore_thread_priorities)) {
    thread_->set_priority(target_priority);
  }
}

void XThread::SetAffinity(uint32_t affinity) {
  SetActiveCpu(GetFakeCpuNumber(affinity));
}

uint8_t XThread::active_cpu() const {
  // Prefer reading from guest KTHREAD (always available for guest threads,
  // kept in sync by SetActiveCpu). Avoids dependency on pcr_address_ which
  // may not be set yet if the thread is mid-creation.
  if (is_guest_thread()) {
    auto* kthread = memory()->TranslateVirtual<const X_KTHREAD*>(guest_object());
    return kthread->current_cpu;
  }
  if (!pcr_address_) {
    return 0;
  }
  const X_KPCR& pcr = *memory()->TranslateVirtual<const X_KPCR*>(pcr_address_);
  return pcr.prcb_data.current_cpu;
}

void XThread::SetActiveCpu(uint8_t cpu_index) {
  // May be called during thread creation - don't skip if current == new.

  assert_true(cpu_index < 6);

  // Write to guest KTHREAD (always available for guest threads).
  if (is_guest_thread()) {
    X_KTHREAD& thread_object = *memory()->TranslateVirtual<X_KTHREAD*>(guest_object());
    thread_object.current_cpu = cpu_index;
  }

  // Write to PCR if allocated (may not be during early creation).
  if (pcr_address_) {
    X_KPCR& pcr = *memory()->TranslateVirtual<X_KPCR*>(pcr_address_);
    pcr.prcb_data.current_cpu = cpu_index;
  }

  if (rex::thread::logical_processor_count() >= 6) {
    if (!REXCVAR_GET(ignore_thread_affinities)) {
      thread_->set_affinity_mask(uint64_t(1) << cpu_index);
    }
  } else {
    // Once. With fewer than 6 cores it warned on every call, and the
    // GPU interrupt makes that call on every vblank: on Switch, 60 warnings per
    // second written and flushed to the SD (29,771 in six minutes).
    static std::atomic<bool> warned{false};
    if (!warned.exchange(true)) {
      REXSYS_WARN("Too few processor cores - scheduling will be wonky");
    }
  }
}

bool XThread::GetTLSValue(uint32_t slot, uint32_t* value_out) {
  if (slot * 4 > tls_total_size_) {
    return false;
  }

  auto mem = memory()->TranslateVirtual(tls_dynamic_address_ + slot * 4);
  *value_out = memory::load_and_swap<uint32_t>(mem);
  return true;
}

bool XThread::SetTLSValue(uint32_t slot, uint32_t value) {
  if (slot * 4 >= tls_total_size_) {
    return false;
  }

  auto mem = memory()->TranslateVirtual(tls_dynamic_address_ + slot * 4);
  memory::store_and_swap<uint32_t>(mem, value);
  return true;
}

uint32_t XThread::suspend_count() {
  return guest_object<X_KTHREAD>()->suspend_count;
}

X_STATUS XThread::Resume(uint32_t* out_suspend_count) {
  auto guest_thread = guest_object<X_KTHREAD>();
  uint32_t unused_host_suspend_count = 0;

#if REX_PLATFORM_WIN32
  uint8_t previous_suspend_count =
      reinterpret_cast<std::atomic_uint8_t*>(&guest_thread->suspend_count)->fetch_sub(1);
  if (out_suspend_count) {
    *out_suspend_count = previous_suspend_count;
  }
  // Port 978 (rr6-nx's sync, 2026-12-19; kernel_suspend_counts_signed), with port 579's exact counts: a resume of a
  // running thread (count 0 or below) is remembered in the count and wakes nothing (rex::kernel_exact::ResumeWakes; see
  // XThread::Suspend).
  static std::atomic<int8_t> counts_signed_slot{0};  // port 1178
  const bool counts_signed = ::rex::LatchedFlag(counts_signed_slot, [] {
    return REXCVAR_GET(kernel_suspend_counts_exact) && REXCVAR_GET(kernel_suspend_counts_signed);
  });
  if (counts_signed && !rex::kernel_exact::ResumeWakes(previous_suspend_count)) {
    return X_STATUS_SUCCESS;
  }
  return thread_->Resume(&unused_host_suspend_count) ? X_STATUS_SUCCESS : X_STATUS_UNSUCCESSFUL;
#elif REX_PLATFORM_LINUX || REX_PLATFORM_MAC
  bool should_resume_host = false;
  {
    std::lock_guard<std::mutex> lock(suspend_mutex_);
    uint8_t previous = guest_thread->suspend_count;
    if (previous > 0) {
      guest_thread->suspend_count--;
    }
    if (out_suspend_count) {
      *out_suspend_count = previous;
    }
    should_resume_host = (guest_thread->suspend_count == 0);
    suspend_cv_.notify_all();
  }

  // Self-suspended threads are resumed via guest suspend count transitions.
  if (should_resume_host) {
    thread_->Resume(&unused_host_suspend_count);
  }
  return X_STATUS_SUCCESS;
#else
  uint8_t previous_suspend_count = guest_thread->suspend_count;
  if (guest_thread->suspend_count > 0) {
    --guest_thread->suspend_count;
  }
  if (out_suspend_count) {
    *out_suspend_count = previous_suspend_count;
  }
  return thread_->Resume(&unused_host_suspend_count) ? X_STATUS_SUCCESS : X_STATUS_UNSUCCESSFUL;
#endif
}

// Port 579 (kernel_suspend_counts_exact, upstream v0.13.0 3dfaf6d): the console stops at 127 and leaves the count.
static bool SuspendCountsExact() {
  static std::atomic<int8_t> counts_exact_slot{0};  // port 1178
  return ::rex::LatchedFlag(counts_exact_slot, [] { return bool(REXCVAR_GET(kernel_suspend_counts_exact)); });
}
// Port 978 (kernel_suspend_counts_signed, on; only with the exact counts). false: port 579 as taken.
static bool SuspendCountsSigned() {
  static std::atomic<int8_t> counts_signed_slot{0};  // port 1178
  return ::rex::LatchedFlag(counts_signed_slot, [] { return SuspendCountsExact() && REXCVAR_GET(kernel_suspend_counts_signed); });
}

// Port 1822: Suspend with a hook (SetGuestSuspendHook), for another thread than the caller's.
namespace {
struct HookedSuspend {
  XThread* thread;
  rex::thread::Thread* host;
  uint32_t* out_suspend_count;
  X_STATUS status;
  bool counted;  // the guest's count stands: the first call's
  bool again;    // it was stopped before this Suspend: where it stands is no news
};
bool StopHooked(void* arg, bool last, [[maybe_unused]] const void* taken) {
  auto& s = *static_cast<HookedSuspend*>(arg);
  if (!s.counted) {
    s.counted = true;
    uint32_t before = 0;
    const bool stops = s.thread->CountSuspend(&before, &s.status);
    if (s.status != X_STATUS_SUSPEND_COUNT_EXCEEDED && s.out_suspend_count) *s.out_suspend_count = before;
    if (!stops) return true;
    s.again = int8_t(uint8_t(before)) > 0;
  } else if (!s.thread->SuspendStands()) {  // resumed while the locks were free: as if after this Suspend
    s.status = X_STATUS_SUCCESS;
    return true;
  }
  uint32_t unused = 0;
  if (!s.host->Suspend(&unused)) {
    s.status = X_STATUS_UNSUCCESSFUL;
    return true;
  }
  s.status = X_STATUS_SUCCESS;
#if REX_PLATFORM_SWITCH
  if (!last && !s.again &&
      RexSwitchPausedInLockWait(reinterpret_cast<pthread_t>(s.host->native_handle()), static_cast<const pthread_mutex_t*>(taken))) {
    s.host->Resume(&unused);
    return false;
  }
#else
  (void)last;  // (these systems' locks are nobody's until a running thread takes them)
#endif
  return true;
}
}  // namespace

bool XThread::SuspendStands() {
  const uint8_t count = reinterpret_cast<std::atomic_uint8_t*>(&guest_object<X_KTHREAD>()->suspend_count)->load();
  return SuspendCountsSigned() ? rex::kernel_exact::SuspendStops(count) : count != 0;
}

X_STATUS XThread::Suspend(uint32_t* out_suspend_count) {
  if (auto* const hook = g_guest_suspend_hook.load(std::memory_order_acquire); hook && Current() != this) [[unlikely]] {  // port 1822
    HookedSuspend s{this, thread_.get(), out_suspend_count, X_STATUS_SUCCESS, false, false};
    hook(&StopHooked, &s);
    return s.status;
  }
  X_STATUS status;
  if (!CountSuspend(out_suspend_count, &status)) return status;
  uint32_t unused_host_suspend_count = 0;
  return thread_->Suspend(&unused_host_suspend_count) ? X_STATUS_SUCCESS : X_STATUS_UNSUCCESSFUL;
}

bool XThread::CountSuspend(uint32_t* out_suspend_count, X_STATUS* status) {
  auto guest_thread = guest_object<X_KTHREAD>();
  auto* count = reinterpret_cast<std::atomic_uint8_t*>(&guest_thread->suspend_count);
  uint8_t previous_suspend_count;
  const bool counts_exact = SuspendCountsExact();
  const bool counts_signed = SuspendCountsSigned();
  *status = X_STATUS_SUCCESS;
  if (counts_exact) {
    // rr6-nx (2026-12-19): the count read as signed (rex::kernel_exact::PendingResume / SuspendStops / ResumeWakes):
    // on Windows Resume takes one off unconditionally, so resumes that reach a running thread leave it below zero
    // (255 = -1, 254 = -2: resumes waiting). Such a count is not a suspension at the cap: the suspend is allowed and
    // goes toward 0, and it stops the thread only when the count becomes positive. Refused at 255 (port 579 as taken),
    // the count stayed there; let through but stopping the thread at -1 (as before port 579), the thread slept with a
    // resume owed. Ridge Racer 6's worker 82207690 is resumed by its main thread and by itself (requests it queues for
    // itself) and suspends itself: it ended suspended at 127, or at 255, and the game sat at "Now Loading" for good in
    // about one PC run in four (the Switch's Resume never goes below 0).
    previous_suspend_count = count->load();
    do {
      if (!rex::kernel_exact::SuspendAllowed(previous_suspend_count) &&
          !(counts_signed && rex::kernel_exact::PendingResume(previous_suspend_count))) {
        *status = X_STATUS_SUSPEND_COUNT_EXCEEDED;
        return false;
      }
    } while (!count->compare_exchange_weak(previous_suspend_count, uint8_t(previous_suspend_count + 1)));
  } else {
    previous_suspend_count = count->fetch_add(1);
  }
  if (out_suspend_count) {
    *out_suspend_count = previous_suspend_count;
  }

  if (counts_signed) {
    // rr6-nx: a resume was waiting (the count still 0 or below): the thread goes on.
    return rex::kernel_exact::SuspendStops(uint8_t(previous_suspend_count + 1));
  }
  // Wrapped to 0 - treat as not suspended.
  return guest_thread->suspend_count != 0;
}

#if REX_PLATFORM_LINUX || REX_PLATFORM_MAC
uint32_t XThread::SelfSuspend() {
  auto guest_thread = guest_object<X_KTHREAD>();
  std::unique_lock<std::mutex> lock(suspend_mutex_);
  uint32_t previous = guest_thread->suspend_count;
  guest_thread->suspend_count++;
  suspend_cv_.wait(lock, [guest_thread]() { return guest_thread->suspend_count == 0; });
  return previous;
}
#endif

// dishonored-nx (sa2-nx's, 2026-10-20; port 103): RexSetGuestThreadCoreLayout's layout applied by the calling guest
// thread itself, once per new layout (one atomic load and compare otherwise): from XObject::Wait / SignalAndWait /
// WaitMultiple and XThread::Delay, so no thread's cores are set while it runs elsewhere.
// culdcept-nx (2026-11-19): a hook the renderer sets (SetGuestWaitHook), run by a game thread as it enters a wait or a
// sleep, from here: Renut's GPU callbacks (D3DDevice_InsertCallback) the render thread has reached. On the console the
// GPU runs them as an interrupt whatever the game threads do; Renut ran them only inside its own D3D hooks, so a game
// whose threads all wait for a callback, with no D3D call left to make, waited for ever (Culdcept Saga's movie skip:
// the XMV renderer's frames-in-flight count, decremented by each frame's callback, polled with Sleep(50) by its
// control thread). Game threads only (not the SDK's host threads); the hook returns at once when none is waiting.
void SetGuestWaitHook(void (*hook)()) { g_guest_wait_hook.store(hook, std::memory_order_release); }

// Port 1463 (host code round, 2026-12-27; idea 6625): at every wait and sleep of a game thread.
static void RunGuestWaitHook() {
  if (t_guest_wait_hook_ok) {
    if (auto* hook = g_guest_wait_hook.load(std::memory_order_acquire)) hook();
  }
}
#if REX_PLATFORM_SWITCH
[[gnu::noinline]] static void RunGuestWaitHookOnce() { RunGuestWaitHook(); }
[[gnu::noinline, gnu::cold]] static void ApplyNewGuestCoreLayout();
#endif
void ApplyGuestCoreLayoutAtWait() {
#if REX_PLATFORM_SWITCH
  // The hook has nothing to do unless a GPU callback was inserted and not run: kWaitGateCallbacks, kept with the count of
  // them under their lock, before the marker that makes one ready is queued (callbacks.cpp, SetWaitingLocked), as the kernel
  // imports' fast ways have it since game-code batch 4. (The PC's app has a gate of its own beside the runtime library's:
  // it asks the hook, as before.)
  if (LoadPlain(rex::kernel::g_wait_gate) & rex::kernel::kWaitGateCallbacks) [[unlikely]]
    RunGuestWaitHookOnce();
  const uint32_t gen = LoadPlain(g_guest_layout_gen);
  if (gen != rex::thread::Own().layout_applied) [[unlikely]]  // (0 and 0: there is none)
    ApplyNewGuestCoreLayout();
#else
  RunGuestWaitHook();
#endif
}
#if REX_PLATFORM_SWITCH
static void ApplyNewGuestCoreLayout() {
  if (t_layout_locked) [[unlikely]]  // asura-nx: placed by the title (RexSwitchSetCustomGuestThreadPlacement)
    return;
  const uint32_t gen = g_guest_layout_gen.load(std::memory_order_acquire);
  rex::thread::Own().layout_applied = gen;
  if (t_guest_kind == 1) {
    const int32_t core = g_guest_main_core.load(std::memory_order_relaxed);
    if (core >= 0) RexSwitchSetCurrentThreadMask(core, uint64_t(1) << core);
    // asura-nx: raise Main XThread above 0x3B workers/TimerQueue (stays below Render 0x2C and Audio 0x2A-0x2D).
    if (REXCVAR_GET(asura_guest_main_priority_30)) RexSwitchSetCurrentThreadPriority(0x30);
  } else if (t_guest_kind == 2) {
    const uint32_t mask = g_guest_core_mask.load(std::memory_order_relaxed);
    if (mask) {
      int pref = g_guest_core_preferred.load(std::memory_order_relaxed);
      if (REXCVAR_GET(asura_guest_workers_round_robin)) {
        // asura-nx: spread non-main guest workers (e.g. UE3 RenderThread & Havok Physics) across all cores in mask
        // instead of piling all of them onto the same preferred core at priority 0x3B.
        static std::atomic<uint32_t> g_other_core_rr{0};
        int cores[4];
        int ncores = 0;
        for (int c = 0; c < 4; ++c) {
          if (mask & (1u << c)) cores[ncores++] = c;
        }
        if (ncores >= 2) {
          pref = cores[g_other_core_rr.fetch_add(1, std::memory_order_relaxed) % uint32_t(ncores)];
        }
      }
      RexSwitchSetCurrentThreadMask(pref, mask);
    }
  }
}
#endif

#if REX_PLATFORM_SWITCH
extern "C" constinit thread_local bool g_rex_yield_backoff_exempt;  // (port 1678: constinit)
extern "C" bool RexSmartNap();  // port 999 (threading_posix.cpp)
#endif

// Delay's alertable sleep.
[[gnu::noinline]] static X_STATUS DelayAlertable(uint32_t timeout_ms) {
  auto result = timeout_ms == 0 ? AlertableZeroSleep()  // port 1227
                                : rex::thread::AlertableSleep(std::chrono::milliseconds(timeout_ms));
  XThread::CheckTitleTermination();
  switch (result) {
    default:
    case rex::thread::SleepResult::kSuccess:
      return X_STATUS_SUCCESS;
    case rex::thread::SleepResult::kAlerted:
      return X_STATUS_USER_APC;
  }
}

X_STATUS XThread::Delay(uint32_t processor_mode, uint32_t alertable, uint64_t interval) {
  // Port 1912 (host code round, 2026-12-28; idea 9510): a game's worker threads sleep a millisecond at a time, some 40 times a frame, and each
  // time four small functions were called from here and from the import, each on a cache line of its own: they are asked in line now.
  const rex::thread::OwnLine& own = rex::thread::Own();
  GuestCoreLayoutAtWait(own);  // dishonored-nx (sa2-nx's; port 103)
  int64_t timeout_ticks = interval;
  uint32_t timeout_ms;
  if (timeout_ticks > 0) {
    // Absolute time, based on January 1, 1601.
    // TODO(benvanik): convert time to relative time.
    assert_always();
    timeout_ms = 0;
  } else if (timeout_ticks < 0) {
    // Relative time.
    timeout_ms = uint32_t(-timeout_ticks / 10000);  // Ticks -> MS
  } else {
    timeout_ms = 0;
  }
  if (timeout_ms != 0)  // (zero is zero at any clock)
    timeout_ms = chrono::ScaleGuestMillis(timeout_ms);
  // Port 1463 (idea 6626): the title's end asked in one word (rex/kernel/guest_block_hook.h), an alertable sleep apart.
  if (rex::kernel::TitleIsEnding()) [[unlikely]]
    CheckTitleTermination();
  if (alertable) [[unlikely]]
    return DelayAlertable(timeout_ms);
  {
    if (timeout_ms == 0) {
#if REX_PLATFORM_SWITCH
      const bool sleep_low_prio =
          priority_ <= rex::thread::ThreadPriority::kBelowNormal && !g_rex_yield_backoff_exempt;
#else
      const bool sleep_low_prio = priority_ <= rex::thread::ThreadPriority::kBelowNormal;
#endif
      if (sleep_low_prio) {
#if REX_PLATFORM_SWITCH
        if (!RexSmartNap())  // port 999 (switch_smart_nap, off)
#endif
          rex::thread::Sleep(std::chrono::microseconds(100));
      } else {
        rex::thread::MaybeYield();
      }
    } else {
      const rex::helper_rest::Blocked blocked(own.poster);  // port 1733
#if REX_PLATFORM_SWITCH
      svcSleepThread(int64_t(timeout_ms) * 1'000'000);  // (port 1912: what rex::thread::Sleep comes to)
#else
      rex::thread::Sleep(std::chrono::milliseconds(timeout_ms));
#endif
    }
  }
  if (rex::kernel::TitleIsEnding()) [[unlikely]]
    CheckTitleTermination();
  return X_STATUS_SUCCESS;
}

struct ThreadSavedState {
  uint32_t thread_id;
  bool is_main_thread;  // Is this the main thread?
  bool is_running;

  uint32_t apc_head;
  uint32_t tls_static_address;
  uint32_t tls_dynamic_address;
  uint32_t tls_total_size;
  uint32_t pcr_address;
  uint32_t stack_base;        // High address
  uint32_t stack_limit;       // Low address
  uint32_t stack_alloc_base;  // Allocation address
  uint32_t stack_alloc_size;  // Allocation size

  // Context (invalid if not running)
  struct {
    uint64_t lr;
    uint64_t ctr;
    uint64_t r[32];
    double f[32];
    vec128_t v[128];
    uint32_t cr[8];
    uint32_t fpscr;
    uint8_t xer_ca;
    uint8_t xer_ov;
    uint8_t xer_so;
    uint8_t vscr_sat;
    uint32_t pc;
  } context;
};

// Save PPCContext to ThreadSavedState
static void SaveContext(const PPCContext* ctx, ThreadSavedState& state) {
  state.context.lr = ctx->lr;
  state.context.ctr = ctx->ctr.u64;

  // GPRs - copy individually since PPCContext uses named registers
  state.context.r[0] = ctx->r0.u64;
  state.context.r[1] = ctx->r1.u64;
  state.context.r[2] = ctx->r2.u64;
  state.context.r[3] = ctx->r3.u64;
  state.context.r[4] = ctx->r4.u64;
  state.context.r[5] = ctx->r5.u64;
  state.context.r[6] = ctx->r6.u64;
  state.context.r[7] = ctx->r7.u64;
  state.context.r[8] = ctx->r8.u64;
  state.context.r[9] = ctx->r9.u64;
  state.context.r[10] = ctx->r10.u64;
  state.context.r[11] = ctx->r11.u64;
  state.context.r[12] = ctx->r12.u64;
  state.context.r[13] = ctx->r13.u64;
  // r14-r31: contiguous in PPCContext and state array
  std::memcpy(&state.context.r[14], &ctx->r14, 18 * sizeof(uint64_t));

  // FPRs
  state.context.f[0] = ctx->f0.f64;
  state.context.f[1] = ctx->f1.f64;
  state.context.f[2] = ctx->f2.f64;
  state.context.f[3] = ctx->f3.f64;
  state.context.f[4] = ctx->f4.f64;
  state.context.f[5] = ctx->f5.f64;
  state.context.f[6] = ctx->f6.f64;
  state.context.f[7] = ctx->f7.f64;
  state.context.f[8] = ctx->f8.f64;
  state.context.f[9] = ctx->f9.f64;
  state.context.f[10] = ctx->f10.f64;
  state.context.f[11] = ctx->f11.f64;
  state.context.f[12] = ctx->f12.f64;
  state.context.f[13] = ctx->f13.f64;
  // f14-f31: contiguous in PPCContext and state array
  std::memcpy(&state.context.f[14], &ctx->f14, 18 * sizeof(double));

  // VRs (v0-v127)
  std::memcpy(&state.context.v[0], &ctx->v0, sizeof(vec128_t));
  std::memcpy(&state.context.v[1], &ctx->v1, sizeof(vec128_t));
  std::memcpy(&state.context.v[2], &ctx->v2, sizeof(vec128_t));
  std::memcpy(&state.context.v[3], &ctx->v3, sizeof(vec128_t));
  std::memcpy(&state.context.v[4], &ctx->v4, sizeof(vec128_t));
  std::memcpy(&state.context.v[5], &ctx->v5, sizeof(vec128_t));
  std::memcpy(&state.context.v[6], &ctx->v6, sizeof(vec128_t));
  std::memcpy(&state.context.v[7], &ctx->v7, sizeof(vec128_t));
  std::memcpy(&state.context.v[8], &ctx->v8, sizeof(vec128_t));
  std::memcpy(&state.context.v[9], &ctx->v9, sizeof(vec128_t));
  std::memcpy(&state.context.v[10], &ctx->v10, sizeof(vec128_t));
  std::memcpy(&state.context.v[11], &ctx->v11, sizeof(vec128_t));
  std::memcpy(&state.context.v[12], &ctx->v12, sizeof(vec128_t));
  std::memcpy(&state.context.v[13], &ctx->v13, sizeof(vec128_t));
  // v14-v31: contiguous in PPCContext and state array
  std::memcpy(&state.context.v[14], &ctx->v14, 18 * sizeof(vec128_t));
  std::memcpy(&state.context.v[32], &ctx->v32, sizeof(vec128_t));
  std::memcpy(&state.context.v[33], &ctx->v33, sizeof(vec128_t));
  std::memcpy(&state.context.v[34], &ctx->v34, sizeof(vec128_t));
  std::memcpy(&state.context.v[35], &ctx->v35, sizeof(vec128_t));
  std::memcpy(&state.context.v[36], &ctx->v36, sizeof(vec128_t));
  std::memcpy(&state.context.v[37], &ctx->v37, sizeof(vec128_t));
  std::memcpy(&state.context.v[38], &ctx->v38, sizeof(vec128_t));
  std::memcpy(&state.context.v[39], &ctx->v39, sizeof(vec128_t));
  std::memcpy(&state.context.v[40], &ctx->v40, sizeof(vec128_t));
  std::memcpy(&state.context.v[41], &ctx->v41, sizeof(vec128_t));
  std::memcpy(&state.context.v[42], &ctx->v42, sizeof(vec128_t));
  std::memcpy(&state.context.v[43], &ctx->v43, sizeof(vec128_t));
  std::memcpy(&state.context.v[44], &ctx->v44, sizeof(vec128_t));
  std::memcpy(&state.context.v[45], &ctx->v45, sizeof(vec128_t));
  std::memcpy(&state.context.v[46], &ctx->v46, sizeof(vec128_t));
  std::memcpy(&state.context.v[47], &ctx->v47, sizeof(vec128_t));
  std::memcpy(&state.context.v[48], &ctx->v48, sizeof(vec128_t));
  std::memcpy(&state.context.v[49], &ctx->v49, sizeof(vec128_t));
  std::memcpy(&state.context.v[50], &ctx->v50, sizeof(vec128_t));
  std::memcpy(&state.context.v[51], &ctx->v51, sizeof(vec128_t));
  std::memcpy(&state.context.v[52], &ctx->v52, sizeof(vec128_t));
  std::memcpy(&state.context.v[53], &ctx->v53, sizeof(vec128_t));
  std::memcpy(&state.context.v[54], &ctx->v54, sizeof(vec128_t));
  std::memcpy(&state.context.v[55], &ctx->v55, sizeof(vec128_t));
  std::memcpy(&state.context.v[56], &ctx->v56, sizeof(vec128_t));
  std::memcpy(&state.context.v[57], &ctx->v57, sizeof(vec128_t));
  std::memcpy(&state.context.v[58], &ctx->v58, sizeof(vec128_t));
  std::memcpy(&state.context.v[59], &ctx->v59, sizeof(vec128_t));
  std::memcpy(&state.context.v[60], &ctx->v60, sizeof(vec128_t));
  std::memcpy(&state.context.v[61], &ctx->v61, sizeof(vec128_t));
  std::memcpy(&state.context.v[62], &ctx->v62, sizeof(vec128_t));
  std::memcpy(&state.context.v[63], &ctx->v63, sizeof(vec128_t));
  // v64-v127: contiguous in PPCContext and state array
  std::memcpy(&state.context.v[64], &ctx->v64, 64 * sizeof(vec128_t));

  // CR fields
  state.context.cr[0] = ctx->cr0.raw();
  state.context.cr[1] = ctx->cr1.raw();
  state.context.cr[2] = ctx->cr2.raw();
  state.context.cr[3] = ctx->cr3.raw();
  state.context.cr[4] = ctx->cr4.raw();
  state.context.cr[5] = ctx->cr5.raw();
  state.context.cr[6] = ctx->cr6.raw();
  state.context.cr[7] = ctx->cr7.raw();

  // Other state
  state.context.fpscr = ctx->fpscr.csr;
  state.context.xer_ca = ctx->xer.ca;
  state.context.xer_ov = ctx->xer.ov;
  state.context.xer_so = ctx->xer.so;
  state.context.vscr_sat = ctx->vscr_sat;
}

// Load ThreadSavedState into PPCContext
static void LoadContext(PPCContext* ctx, const ThreadSavedState& state) {
  ctx->lr = state.context.lr;
  ctx->ctr.u64 = state.context.ctr;

  // GPRs
  ctx->r0.u64 = state.context.r[0];
  ctx->r1.u64 = state.context.r[1];
  ctx->r2.u64 = state.context.r[2];
  ctx->r3.u64 = state.context.r[3];
  ctx->r4.u64 = state.context.r[4];
  ctx->r5.u64 = state.context.r[5];
  ctx->r6.u64 = state.context.r[6];
  ctx->r7.u64 = state.context.r[7];
  ctx->r8.u64 = state.context.r[8];
  ctx->r9.u64 = state.context.r[9];
  ctx->r10.u64 = state.context.r[10];
  ctx->r11.u64 = state.context.r[11];
  ctx->r12.u64 = state.context.r[12];
  ctx->r13.u64 = state.context.r[13];
  // r14-r31: contiguous in PPCContext and state array
  std::memcpy(&ctx->r14, &state.context.r[14], 18 * sizeof(uint64_t));

  // FPRs
  ctx->f0.f64 = state.context.f[0];
  ctx->f1.f64 = state.context.f[1];
  ctx->f2.f64 = state.context.f[2];
  ctx->f3.f64 = state.context.f[3];
  ctx->f4.f64 = state.context.f[4];
  ctx->f5.f64 = state.context.f[5];
  ctx->f6.f64 = state.context.f[6];
  ctx->f7.f64 = state.context.f[7];
  ctx->f8.f64 = state.context.f[8];
  ctx->f9.f64 = state.context.f[9];
  ctx->f10.f64 = state.context.f[10];
  ctx->f11.f64 = state.context.f[11];
  ctx->f12.f64 = state.context.f[12];
  ctx->f13.f64 = state.context.f[13];
  // f14-f31: contiguous in PPCContext and state array
  std::memcpy(&ctx->f14, &state.context.f[14], 18 * sizeof(double));

  // VRs (v0-v127)
  std::memcpy(&ctx->v0, &state.context.v[0], sizeof(vec128_t));
  std::memcpy(&ctx->v1, &state.context.v[1], sizeof(vec128_t));
  std::memcpy(&ctx->v2, &state.context.v[2], sizeof(vec128_t));
  std::memcpy(&ctx->v3, &state.context.v[3], sizeof(vec128_t));
  std::memcpy(&ctx->v4, &state.context.v[4], sizeof(vec128_t));
  std::memcpy(&ctx->v5, &state.context.v[5], sizeof(vec128_t));
  std::memcpy(&ctx->v6, &state.context.v[6], sizeof(vec128_t));
  std::memcpy(&ctx->v7, &state.context.v[7], sizeof(vec128_t));
  std::memcpy(&ctx->v8, &state.context.v[8], sizeof(vec128_t));
  std::memcpy(&ctx->v9, &state.context.v[9], sizeof(vec128_t));
  std::memcpy(&ctx->v10, &state.context.v[10], sizeof(vec128_t));
  std::memcpy(&ctx->v11, &state.context.v[11], sizeof(vec128_t));
  std::memcpy(&ctx->v12, &state.context.v[12], sizeof(vec128_t));
  std::memcpy(&ctx->v13, &state.context.v[13], sizeof(vec128_t));
  // v14-v31: contiguous in PPCContext and state array
  std::memcpy(&ctx->v14, &state.context.v[14], 18 * sizeof(vec128_t));
  std::memcpy(&ctx->v32, &state.context.v[32], sizeof(vec128_t));
  std::memcpy(&ctx->v33, &state.context.v[33], sizeof(vec128_t));
  std::memcpy(&ctx->v34, &state.context.v[34], sizeof(vec128_t));
  std::memcpy(&ctx->v35, &state.context.v[35], sizeof(vec128_t));
  std::memcpy(&ctx->v36, &state.context.v[36], sizeof(vec128_t));
  std::memcpy(&ctx->v37, &state.context.v[37], sizeof(vec128_t));
  std::memcpy(&ctx->v38, &state.context.v[38], sizeof(vec128_t));
  std::memcpy(&ctx->v39, &state.context.v[39], sizeof(vec128_t));
  std::memcpy(&ctx->v40, &state.context.v[40], sizeof(vec128_t));
  std::memcpy(&ctx->v41, &state.context.v[41], sizeof(vec128_t));
  std::memcpy(&ctx->v42, &state.context.v[42], sizeof(vec128_t));
  std::memcpy(&ctx->v43, &state.context.v[43], sizeof(vec128_t));
  std::memcpy(&ctx->v44, &state.context.v[44], sizeof(vec128_t));
  std::memcpy(&ctx->v45, &state.context.v[45], sizeof(vec128_t));
  std::memcpy(&ctx->v46, &state.context.v[46], sizeof(vec128_t));
  std::memcpy(&ctx->v47, &state.context.v[47], sizeof(vec128_t));
  std::memcpy(&ctx->v48, &state.context.v[48], sizeof(vec128_t));
  std::memcpy(&ctx->v49, &state.context.v[49], sizeof(vec128_t));
  std::memcpy(&ctx->v50, &state.context.v[50], sizeof(vec128_t));
  std::memcpy(&ctx->v51, &state.context.v[51], sizeof(vec128_t));
  std::memcpy(&ctx->v52, &state.context.v[52], sizeof(vec128_t));
  std::memcpy(&ctx->v53, &state.context.v[53], sizeof(vec128_t));
  std::memcpy(&ctx->v54, &state.context.v[54], sizeof(vec128_t));
  std::memcpy(&ctx->v55, &state.context.v[55], sizeof(vec128_t));
  std::memcpy(&ctx->v56, &state.context.v[56], sizeof(vec128_t));
  std::memcpy(&ctx->v57, &state.context.v[57], sizeof(vec128_t));
  std::memcpy(&ctx->v58, &state.context.v[58], sizeof(vec128_t));
  std::memcpy(&ctx->v59, &state.context.v[59], sizeof(vec128_t));
  std::memcpy(&ctx->v60, &state.context.v[60], sizeof(vec128_t));
  std::memcpy(&ctx->v61, &state.context.v[61], sizeof(vec128_t));
  std::memcpy(&ctx->v62, &state.context.v[62], sizeof(vec128_t));
  std::memcpy(&ctx->v63, &state.context.v[63], sizeof(vec128_t));
  // v64-v127: contiguous in PPCContext and state array
  std::memcpy(&ctx->v64, &state.context.v[64], 64 * sizeof(vec128_t));

  // CR fields
  ctx->cr0.set_raw(state.context.cr[0]);
  ctx->cr1.set_raw(state.context.cr[1]);
  ctx->cr2.set_raw(state.context.cr[2]);
  ctx->cr3.set_raw(state.context.cr[3]);
  ctx->cr4.set_raw(state.context.cr[4]);
  ctx->cr5.set_raw(state.context.cr[5]);
  ctx->cr6.set_raw(state.context.cr[6]);
  ctx->cr7.set_raw(state.context.cr[7]);

  // Other state
  ctx->fpscr.csr = state.context.fpscr;
  ctx->xer.ca = state.context.xer_ca;
  ctx->xer.ov = state.context.xer_ov;
  ctx->xer.so = state.context.xer_so;
  ctx->vscr_sat = state.context.vscr_sat;
}

bool XThread::Save(stream::ByteStream* stream) {
  if (!guest_thread_) {
    // Host XThreads are expected to be recreated on their own.
    return false;
  }

  REXSYS_DEBUG("XThread {:08X} serializing...", handle());

  uint32_t pc = 0;
  if (running_) {
    // TODO(tomc): do we need rexglue-compatible thread serialization?
    //             ideally any previous use for this (multi-dvds) are reworked in recomp to be
    //             single xex
    REXSYS_WARN("XThread {:08X} serialization not implemented", handle());
    return false;
  }

  if (!SaveObject(stream)) {
    return false;
  }

  stream->Write(kThreadSaveSignature);
  stream->Write(thread_name_);

  ThreadSavedState state;
  state.thread_id = thread_id_;
  state.is_main_thread = main_thread_;
  state.is_running = running_;
  state.apc_head = 0;  // APCs now live in guest-memory typed lists
  state.tls_static_address = tls_static_address_;
  state.tls_dynamic_address = tls_dynamic_address_;
  state.tls_total_size = tls_total_size_;
  state.pcr_address = pcr_address_;
  state.stack_base = stack_base_;
  state.stack_limit = stack_limit_;
  state.stack_alloc_base = stack_alloc_base_;
  state.stack_alloc_size = stack_alloc_size_;

  if (running_) {
    auto context = thread_state_->context();
    SaveContext(context, state);
    state.context.pc = pc;
  }

  stream->Write(&state, sizeof(ThreadSavedState));
  return true;
}

object_ref<XThread> XThread::Restore(KernelState* kernel_state, stream::ByteStream* stream) {
  // Kind-of a hack, but we need to set the kernel state outside of the object
  // constructor so it doesn't register a handle with the object table.
  auto thread = new XThread(nullptr);
  thread->kernel_state_ = kernel_state;

  if (!thread->RestoreObject(stream)) {
    return nullptr;
  }

  if (stream->Read<uint32_t>() != kThreadSaveSignature) {
    REXSYS_ERROR("Could not restore XThread - invalid magic!");
    return nullptr;
  }

  REXSYS_DEBUG("XThread {:08X}", thread->handle());

  thread->thread_name_ = stream->Read<std::string>();

  ThreadSavedState state;
  stream->Read(&state, sizeof(ThreadSavedState));
  thread->thread_id_ = state.thread_id;
  thread->main_thread_ = state.is_main_thread;
  thread->running_ = state.is_running;
  // state.apc_head is ignored - APCs live in guest-memory typed lists
  thread->tls_static_address_ = state.tls_static_address;
  thread->tls_dynamic_address_ = state.tls_dynamic_address;
  thread->tls_total_size_ = state.tls_total_size;
  thread->pcr_address_ = state.pcr_address;
  thread->stack_base_ = state.stack_base;
  thread->stack_limit_ = state.stack_limit;
  thread->stack_alloc_base_ = state.stack_alloc_base;
  thread->stack_alloc_size_ = state.stack_alloc_size;

  // Register now that we know our thread ID.
  kernel_state->RegisterThread(thread);

  // Create thread state
  thread->thread_state_ = std::make_unique<runtime::ThreadState>(
      thread->thread_id_, thread->stack_base_, thread->pcr_address_, kernel_state->memory());

  if (state.is_running) {
    auto context = thread->thread_state_->context();
    LoadContext(context, state);

    // Always retain when starting - the thread owns itself until exited.
    thread->RetainHandle();

    rex::thread::Thread::CreationParameters params;
    params.create_suspended = true;  // Not done restoring yet.
    params.stack_size = GuestHostStackBytes();  // port 58: switch_guest_stack_mb
    thread->thread_ = rex::thread::Thread::Create(params, [thread, state]() {
      // Set thread ID override. This is used by logging.
      rex::thread::set_current_thread_id(thread->handle());
      runtime::ThreadState::Bind(thread->thread_state_.get());

      std::string active_name;
      {
        std::lock_guard<std::mutex> lock(thread->thread_lock_);
        active_name = thread->thread_name_;
      }
      // Set name immediately, if we have one.
      thread->thread_->set_name(active_name);

      PROFILE_THREAD_ENTER(active_name.c_str());

      rex::thread::Own().xthread = thread;

      // Acquire any mutants
      for (auto mutant : thread->pending_mutant_acquires_) {
        uint64_t timeout = 0;
        auto status = mutant->Wait(0, 0, 0, &timeout);
        assert_true(status == X_STATUS_SUCCESS);
      }
      thread->pending_mutant_acquires_.clear();

      // Execute user code.
      thread->running_ = true;

      // TODO(tomc): do we need this? threads would need different restoration approach
      //             see XThread::Save
      REXSYS_ERROR("Thread restore not implemented");
      (void)state;

      rex::thread::Own().xthread = nullptr;

      PROFILE_THREAD_EXIT();

      // Release the self-reference to the thread.
      thread->ReleaseHandle();
    });
    assert_not_null(thread->thread_);

    // NOTE(tomc): if this is kept and processor notification dispatch is implemented,
    //             this needs to send a signal to the processor that a thread was started
  }

  return object_ref<XThread>(thread);
}

XHostThread::XHostThread(KernelState* kernel_state, uint32_t stack_size, uint32_t creation_flags,
                         std::function<int()> host_fn)
    : XThread(kernel_state, stack_size, 0, 0, 0, creation_flags, false), host_fn_(host_fn) {
  // NOTE(tomc): there was a start suspended check here before but I don't think we need it.
}

void XHostThread::Execute() {
  REXSYS_DEBUG("XThread::Execute thid {} (handle={:08X}, '{}', native={:08X}, <host>)", thread_id_,
               handle(), thread_name_, thread_->system_id());

  // Let the kernel know we are starting.
  kernel_state_->OnThreadExecute(this);

  // pgr3-nx (2026-12-01): a host thread that runs guest code (the audio worker calls the game's render-driver client)
  // starts its context's FPSCR from the host's word, as XThread::Execute does for a guest thread. Left at 0, the first
  // flush-mode switch of the guest code (enableFlushModeUnconditional: csr |= FlushMask; setcsr(csr)) wrote an MXCSR
  // with FTZ / DAZ and every exception mask clear: Project Gotham Racing 3's XAudio mixer then stopped the PC build with
  // C000008F (an inexact result) in its first second of sound (rr6-nx and kameo-nx met the same and masked it per game).
  // Port 484 (hardened: pgr3_xhostthread_fpscr_host, on; false: the context's FPSCR left as made, as before).
  if (thread_state_ && thread_state_->context() && REXCVAR_GET(pgr3_xhostthread_fpscr_host)) {
    thread_state_->context()->fpscr.InitHost();
  }

  int ret = host_fn_();

  // Exit.
  Exit(ret);
}

}  // namespace rex::system

// bejeweled3-nx (2026-10-22; port 55, from feedingfrenzy2-nx's SDK): the same layout as RexSetGuestThreadCoreLayout
// below, for the guest threads started from now on, each thread setting its own cores as it starts (XThread's thread
// body above). Called before the module is launched, it moves no running thread: RexSetGuestThreadCoreLayout re-masked
// the running guest threads under the object table's lock and hung Peggle's first frames on the console (and Banjo's
// first Swap in Ryujinx: banjo_renut_core_layout is off for it). A no-op elsewhere.
extern "C" void RexSetGuestThreadCoresAtStart(int main_core, uint32_t others_mask, int others_preferred) {
#if REX_PLATFORM_SWITCH
  g_guest_core_preferred.store(others_preferred, std::memory_order_relaxed);
  g_guest_core_mask.store(others_mask, std::memory_order_release);
  g_guest_main_core.store(main_core, std::memory_order_release);
#else
  (void)main_core;
  (void)others_mask;
  (void)others_preferred;
#endif
}

// banjo-nx (2026-10-20, from sa2-nx): the Switch's core layout for a game whose main thread does the game's work and its drawing (N&B and SA2
// with Renut's renderer: banjo_renut_core_layout). The guest main thread is pinned to 'main_core', every other guest
// thread, now and to come, gets 'others_mask' (preferring 'others_preferred'), so none of them shares the main
// thread's core: at the game threads' priority (0x3B) Horizon time-slices threads of a core in 10 ms slices. The host
// threads keep their own placement (the render thread on core 1). Returns the guest threads that will move. A no-op
// elsewhere.
//
// dishonored-nx (sa2-nx's, 2026-10-20, after banjo-nx's Ryujinx runs: 4 of 10 froze at the first Swap with the layout
// on, none with it off; port 103): no thread's cores are set by another thread any more (svcSetThreadCoreMask on a
// thread running elsewhere waits for it to leave its core, and the game's loader threads were busy). The layout is
// recorded with a new generation; the calling thread (the main thread, at its Swap) applies its own at once, every
// other guest thread its own at its next wait (ApplyGuestCoreLayoutAtWait), threads made later at their start.
extern "C" uint32_t RexSetGuestThreadCoreLayout(int main_core, uint32_t others_mask, int others_preferred) {
#if REX_PLATFORM_SWITCH
  using rex::system::XThread;
  g_guest_core_preferred.store(others_preferred, std::memory_order_relaxed);
  g_guest_core_mask.store(others_mask, std::memory_order_relaxed);
  g_guest_main_core.store(main_core, std::memory_order_relaxed);
  rex::system::g_guest_layout_gen.fetch_add(1, std::memory_order_acq_rel);
  rex::kernel::NextWaitGateGeneration();  // game-code batch 4, idea 256: every thread's next wait is a full one
  rex::system::ApplyGuestCoreLayoutAtWait();  // the caller's own, now
  auto* kernel = rex::system::kernel_state();
  if (!kernel) return 0;
  uint32_t moved = 0;
  for (auto& thread : kernel->object_table()->GetObjectsByType<XThread>())
    if (thread && thread->is_guest_thread() && thread->thread()) ++moved;
  return moved;
#else
  (void)main_core;
  (void)others_mask;
  (void)others_preferred;
  return 0;
#endif
}

// asura-nx (v1.0.0): a title's hook places its own thread; the guest core layout then leaves that thread alone (no key:
// nothing changes until a title calls them).
extern "C" void RexSwitchLockCurrentGuestThreadLayout(void) {
#if REX_PLATFORM_SWITCH
  t_layout_locked = true;
  rex::thread::Own().layout_applied = rex::system::g_guest_layout_gen.load(std::memory_order_acquire);
#endif
}

extern "C" bool RexSwitchSetCustomGuestThreadPlacement(int preferred_core, uint32_t core_mask, int priority) {
#if REX_PLATFORM_SWITCH
  if (t_guest_kind != 2) return false;
  t_layout_locked = true;
  rex::thread::Own().layout_applied = rex::system::g_guest_layout_gen.load(std::memory_order_acquire);
  bool ok = true;
  if (core_mask) ok = RexSwitchSetCurrentThreadMask(preferred_core, core_mask) && ok;
  if (priority >= 0) ok = RexSwitchSetCurrentThreadPriorityOk(priority) && ok;
  return ok;
#else
  (void)preferred_core;
  (void)core_mask;
  (void)priority;
  return false;
#endif
}

// Port 167 (from fnxf_xiii, its note of 2026-11-11): each guest thread's guest call chain, for the on-demand stall dump
// (app/src/profiler/stall_watch_switch.cpp, the file stall_dump: a game stuck while it still draws). Its r1 (current
// while it waits in a kernel call: the import reads its arguments from the context), then the back chain ([sp]) and
// each frame's saved lr ([back - 8]), only inside the thread's own guest stack (its KTHREAD's base and limit: fnxf_xiii's
// first walk read past a stack into an unmapped page and crashed). Lines into out (NUL-terminated); their length.
extern "C" size_t RexGuestCallChains(char* out, size_t cap) {
  if (!out || cap == 0)
    return 0;
  out[0] = 0;
  auto* ks = rex::system::kernel_state();
  if (!ks || !ks->object_table())
    return 0;
  auto* mem = ks->memory();
  size_t n = 0;
  for (const auto& t : ks->object_table()->GetObjectsByType<rex::system::XThread>()) {
    if (!t->is_guest_thread() || !t->thread_state() || !t->thread_state()->context())
      continue;
    const uint32_t r1 = uint32_t(t->thread_state()->context()->r1.u64);
    const auto* kt = t->guest_object() ? t->guest_object<rex::system::X_KTHREAD>() : nullptr;
    const uint32_t base = kt ? uint32_t(kt->stack_base) : 0, limit = kt ? uint32_t(kt->stack_limit) : 0;
    std::string chain;
    uint32_t sp = r1;
    for (int i = 0; i < 32 && limit && sp >= limit && sp + 4 <= base; ++i) {
      const uint32_t back = __builtin_bswap32(*mem->TranslateVirtual<const uint32_t*>(sp));
      if (back <= sp || back > base || back - 8 < limit)
        break;
      const uint32_t lr = __builtin_bswap32(*mem->TranslateVirtual<const uint32_t*>(back - 8));
      chain += fmt::format(" {:08X}", lr);
      sp = back;
    }
    const std::string line = fmt::format("[stall]   guest {:08X} \"{}\" r1 {:08X} (stack {:08X}-{:08X}):{}\n", t->handle(),
                                         t->name(), r1, limit, base, chain);
    if (n + line.size() + 1 > cap)
      break;
    std::memcpy(out + n, line.data(), line.size());
    n += line.size();
    out[n] = 0;
  }
  return n;
}
