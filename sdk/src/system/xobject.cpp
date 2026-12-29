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

#include <mutex>
#include <new>
#include <vector>
#include <rex/helper_rest.h>  // port 1733
#include <rex/hot_data.h>  // port 1463
#include <rex/latched_switch.h>  // port 459

#include <rex/chrono/clock.h>
#include <rex/cvar.h>
#include <rex/logging.h>  // port 534
#include <rex/memory/utils.h>
#include <rex/stream.h>
#include <rex/system/thread_state.h>
#include <rex/kernel/guest_block_hook.h>  // port 1171
#include <rex/system/kernel_state.h>
#include <rex/system/poll_streak.h>  // port 1171
#include <rex/system/util/string_utils.h>  // For TranslateAnsiStringAddress
#include <rex/system/wait_registry.h>
#include <rex/system/xobject.h>
#include <rex/system/stale_stash_rule.h>  // port 534 (tested)
#include <rex/system/guest_wait_priority.h>  // port 1002 (tested)
#include <rex/system/object_header_rule.h>  // port 1004 (tested)
// #include <rex/kernel/xboxkrnl/private.h>  // TODO: JIT only
#include <rex/system/xenumerator.h>
#include <rex/system/xevent.h>
#include <rex/system/xfile.h>
#include <rex/system/xmodule.h>
#include <rex/system/xmutant.h>
#include <rex/system/xnotifylistener.h>
#include <rex/system/xsemaphore.h>
#include <rex/system/xsymboliclink.h>
#include <rex/system/xthread.h>
#include <rex/sys_counters.h>
#include <rex/thread/mutex_in_line.h>  // port 1463
#include <rex/thread/unheld_wait.h>  // port 1674

#include "global_lock_spin.h"
#if REX_PLATFORM_SWITCH
#include "../core/threading_switch.h"  // port 1002
extern "C" [[gnu::nothrow]] uint32_t svcWaitForAddress(void* address, uint32_t type, int64_t value, int64_t ns);  // port 1911 (libnx's)

// Port 1002 (tekken6-nx, xsaja, 2026-12-26; timing only): rex/system/guest_wait_priority.h says how.
REXCVAR_DEFINE_INT32(guest_thread_priority_raise, 0, "Threading",
                     "Switch (tekken6-nx; timing only): the host priority (Horizon's: lower is higher, game threads run at "
                     "0x3B; 0x1C-0x3A) of a guest thread the game gave a priority of 1 to guest_thread_priority_raise_max: "
                     "sound and other short wake-ups. Set by the thread at its next blocking wait; never lowers a thread. 0 = "
                     "off, as before: which threads a game raises differs, and a busy one raised over the main thread costs "
                     "frame time")
    .range(0, 0x3B)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(guest_thread_priority_raise_max, 16, "Threading",
                     "The highest guest priority guest_thread_priority_raise is for (Tekken 6: its sound threads 1-16; a "
                     "drawing worker at 59, a quarter of a core, cost its main thread 1 ms a frame when raised too)")
    .range(1, 127)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(guest_frame_chain_priority, 0, "Threading",
                     "Switch (tekken6-nx; timing only): the host priority (0x1C-0x3A) of the guest threads that block on, or "
                     "release, the semaphore the game's main thread blocks on most often (chosen again every 600 of its "
                     "blocking semaphore waits). Never lowers a thread. 0 = off, as before: only a game whose main thread waits "
                     "for its workers on one semaphore every frame gains (Tekken 6: its wait 3.0 -> 1.3 ms a frame, with 0x3A "
                     "here and guest_thread_priority_raise 0x39 for the sound threads this held up)")
    .range(0, 0x3B)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
#endif

// Port 534 (wwe2k14-nx, its 7a289a92; rex/system/stale_stash_rule.h): a stashed handle is answered for an event,
// mutant or semaphore header only when it names a live object of that kind; a critical section's initialisation clears
// the wait list words (kernel/xboxkrnl/xboxkrnl_rtl.cpp).
REXCVAR_DEFINE_BOOL(kernel_stale_stash_check, true, "Kernel",
                    "A dispatcher header's stashed handle (memory that once held a kernel object) is used for an "
                    "event, mutant or semaphore only when it names a live object of that kind, else a new object "
                    "replaces it; a critical section's initialisation clears its stash, as the 360 kernel's does. "
                    "false: any stash is used as it is (a reused section could signal another object)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// Port 1004 (spongebob-nx and kanelynch-nx, iqbalriz, from gtav-nx 45de3d7b, 2026-12-26; hardened): see ObjectOfHeader.
REXCVAR_DEFINE_BOOL(kernel_object_header_lookup, true, "Kernel",
                    "An object the host made with a guest block is found by that block's address whatever the block holds (its "
                    "handle is kept in the object header in front), and ObReferenceObjectByHandle gives a file, mutant or timer "
                    "a block of its own, so that ObDereferenceObject drops the reference. false: only by the stash in a "
                    "dispatcher header, as before (an enumerator's own fields lie over it: its pointer became a new event, "
                    "written into it, and the enumerator was never freed; a file's pointer was 0)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// Port 472: see SetMutexReleasedDuringGuestWaits (rex/system/xobject.h).
namespace {
// Gives the thread's mutex up for one blocking wait (none for a poll, which does not block).
// Port 1911 (idea 9502): the thread's two pointers are read before Blocked's release store, which holds every load behind it.
class GuestWaitRelease {
 public:
  GuestWaitRelease(bool blocks, const rex::thread::OwnLine& own)
      : mutex_(blocks ? own.given_up_in_waits : nullptr), blocked_(blocks ? own.poster : nullptr) {
    if (mutex_) [[unlikely]]
      mutex_->unlock();
  }
  ~GuestWaitRelease() {
    if (mutex_) [[unlikely]]
      mutex_->lock();
  }
  GuestWaitRelease(const GuestWaitRelease&) = delete;
  GuestWaitRelease& operator=(const GuestWaitRelease&) = delete;

 private:
  std::mutex* const mutex_;
  const rex::helper_rest::Blocked blocked_;  // port 1733: the memory helpers sleep while the threads that post are all in here
};
}  // namespace

void rex::system::SetMutexReleasedDuringGuestWaits(std::mutex* mutex) {
  rex::thread::Own().given_up_in_waits = mutex;
}

// Port 1171 (mf2_nx, MasaGratoR's kernel_poll_block_after and kernel_poll_yield, 2026-12-26; rex/system/poll_streak.h):
// a thread that does nothing but poll one object waits for it, and a poll that finds nothing need not give its core
// away. Mafia II, the peer's profile: half of the main thread's samples in the yield after a poll. Both change when
// threads run, so both are off; the console's own poll answers at once and yields nothing.
REXCVAR_DEFINE_BOOL(kernel_poll_waits_object, false, "Kernel",
                    "Port 1171 (mf2_nx): a guest thread that polls one kernel object in a tight loop (zero-timeout waits "
                    "that find nothing, kernel_poll_waits_after of them in a row) waits on that object instead, up to "
                    "1 ms: it runs the moment the object is signaled instead of sleeping a blind 100 us "
                    "(switch_yield_backoff). Off: a loop that also watches something else would look at it once a "
                    "millisecond. In-run A/B 1000")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(kernel_poll_waits_after, 16, "Kernel",
                     "kernel_poll_waits_object: the polls in a row before a poll waits on its object")
    .range(2, 100000)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(kernel_poll_waits_gap_us, 20, "Kernel",
                     "kernel_poll_waits_object: a poll that starts later than this after the one before (microseconds) "
                     "begins a new row (the thread worked in between); mf2_nx uses 50")
    .range(1, 1000)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(kernel_poll_no_yield, false, "Kernel",
                    "Port 1171 (mf2_nx): a zero-timeout wait that finds nothing answers at once, as the console's does; "
                    "it yields the core before (up to a 10 ms slice for another thread of the same priority, with the "
                    "poller's work behind it). Off: a loop that only polls then never lets such a thread run; turn it on "
                    "with kernel_poll_waits_object. In-run A/B 1001")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace {
constexpr uint32_t kPollWaitsAbOff = 4u, kPollNoYieldAbOff = 8u;  // rex::kernel::g_kernel_fast.off
bool PollAbOff(uint32_t bit) {
  return (rex::kernel::g_kernel_fast.off.load(std::memory_order_relaxed) & bit) != 0;
}
// {after, gap}; after 0: the key is off. One word, latched (a guard's load-acquire a poll otherwise, port 459).
rex::system::PollRule PollRuleNow() {
  static std::atomic<int64_t> latch{std::numeric_limits<int64_t>::min()};
  const int32_t word = ::rex::LatchedInt(latch, [] {
    if (!REXCVAR_GET(kernel_poll_waits_object)) return int32_t(0);
    return int32_t(std::clamp(REXCVAR_GET(kernel_poll_waits_after), 2, 100000)) * 1024 +
           int32_t(std::clamp(REXCVAR_GET(kernel_poll_waits_gap_us), 1, 1000));
  });
  if (word == 0 || PollAbOff(kPollWaitsAbOff)) return {};
  return {uint32_t(word) / 1024u, int64_t(uint32_t(word) % 1024u) * 1000};
}
bool PollYields() {
  static std::atomic<int8_t> latch{0};
  return !::rex::LatchedFlag(latch, [] { return bool(REXCVAR_GET(kernel_poll_no_yield)); }) ||
         PollAbOff(kPollNoYieldAbOff);
}
thread_local rex::system::PollStreak t_poll_streak;

// One guest wait as poll_streak.h sees it: made before the wait, asked after it.
class PollWait {
 public:
  // timeout: the wait's; made 1 ms when the poll waits on its object.
  void Begin(const void* object, std::chrono::milliseconds& timeout) {
    poll_ = timeout.count() == 0;
    waits_ = false;
    rule_ = PollRuleNow();
    if (rule_.after == 0) return;
    if (!poll_) {
      t_poll_streak.Break();
      return;
    }
    waits_ = t_poll_streak.Begin(rule_, object, int64_t(rex::system::waitreg::NowNs()));
    if (waits_) {
      // The thread is about to block: a draw run it holds open is published first, as before any wait that may block
      // (prototype_poll_keeps_draw_run left it open for the poll).
      rex::kernel::RunGuestBlockHook();
      timeout = std::chrono::milliseconds(1);
    }
  }
  // The wait timed out: the yield it makes (none after a poll that waited: it slept already).
  void TimedOut() {
    if (!waits_) {
      if (!poll_ || PollYields())
        rex::thread::MaybeYield();
      else
        rex::thread::SyncMemory();  // MaybeYield's barrier
    }
    End(true);
  }
  // It ended in any other way.
  void Answered() { End(false); }

 private:
  void End(bool timed_out) {
    if (rule_.after != 0 && poll_) t_poll_streak.End(timed_out, int64_t(rex::system::waitreg::NowNs()));
  }
  rex::system::PollRule rule_;
  bool poll_ = false;
  bool waits_ = false;
};
}  // namespace

// Port 166 (from fnxf_xiii): a wait with an absolute timeout (a guest system time) waits until that time; it timed out
// at once before (0 ms). A fix, so off by default here.
REXCVAR_DEFINE_BOOL(banjo_wait_absolute_timeouts, false, "Kernel",
                    "A guest wait with an absolute timeout waits until that time by the guest clock (off: it times out "
                    "at once, as before)");

// Port 167 (from fnxf_xiii, its notes of 2026-10-22 and 10-25): wait_registry.h WaitGuestCallers.
void rex::system::waitreg::WaitGuestCallers(uint32_t out[5]) {
  for (int i = 0; i < 5; ++i)
    out[i] = 0;
  auto* thread = rex::system::XThread::GetCurrentThread();
  auto* ts = rex::runtime::ThreadState::Get();
  if (!thread || !ts || !ts->context() || !thread->is_guest_thread())
    return;
  out[0] = uint32_t(ts->context()->lr);
  // The guest stack's back chain: each frame's word 0 is the caller's r1, and a function that calls saves its LR at
  // -8 from that. Only inside the thread's own stack (KTHREAD stack_limit..stack_base): the outermost frame's back
  // chain points at the stack's top, past which nothing is mapped (fnxf_xiii read guest 0x70300000 there and faulted).
  auto* kt = thread->guest_object<rex::system::X_KTHREAD>();
  const uint32_t stack_high = kt ? uint32_t(kt->stack_base) : 0, stack_low = kt ? uint32_t(kt->stack_limit) : 0;
  auto in_stack = [&](uint32_t a) { return stack_low && a >= stack_low && a + 4 <= stack_high; };
  auto* mem = rex::system::kernel_state()->memory();
  uint32_t frame = ts->context()->r1.u32;
  for (int i = 1; i < 5 && in_stack(frame); ++i) {
    const uint32_t prev = rex::memory::load_and_swap<uint32_t>(mem->TranslateVirtual(frame));
    if (prev <= frame || !in_stack(prev - 8))
      break;
    out[i] = rex::memory::load_and_swap<uint32_t>(mem->TranslateVirtual(prev - 8));
    frame = prev;
  }
}

REXCVAR_DECLARE(bool, kernel_handle_lookup_striped);  // port 401: system/util/object_table.cpp

namespace rex::system {

#if REX_PLATFORM_SWITCH
// Port 1002: guest_wait_priority.h.
namespace {
const GuestWaitPriorityKeys& WaitPriorityKeys() {
  static const GuestWaitPriorityKeys keys = [] {
    // Above 0x1C are the system's own; 0x3B is what game threads have.
    auto host = [](int32_t v) { return v >= 0x1C && v < 0x3B ? v : 0; };
    return GuestWaitPriorityKeys{host(REXCVAR_GET(guest_thread_priority_raise)),
                                 REXCVAR_GET(guest_thread_priority_raise_max),
                                 host(REXCVAR_GET(guest_frame_chain_priority))};
  }();
  return keys;
}
std::atomic<uint64_t> g_frame_chain_object{0};  // the XObject's address (compared only)

[[gnu::noinline, gnu::cold]] void FollowGuestWaitPriority(const XObject* object, bool released) {
  XThread* thread = XThread::Current();
  if (!thread || !thread->is_guest_thread()) return;
  const GuestWaitPriorityKeys& keys = WaitPriorityKeys();
  thread_local uint64_t in_chain_of = 0;
  if (keys.chain && object && object->type() == XObject::Type::Semaphore) {
    const uint64_t id = reinterpret_cast<uintptr_t>(object);
    if (!released && thread->main_thread()) {
      static MostWaitedObject most;  // only the main thread's waits
      if (const uint64_t chosen = most.Note(id)) g_frame_chain_object.store(chosen, std::memory_order_relaxed);
    }
    if (id == g_frame_chain_object.load(std::memory_order_relaxed)) in_chain_of = id;
  }
  // `own`: this thread's priority without the keys; `applied`: what it was given last (0: nothing yet).
  thread_local int32_t own = 0, applied = 0;
  const bool in_chain = in_chain_of != 0 && in_chain_of == g_frame_chain_object.load(std::memory_order_relaxed);
  if (applied && GuestWaitHostPriority(keys, own, thread->priority(), in_chain) == applied) return;
  const int32_t now = RexSwitchCurrentThreadPriority();
  if (now < 0) return;
  if (now != applied) own = now;  // the first time, or something else (a layout, a named priority) set it since
  const int32_t host = GuestWaitHostPriority(keys, own, thread->priority(), in_chain);
  const bool ok = host == now || RexSwitchSetCurrentThreadPriorityOk(host);
  applied = host;  // (refused: not asked for again at every wait)
  static std::atomic<uint32_t> told{0};
  if (host != now && told.fetch_add(1, std::memory_order_relaxed) < 64)
    REXSYS_INFO("[guest_wait_priority] {} (guest priority {}{}): host priority {:#x} -> {:#x}{}", thread->name(),
                thread->priority(), in_chain ? ", frame chain" : "", now, host, ok ? "" : " REFUSED");
}
}  // namespace

void NoteGuestWaitPriority(const XObject* object, bool released) {
  static std::atomic<int8_t> on_latch{0};  // port 459's way
  if (::rex::LatchedFlag(on_latch, [] { return WaitPriorityKeys().raise != 0 || WaitPriorityKeys().chain != 0; }))
      [[unlikely]]
    FollowGuestWaitPriority(object, released);
}
#endif


// Port 1463 (host code round, 2026-12-27; ideas 6620 to 6624): what a wait does besides waiting, for keys that are off (the
// priorities of port 1002, the polls of port 1171) and for the stall watchdog, asked in one byte and one word instead of
// seven places, each with a latched byte or a flag of its own. The wait itself is what is left in XObject::Wait and WaitMultiple.
namespace {
constexpr uint8_t kWaitKeysRead = 1, kWaitKeysOn = 2;
std::atomic<uint8_t> g_wait_keys{0};  // 0: not read yet (the first wait goes the long way, which reads them)

[[gnu::always_inline]] inline bool WaitIsPlain() {
  constexpr uint32_t kOdd = rex::kernel::kWaitGateTerminate | rex::kernel::kWaitGateNotes;
  return LoadPlain(g_wait_keys) == kWaitKeysRead && (LoadPlain(rex::kernel::g_wait_gate) & kOdd) == 0;
}

// The long way's part: before the wait and after it, in the order they always had.
class OddWait {
 public:
  using Milliseconds = std::chrono::milliseconds;
  // (No member is touched by a plain wait.)
  OddWait() {}
  OddWait(const OddWait&) = delete;
  OddWait& operator=(const OddWait&) = delete;

  // timed: the caller gave a timeout. Returns the time to wait.
  [[gnu::noinline]] Milliseconds BeginOne(XObject* object, Milliseconds timeout, bool timed) {
    LatchKeys();
    if (timeout.count() != 0) NoteGuestWaitPriority(object, false);  // port 1002
    XThread::CheckTitleTermination();
    (new (&poll_wait_) PollWait)->Begin(object, timeout);  // port 1171: may make a poll wait on its object for 1 ms
    // blur-nx (2026-11-14, rex/system/wait_registry.h): the stall dumps' record of a blocked wait (polls are not marked).
    waitreg::Begin(FirstHandle(object), uint32_t(object->type()), 1, waitreg::kWaitOne,
                   timed ? int64_t(timeout.count()) : -1);
    // Port 592 (Theft4-NX U45): the object's guest address (an event inside a guest critical section: the dump names the
    // section's owner) and this thread's KTHREAD, while the watchdog notes the waits (timeout 0: Begin noted nothing).
    if (waitreg::ObjectNotesOn() && timeout.count() != 0) [[unlikely]] {
      XThread* self = XThread::Current();
      const uint32_t guest = object->guest_object();
      waitreg::NoteObjectSlow(guest, guest ? object->memory()->TranslateVirtual<const uint8_t*>(guest) : nullptr,
                              self ? self->guest_object() : 0u);
    }
    return timeout;
  }
  [[gnu::noinline]] Milliseconds BeginMany(XObject** objects, uint32_t count, bool wait_any, Milliseconds timeout, bool timed) {
    LatchKeys();
    XThread::CheckTitleTermination();
    (new (&poll_wait_) PollWait)->Begin(count ? PollKeyOf(objects, count, wait_any) : nullptr, timeout);  // port 1171
    if (timeout.count() != 0) NoteGuestWaitPriority(nullptr, false);  // port 1002
    waitreg::Begin(count == 0 ? 0u : FirstHandle(objects[0]), count == 0 ? 0u : uint32_t(objects[0]->type()), count,
                   wait_any ? waitreg::kWaitAny : waitreg::kWaitAll, timed ? int64_t(timeout.count()) : -1);
    return timeout;
  }
  // The wait is over; then, once the caller has asked whether the title is ending: how it ended.
  void End() { waitreg::EndSlow(); }  // (it knows whether this wait was noted)
  [[gnu::noinline]] void Ended(bool timed_out) {
    if (timed_out)
      poll_wait_.TimedOut();  // MaybeYield, but for port 1171
    else
      poll_wait_.Answered();
  }

 private:
  static uint32_t FirstHandle(XObject* object) {
    const auto& handles = object->handles();
    return handles.empty() ? 0u : uint32_t(handles[0]);
  }
  static void LatchKeys() {
    if (g_wait_keys.load(std::memory_order_relaxed) != 0) return;
    bool on = REXCVAR_GET(kernel_poll_waits_object) || REXCVAR_GET(kernel_poll_no_yield);
#if REX_PLATFORM_SWITCH
    on = on || WaitPriorityKeys().raise != 0 || WaitPriorityKeys().chain != 0;
#endif
    g_wait_keys.store(uint8_t(kWaitKeysRead | (on ? kWaitKeysOn : 0)), std::memory_order_relaxed);
  }
  union {
    PollWait poll_wait_;  // made by Begin*
  };
};
}  // namespace

XObject::XObject(Type type) : kernel_state_(nullptr), pointer_ref_count_(1), type_(type) {
  handles_.reserve(10);
}

XObject::XObject(KernelState* kernel_state, Type type)
    : kernel_state_(kernel_state),
      type_(type),
      pointer_ref_count_(1),
      guest_object_ptr_(0),
      allocated_guest_object_(false) {
  handles_.reserve(10);

  // TODO: Assert kernel_state != nullptr in this constructor.
  if (kernel_state) {
    kernel_state->object_table()->AddHandle(this, nullptr);
  }
}

XObject::~XObject() {
  // TODO: these are being asserted true... find out why
  // assert_true(handles_.empty());
  // assert_zero(pointer_ref_count_);

  if (allocated_guest_object_) {
    uint32_t ptr = guest_object_ptr_ - sizeof(X_OBJECT_HEADER);
    auto header = memory()->TranslateVirtual<X_OBJECT_HEADER*>(ptr);

    // Free the object creation info
    if (header->object_type_ptr) {
      memory()->SystemHeapFree(header->object_type_ptr);
    }

    memory()->SystemHeapFree(ptr);
  }
}

rex::Runtime* XObject::emulator() const {
  return kernel_state_->emulator_;
}
rex::memory::Memory* XObject::memory() const {
  return kernel_state_->memory();
}

void XObject::RetainHandle() {
  kernel_state_->object_table()->RetainHandle(handles_[0]);
}

bool XObject::ReleaseHandle() {
  // FIXME: Return true when handle is actually released.
  return kernel_state_->object_table()->ReleaseHandle(handles_[0]) == X_STATUS_SUCCESS;
}

X_STATUS XObject::Delete() {
  if (kernel_state_ == nullptr) {
    // Fake return value for api-scanner
    return X_STATUS_SUCCESS;
  } else {
    if (!name_.empty()) {
      kernel_state_->object_table()->RemoveNameMapping(name_);
    }
    return kernel_state_->object_table()->RemoveHandle(handles_[0]);
  }
}

bool XObject::SaveObject(stream::ByteStream* stream) {
  stream->Write<uint32_t>(allocated_guest_object_);
  stream->Write<uint32_t>(guest_object_ptr_);

  stream->Write(uint32_t(handles_.size()));
  stream->Write(&handles_[0], handles_.size() * sizeof(X_HANDLE));

  return true;
}

bool XObject::RestoreObject(stream::ByteStream* stream) {
  allocated_guest_object_ = stream->Read<uint32_t>() > 0;
  guest_object_ptr_ = stream->Read<uint32_t>();

  handles_.resize(stream->Read<uint32_t>());
  stream->Read(&handles_[0], handles_.size() * sizeof(X_HANDLE));

  // Restore our pointer to our handles in the object table.
  for (size_t i = 0; i < handles_.size(); i++) {
    kernel_state_->object_table()->RestoreHandle(handles_[i], this);
  }

  return true;
}

bool XObject::Save(stream::ByteStream* stream) {
  switch (type_) {
    case Type::Event:
      return static_cast<XEvent*>(this)->Save(stream);
    case Type::File:
      return static_cast<XFile*>(this)->Save(stream);
    case Type::Module:
      return static_cast<XModule*>(this)->Save(stream);
    case Type::Mutant:
      return static_cast<XMutant*>(this)->Save(stream);
    case Type::NotifyListener:
      return static_cast<XNotifyListener*>(this)->Save(stream);
    case Type::Semaphore:
      return static_cast<XSemaphore*>(this)->Save(stream);
    case Type::SymbolicLink:
      return static_cast<XSymbolicLink*>(this)->Save(stream);
    case Type::Thread:
      return static_cast<XThread*>(this)->Save(stream);
    default:
      return false;
  }
}

object_ref<XObject> XObject::Restore(KernelState* kernel_state, Type type,
                                     stream::ByteStream* stream) {
  switch (type) {
    case Type::Enumerator:
      break;
    case Type::Event:
      return XEvent::Restore(kernel_state, stream);
    case Type::File:
      return XFile::Restore(kernel_state, stream);
    case Type::IOCompletion:
      break;
    case Type::Module:
      return XModule::Restore(kernel_state, stream);
    case Type::Mutant:
      return XMutant::Restore(kernel_state, stream);
    case Type::NotifyListener:
      return XNotifyListener::Restore(kernel_state, stream);
    case Type::Semaphore:
      return XSemaphore::Restore(kernel_state, stream);
    case Type::Session:
      break;
    case Type::Socket:
      break;
    case Type::SymbolicLink:
      return XSymbolicLink::Restore(kernel_state, stream);
    case Type::Thread:
      return XThread::Restore(kernel_state, stream);
    case Type::Timer:
      break;
    case Type::Undefined:
      break;
  }

  assert_always("No restore handler exists for this object!");
  return nullptr;
}

void XObject::SetAttributes(uint32_t obj_attributes_ptr) {
  if (!obj_attributes_ptr) {
    return;
  }

  auto name = util::TranslateAnsiStringAddress(
      memory(),
      memory::load_and_swap<uint32_t>(memory()->TranslateVirtual(obj_attributes_ptr + 4)));
  if (!name.empty()) {
    name_ = std::string(name);
    kernel_state_->object_table()->AddNameMapping(name_, handles_[0]);
  }
}

uint32_t XObject::TimeoutTicksToMs(int64_t timeout_ticks) {
  if (timeout_ticks > 0) {
    // Absolute time, based on January 1, 1601.
    if (REXCVAR_GET(banjo_wait_absolute_timeouts)) {
      // Port 166 (from fnxf_xiii): the time left until then by the guest system clock (0 when it has passed).
      const int64_t now = static_cast<int64_t>(rex::chrono::Clock::QueryGuestSystemTime());
      if (timeout_ticks <= now)
        return 0;
      const uint64_t ms = static_cast<uint64_t>(timeout_ticks - now) / 10000;
      return ms >= 0xFFFFFFFEull ? 0xFFFFFFFEu : static_cast<uint32_t>(ms);
    }
    // TODO(benvanik): convert time to relative time.
    assert_always();
    return 0;
  } else if (timeout_ticks < 0) {
    // Relative time.
    return (uint32_t)(-timeout_ticks / 10000);  // Ticks -> MS
  } else {
    return 0;
  }
}

// A guest wait's timeout in the host's milliseconds (max(): none). Zero is zero at any clock.
static std::chrono::milliseconds HostTimeout(uint32_t ms) {
  return std::chrono::milliseconds(chrono::ScaleGuestMillis(ms));
}

X_STATUS XObject::Wait(uint32_t wait_reason, uint32_t processor_mode, uint32_t alertable,
                       uint64_t* opt_timeout) {
  const rex::thread::OwnLine& own = rex::thread::Own();
  GuestCoreLayoutAtWait(own);  // dishonored-nx (sa2-nx's; port 103)
  REX_SYS_CENSUS(rex::syscount::kCensusWait, 1);
  if (type_ == Type::Mutant) REX_SYS_CENSUS(rex::syscount::kCensusMutantWait, 1);  // port 405
  // (Port 1463, idea 6624: an event, most of what is waited for, without the virtual call.)
  auto wait_handle = type_ == Type::Event ? static_cast<XEvent*>(this)->XEvent::GetWaitHandle() : GetWaitHandle();
  if (!wait_handle) {
    // Object doesn't support waiting.
    return X_STATUS_SUCCESS;
  }

  std::chrono::milliseconds timeout_ms = !opt_timeout       ? std::chrono::milliseconds::max()
                                         : *opt_timeout == 0 ? std::chrono::milliseconds(0)
                                                             : HostTimeout(TimeoutTicksToMs(*opt_timeout));
  const bool poll = timeout_ms.count() == 0;
  // Port 1463: the title's end, the keys that change a wait and the stall watch's notes.
  OddWait odd;
  const bool plain = WaitIsPlain();
  if (!plain) [[unlikely]]
    timeout_ms = odd.BeginOne(this, timeout_ms, opt_timeout != nullptr);
  const auto result = [&] {
    const GuestWaitRelease release(timeout_ms.count() != 0, own);  // port 472
    return rex::thread::Wait(wait_handle, alertable ? true : false, timeout_ms);
  }();
  if (!plain) [[unlikely]]
    odd.End();
  if (rex::kernel::TitleIsEnding()) [[unlikely]]
    XThread::CheckTitleTermination();
  // blur-nx (2026-11-13, #57 / #34's census, PC): polls, and their timeouts.
  if (poll) REX_SYS_CENSUS(rex::syscount::kCensusWaitPoll, 1);
  if (!plain) [[unlikely]]
    odd.Ended(result == rex::thread::WaitResult::kTimeout);
  switch (result) {
    case rex::thread::WaitResult::kSuccess:
      REX_SYS_CENSUS(rex::syscount::kCensusWaitSignalled, 1);
      if (type_ == Type::Mutant) WaitCallback();  // (port 1463: XMutant's is the only one)
      return X_STATUS_SUCCESS;
    case rex::thread::WaitResult::kUserCallback:
      // Or X_STATUS_ALERTED?
      return X_STATUS_USER_APC;
    case rex::thread::WaitResult::kTimeout:
      if (poll) REX_SYS_CENSUS(rex::syscount::kCensusWaitPollTimeout, 1);
      if (plain) [[likely]]
        rex::thread::MaybeYield();  // (else in Ended)
      return X_STATUS_TIMEOUT;
    default:
    case rex::thread::WaitResult::kAbandoned:
    case rex::thread::WaitResult::kFailed:
      return X_STATUS_ABANDONED_WAIT_0;
  }
}

// Port 1674 (host code round 2, 2026-12-27; ideas 7750 to 7757): Wait above for an event known by its word alone: no reference to
// the object, two virtual calls and three functions fewer on the way into the kernel (rex/thread/unheld_wait.h says why the
// event may go meanwhile). In the order Wait has it: the layout, the mutex given up, the wait, the title's end, the yield.
// Port 1677 (idea 7784): and for a semaphore. look(&taken): a poll's; block(timeout): the wait; both false / kNothingDone for the
// long way.
#if defined(__SWITCH__)
namespace {
struct WordArbiter {
  static void WaitIfEqual(std::atomic<uint32_t>* at, uint32_t value, int64_t ns) {
    // (Port 1911: RexSwitchWaitIfEqual without the function around it: nobody asks here whether the time ran out.)
    constexpr uint32_t kWhileEqual = 2;  // ArbitrationType_WaitIfEqual
    svcWaitForAddress(at, kWhileEqual, int64_t(int32_t(value)), ns);
  }
};
}  // namespace
template <typename Look, typename Block>
[[gnu::always_inline]] inline bool XObject::WaitWithoutObject(const uint64_t* opt_timeout, X_STATUS* status, Look look, Block block) {
  if (!WaitIsPlain()) [[unlikely]]
    return false;
  std::chrono::milliseconds timeout = std::chrono::milliseconds::max();
  if (opt_timeout) [[unlikely]] {  // (port 1911: nearly every wait that blocks has none)
    timeout = *opt_timeout == 0 ? std::chrono::milliseconds(0) : HostTimeout(TimeoutTicksToMs(*opt_timeout));
    if (timeout.count() == 0) {  // a poll
      ApplyGuestCoreLayoutAtWait();
      bool taken;
      if (!look(&taken)) [[unlikely]]
        return false;
      if (!taken) rex::thread::MaybeYield();
      *status = taken ? X_STATUS_SUCCESS : X_STATUS_TIMEOUT;
      return true;
    }
  }
  const rex::thread::OwnLine& own = rex::thread::Own();
  GuestCoreLayoutAtWait(own);
  rex::thread::UnheldWait result;
  {
    const GuestWaitRelease release(true, own);  // port 472
    result = block(timeout);
  }
  if (result == rex::thread::UnheldWait::kNothingDone) [[unlikely]]
    return false;
  if (rex::kernel::TitleIsEnding()) [[unlikely]]
    XThread::CheckTitleTermination();
  *status = X_STATUS_SUCCESS;
  if (result == rex::thread::UnheldWait::kTimeout) {
    rex::thread::MaybeYield();
    *status = X_STATUS_TIMEOUT;
  }
  return true;
}
#endif

bool XObject::WaitOnWord(rex::thread::EventWord& word, const uint64_t* opt_timeout, X_STATUS* status) {
#if defined(__SWITCH__)
  if (word.closed()) [[unlikely]]
    return false;
  return WaitWithoutObject(
      opt_timeout, status,
      [&word](bool* taken) {
        const auto step = word.Look();
        *taken = step == rex::thread::EventWord::Step::kTaken;
        return step != rex::thread::EventWord::Step::kClosed;
      },
      [&word](std::chrono::milliseconds timeout) {
        bool late_grant = false;  // (port 405)
        const auto result = rex::thread::WaitUnheld<WordArbiter, XObject>(
            word, timeout, 100'000'000,
            [](XObject& owner, uint32_t start, bool infinite, std::chrono::steady_clock::time_point deadline) {
              return static_cast<XEvent&>(owner).event_->GoOnWaiting(start, infinite, deadline) == rex::thread::WaitResult::kSuccess;
            },
            &late_grant);
        if (late_grant) [[unlikely]]
          REX_SYS_SWITCH_COUNT(rex::syscount::kSwitchLateGrant, 1);
        return result;
      });
#else
  (void)word, (void)opt_timeout, (void)status;  // (no event has such a word there)
  return false;
#endif
}

bool XObject::WaitOnWord(rex::thread::SemaphoreWord& word, const uint64_t* opt_timeout, X_STATUS* status) {
#if defined(__SWITCH__)
  return WaitWithoutObject(
      opt_timeout, status,
      [&word](bool* taken) {
        *taken = word.TryTake();
        return *taken || word.Empty();
      },
      [&word](std::chrono::milliseconds timeout) {
        return rex::thread::WaitUnheld<WordArbiter, XObject>(
            word, timeout, rex::thread::kSemaphoreSafetyNs,
            [](XObject& owner, rex::thread::HeldStep at, uint32_t* seen, std::chrono::steady_clock::time_point deadline) {
              return static_cast<XSemaphore&>(owner).semaphore_->StepUnderMutex(at, seen, deadline);
            });
      });
#else
  (void)word, (void)opt_timeout, (void)status;
  return false;
#endif
}

// Port 1914 (host code round, 2026-12-28; idea 9530): an event that a wait on several objects has used keeps its state under its mutex for good
// (event_word.h, closed), and each set or reset of it went the import's full way: the object by its header, the table's lock and look-up, the
// event's word tried twice more. The word knows its owner. (What else XEvent::Set and Reset do is for events without a published word and for
// the notes that shut the gate.)
bool XObject::ChangeClosedEvent([[maybe_unused]] rex::thread::EventWord& word, [[maybe_unused]] bool set) {
#if defined(__SWITCH__)
  XObject* const owner = rex::thread::WordOwners::Retain<XObject>(word);
  if (!owner) [[unlikely]]
    return false;
  rex::thread::Event& event = *static_cast<XEvent&>(*owner).event_;
  if (set)
    event.SetClosed();
  else
    event.Reset();
  owner->Release();
  return true;
#else
  return false;
#endif
}

// Port 1677 (idea 7783): a release straight from the import that finds threads asleep on the word: no look-up, no mutex.
bool XObject::ReleaseToBlocked([[maybe_unused]] rex::thread::SemaphoreWord& word, [[maybe_unused]] uint32_t units,
                               [[maybe_unused]] int32_t* previous) {
#if defined(__SWITCH__)
  int32_t wake;
  if (!WaitIsPlain() || word.GiveBlocked(units, previous, &wake) != rex::thread::SemaphoreWord::Give::kDone) [[unlikely]]
    return false;
  if (wake != 0) RexSwitchWakeAddress(reinterpret_cast<volatile uint32_t*>(word.address()), wake);
  return true;
#else
  return false;  // (nobody sleeps on the word there)
#endif
}

bool XObject::EndEmptyPoll() {
  if (!WaitIsPlain()) [[unlikely]]
    return false;
  ApplyGuestCoreLayoutAtWait();
  rex::thread::MaybeYield();
  return true;
}

X_STATUS XObject::SignalAndWait(XObject* signal_object, XObject* wait_object, uint32_t wait_reason,
                                uint32_t processor_mode, uint32_t alertable,
                                uint64_t* opt_timeout) {
  ApplyGuestCoreLayoutAtWait();  // dishonored-nx (sa2-nx's; port 103)
  if (wait_object->type() == Type::Event) {  // port 405: thread_event_pulse_exact's arm acts on these
    REX_SYS_CENSUS(rex::syscount::kCensusSignalWaitEvent, 1);
    REX_SYS_SWITCH_COUNT(rex::syscount::kSwitchSignalWaitEvent, 1);
  }
  auto timeout_ms = opt_timeout ? std::chrono::milliseconds(chrono::Clock::ScaleGuestDurationMillis(
                                      TimeoutTicksToMs(*opt_timeout)))
                                : std::chrono::milliseconds::max();

  // blur-nx (2026-11-14, rex/system/wait_registry.h): the stall dumps' record of a blocked wait (polls are not marked).
  if (signal_object->type() == Type::Semaphore) NoteGuestWaitPriority(signal_object, true);  // port 1002
  if (timeout_ms.count() != 0) NoteGuestWaitPriority(wait_object, false);
  waitreg::NoteSignalOf(signal_object,
                        signal_object->type() == Type::Event ? uint32_t(waitreg::kSet) : uint32_t(waitreg::kRelease));
  waitreg::Begin(wait_object->handles_.empty() ? 0u : uint32_t(wait_object->handles_[0]), uint32_t(wait_object->type_), 1,
                 waitreg::kSignalAndWait, opt_timeout ? int64_t(timeout_ms.count()) : -1);
  auto result = [&] {
    const GuestWaitRelease release(timeout_ms.count() != 0, rex::thread::Own());  // port 472
    return rex::thread::SignalAndWait(signal_object->GetWaitHandle(), wait_object->GetWaitHandle(),
                                      alertable ? true : false, timeout_ms);
  }();
  waitreg::End();
  switch (result) {
    case rex::thread::WaitResult::kSuccess:
      wait_object->WaitCallback();
      return X_STATUS_SUCCESS;
    case rex::thread::WaitResult::kUserCallback:
      // Or X_STATUS_ALERTED?
      return X_STATUS_USER_APC;
    case rex::thread::WaitResult::kTimeout:
      rex::thread::MaybeYield();
      return X_STATUS_TIMEOUT;
    default:
    case rex::thread::WaitResult::kAbandoned:
    case rex::thread::WaitResult::kFailed:
      return X_STATUS_ABANDONED_WAIT_0;
  }
}

X_STATUS XObject::WaitMultiple(uint32_t count, XObject** objects, uint32_t wait_type,
                               uint32_t wait_reason, uint32_t processor_mode, uint32_t alertable,
                               uint64_t* opt_timeout) {
  ApplyGuestCoreLayoutAtWait();  // dishonored-nx (sa2-nx's; port 103)
  // port 59 (2026-11-10, from LostOdysseyRecomp 299ac550): no heap allocation per call: up to 64 objects
  // (the 360's MAXIMUM_WAIT_OBJECTS) on the stack, more on the heap as before (newlib's malloc has one lock
  // for every thread).
  if (count > 64) [[unlikely]]
    return WaitMultipleLong(count, objects, wait_type, alertable, opt_timeout);
  rex::thread::WaitHandle* inline_handles[64];
  return WaitOnHandles(count, objects, inline_handles, wait_type, alertable, opt_timeout);
}

// (Port 1463: more than the console's 64 objects, out of the way.)
X_STATUS XObject::WaitMultipleLong(uint32_t count, XObject** objects, uint32_t wait_type, uint32_t alertable,
                                   uint64_t* opt_timeout) {
  std::vector<rex::thread::WaitHandle*> heap_handles(count);
  return WaitOnHandles(count, objects, heap_handles.data(), wait_type, alertable, opt_timeout);
}

// Port 1463 (idea 6623): one wait for any and all, whose code stood twice.
X_STATUS XObject::WaitOnHandles(uint32_t count, XObject** objects, rex::thread::WaitHandle** wait_handles,
                                uint32_t wait_type, uint32_t alertable, uint64_t* opt_timeout) {
  for (size_t i = 0; i < count; ++i) {
    wait_handles[i] = objects[i]->GetWaitHandle();
    assert_not_null(wait_handles[i]);
  }

  std::chrono::milliseconds timeout_ms = !opt_timeout       ? std::chrono::milliseconds::max()
                                         : *opt_timeout == 0 ? std::chrono::milliseconds(0)
                                                             : HostTimeout(TimeoutTicksToMs(*opt_timeout));
  OddWait odd;
  const bool plain = WaitIsPlain();
  if (!plain) [[unlikely]]
    timeout_ms = odd.BeginMany(objects, count, wait_type != 0, timeout_ms, opt_timeout != nullptr);
  const auto result = [&] {
    const GuestWaitRelease release(timeout_ms.count() != 0, rex::thread::Own());  // port 472
    return rex::thread::WaitMultiple(wait_handles, count, wait_type == 0, alertable ? true : false, timeout_ms);
  }();
  if (!plain) [[unlikely]]
    odd.End();
  if (rex::kernel::TitleIsEnding()) [[unlikely]]
    XThread::CheckTitleTermination();
  if (!plain) [[unlikely]]
    odd.Ended(result.first == rex::thread::WaitResult::kTimeout);
  switch (result.first) {
    case rex::thread::WaitResult::kSuccess:
      if (wait_type) {
        objects[result.second]->WaitCallback();
        return X_STATUS(result.second);
      }
      for (uint32_t i = 0; i < count; i++) {
        objects[i]->WaitCallback();
      }
      return X_STATUS_SUCCESS;
    case rex::thread::WaitResult::kUserCallback:
      // Or X_STATUS_ALERTED?
      return X_STATUS_USER_APC;
    case rex::thread::WaitResult::kTimeout:
      if (plain) [[likely]]
        rex::thread::MaybeYield();  // (else in Ended)
      return X_STATUS_TIMEOUT;
    default:
    case rex::thread::WaitResult::kAbandoned:
      return X_STATUS(X_STATUS_ABANDONED_WAIT_0 + (wait_type ? result.second : 0));
    case rex::thread::WaitResult::kFailed:
      return wait_type ? X_STATUS_UNSUCCESSFUL : X_STATUS_ABANDONED_WAIT_0;
  }
}

uint8_t* XObject::CreateNative(uint32_t size) {
  auto global_lock = rex::thread::global_critical_region::AcquireDirect();

  uint32_t total_size = size + sizeof(X_OBJECT_HEADER);

  auto mem = memory()->SystemHeapAlloc(total_size);
  if (!mem) {
    // Out of memory!
    return nullptr;
  }

  allocated_guest_object_ = true;
  memory()->Zero(mem, total_size);
  SetNativePointer(mem + sizeof(X_OBJECT_HEADER), true);

  auto header = memory()->TranslateVirtual<X_OBJECT_HEADER*>(mem);

  auto object_type = memory()->SystemHeapAlloc(sizeof(X_OBJECT_TYPE));
  if (object_type) {
    // Set it up in the header.
    // Some kernel method is accessing this struct and dereferencing a member
    // @ offset 0x14
    header->object_type_ptr = object_type;
  }
  header->unk_04 = handle();  // port 1004: ObjectOfHeader

  return memory()->TranslateVirtual(guest_object_ptr_);
}

void XObject::SetNativePointer(uint32_t native_ptr, bool uninitialized) {
  auto global_lock = rex::thread::global_critical_region::AcquireDirect();

  // If hit: We've already setup the native ptr with CreateNative!
  assert_zero(guest_object_ptr_);

  auto header = kernel_state_->memory()->TranslateVirtual<X_DISPATCH_HEADER*>(native_ptr);

  // Memory uninitialized, so don't bother with the check.
  if (!uninitialized) {
    assert_true(!(header->wait_list_blink & 0x1));
  }

  // Stash pointer in struct.
  // FIXME: This assumes the object has a dispatch header (some don't!)
  StashHandle(header, handle());

  guest_object_ptr_ = native_ptr;
}

uint32_t XObject::GuestObjectForReference() {
  if (guest_object_ptr_ || !REXCVAR_GET(kernel_object_header_lookup) || handles_.empty()) return guest_object_ptr_;
  auto global_lock = rex::thread::global_critical_region::AcquireDirect();
  // Zeros (CreateNative's) behind the dispatcher header, for a game that looks into the object it was given.
  if (!guest_object_ptr_) CreateNative(0x100);
  return guest_object_ptr_;
}

namespace {

// Port 1004: the live object whose guest block (XObject::CreateNative) starts at native_ptr, by the handle CreateNative keeps
// in the object header in front of it (object_header_rule.h); null when there is none.
object_ref<XObject> ObjectOfHeader(KernelState* kernel_state, const void* native_ptr) {
  if (!REXCVAR_GET(kernel_object_header_lookup)) return nullptr;
  auto* memory = kernel_state->memory();
  const uint32_t guest_ptr = memory->HostToGuestVirtual(native_ptr);
  constexpr uint32_t kHandleBack = uint32_t(sizeof(X_OBJECT_HEADER) - offsetof(X_OBJECT_HEADER, unk_04));
  const uint32_t handle =
      HandleInFront(guest_ptr, uint32_t(sizeof(X_OBJECT_HEADER)), kHandleBack, XObject::kHandleBase, [&](uint32_t address) {
        return rex::memory::load_and_swap<uint32_t>(memory->TranslateVirtual(address));
      });
  if (!handle) return nullptr;
  auto object = kernel_state->object_table()->LookupObject<XObject>(handle);
  if (!object || object->guest_object() != guest_ptr) return nullptr;
  return object;
}

// Port 534: the stash rule's kind of an XObject (null: none).
StashKind StashKindOfObject(const XObject* object) {
  if (!object)
    return StashKind::kUnchecked;
  switch (object->type()) {
    case XObject::Type::Event:
      return StashKind::kEvent;
    case XObject::Type::Mutant:
      return StashKind::kMutant;
    case XObject::Type::Semaphore:
      return StashKind::kSemaphore;
    default:
      return StashKind::kUnchecked;
  }
}

bool StaleStashCheckOn() {
  static std::atomic<int8_t> on_slot{0};  // port 1178
  const bool on = ::rex::LatchedFlag(on_slot, [] { return bool(REXCVAR_GET(kernel_stale_stash_check)); });
  return on;
}

// stale_stash_rule.h for the object (or none) a stash names, on the header at native_ptr. (Port 1463: StashNamesItsKind
// is asked first where it is in the way of every call.)
[[gnu::noinline]] bool StashAnsweredBy(const XObject* object, int32_t header_type, const void* native_ptr) {
  const bool on = StaleStashCheckOn(), live = object != nullptr;
  const StashKind want = StashKindOfHeader(header_type), have = StashKindOfObject(object);
  if (StashAnswers(on, want, live, have, false)) [[likely]]
    return true;
  // Port 1003: the header the host made for this very object (CreateNative), whatever its type says.
  const bool own = live && object->guest_object() != 0 &&
                   object->kernel_state()->memory()->TranslateVirtual<const void*>(object->guest_object()) == native_ptr;
  return StashAnswers(on, want, live, have, own);
}

}  // namespace

namespace {
// Port 1463: the rule's usual answer: a live object of the kind that the header names is answered whatever the key says.
inline bool StashNamesItsKind(const XObject* object, int32_t header_type) {
  return object && StashKindOfObject(object) == StashKindOfHeader(header_type);
}
[[gnu::cold, gnu::noinline]] void LetGo(XObject* object) {
  if (object) object->Release();
}
// Port 1675: the handle a dispatcher header carries (StashHandle), without a lock. false: none (or a header no kernel object
// has: not on a word's address).
[[gnu::always_inline]] inline bool StashedHandle(const void* header, uint32_t* handle) {
  const auto* const words = reinterpret_cast<const uint32_t*>(header);
  constexpr uint32_t kStashed = rex::byte_swap(static_cast<uint32_t>(kXObjSignature));
  static_assert(offsetof(X_DISPATCH_HEADER, wait_list_flink) == 8 && offsetof(X_DISPATCH_HEADER, wait_list_blink) == 12);
  if ((reinterpret_cast<uintptr_t>(header) & 3u) != 0 ||
      std::atomic_ref<uint32_t>(const_cast<uint32_t&>(words[2])).load(std::memory_order_acquire) != kStashed)
    return false;
  *handle = rex::byte_swap(words[3]);
  return true;
}
}  // namespace

// Port 1463 (host code round, 2026-12-27; idea 6629): the usual call, a header that names its live object, in a function of
// its own: the region's first level taken in line (rex/thread/mutex_in_line.h), the table asked, the kind compared. Whatever
// else there is (the region held, by this thread too; a first use; a stale stash; the lock-free key) goes to NativeObjectLong,
// which does it all from the beginning, as this function did: as if the call had come a moment later.
object_ref<XObject> XObject::GetNativeObject(KernelState* kernel_state, void* native_ptr,
                                             int32_t as_type) {
  assert_not_null(native_ptr);
  REX_SYS_CENSUS(rex::syscount::kCensusNativeObject, 1);
  // Port 1675 (host code round 2, 2026-12-27; idea 7766): without the kernel's global region (two atomic changes, and a wait
  // whenever another thread had it): StashHandle writes the handle and then, with release, the signature. What the region held
  // together besides, the handle and what the table says of it, is checked by the kind; an answer of the wrong kind, or none,
  // is asked for again below, under the region.
  uint32_t handle;
  if (StashedHandle(native_ptr, &handle)) [[likely]] {
    const int32_t type =
        as_type == -1 ? int32_t(reinterpret_cast<const X_DISPATCH_HEADER*>(native_ptr)->type) : as_type;
    XObject* const object = kernel_state->object_table()->LookupObject<XObject>(handle).release();
    if (StashNamesItsKind(object, type)) [[likely]]
      return object_ref<XObject>(object);
    LetGo(object);
  }
  return NativeObjectLong(kernel_state, native_ptr, as_type);
}

// Port 1675 (idea 7767): the objects of one KeWaitForMultipleObjects: the table's lock once, not once for each (and the region not
// at all: two to seven atomic changes an object were left at two). false: a header is not known, or its stash is no
// answer: nothing is retained, and each has to go through GetNativeObject.
bool XObject::GetNativeObjects(KernelState* kernel_state, const rex::be<uint32_t>* objects, uint32_t count, XObject** out) {
  if (count > kMostObjectsAtOnce) return false;
  uint32_t handles[kMostObjectsAtOnce];
  int32_t types[kMostObjectsAtOnce];
  for (uint32_t i = 0; i < count; ++i) {
    const void* const header = kernel_state->memory()->TranslateVirtual<const void*>(uint32_t(objects[i]));
    if (!StashedHandle(header, &handles[i])) return false;
    types[i] = int32_t(reinterpret_cast<const X_DISPATCH_HEADER*>(header)->type);
  }
  kernel_state->object_table()->LookupObjects(handles, count, out);
  bool all = true;
  for (uint32_t i = 0; i < count; ++i) all = all && StashNamesItsKind(out[i], types[i]);
  if (all) [[likely]] return true;
  for (uint32_t i = 0; i < count; ++i) LetGo(out[i]);
  return false;
}

[[gnu::noinline]] object_ref<XObject> XObject::NativeObjectLong(KernelState* kernel_state, void* native_ptr,
                                                                int32_t as_type) {

  // Unfortunately the XDK seems to inline some KeInitialize calls, meaning
  // we never see it and just randomly start getting passed events/timers/etc.
  // Luckily it seems like all other calls (Set/Reset/Wait/etc) are used and
  // we don't have to worry about PPC code poking the struct. Because of that,
  // we init on first use, store our handle in the struct, and dereference it
  // each time.
  // We identify this by setting wait_list_flink to a magic value. When set,
  // wait_list_blink will hold a handle to our object.

  auto header = reinterpret_cast<X_DISPATCH_HEADER*>(native_ptr);
  // Port 401 (sleeping-dogs-nx; with kernel_handle_lookup_striped, off): a header that already carries the stashed
  // handle's signature (StashHandle publishes it with a release store after the handle) is answered without the global
  // critical region.
  static std::atomic<int8_t> lock_free_latch{0};  // port 459: latched without a guard
  const bool lock_free = ::rex::LatchedFlag(lock_free_latch, [&] { return bool(REXCVAR_GET(kernel_handle_lookup_striped)); });
  constexpr uint32_t kSigBe = rex::byte_swap(static_cast<uint32_t>(kXObjSignature));
  if (lock_free && (reinterpret_cast<uintptr_t>(header) & 3u) == 0u) {
#if defined(__GNUC__) || defined(__clang__)
    const uint32_t flink_be =
        __atomic_load_n(reinterpret_cast<const uint32_t*>(&header->wait_list_flink),
                        __ATOMIC_ACQUIRE);
#else
    const uint32_t flink_be =
        std::atomic_ref<const uint32_t>(*reinterpret_cast<const uint32_t*>(&header->wait_list_flink))
            .load(std::memory_order_acquire);
#endif
    if (flink_be == kSigBe) {
      uint32_t handle = header->wait_list_blink;
      auto object = kernel_state->object_table()->LookupObject<XObject>(handle);
      // Port 534: a stash of the wrong kind, or naming nothing, goes to the locked path below, which replaces it.
      const int32_t kind_type = as_type == -1 ? int32_t(header->type) : as_type;
      if (StashAnsweredBy(object.get(), kind_type, native_ptr)) return object;
    }
  }

  auto global_lock = AcquireGlobalSpin(rex::thread::global_critical_region::mutex());

  if (as_type == -1) {
    as_type = header->type;
  }

  if (header->wait_list_flink == kXObjSignature) {
    // Already initialized.
    uint32_t handle = header->wait_list_blink;
    auto object = kernel_state->object_table()->LookupObject<XObject>(handle);
    // Port 534 (wwe2k14-nx, kernel_stale_stash_check): an event, mutant or semaphore header's stash is answered only
    // when it names a live object of that kind. Memory that once held a kernel object keeps its stash when the game
    // places a new one there without initialising it through the kernel, and the typed callers cast without checking
    // (WWE 2K14: a critical section's release signalled another object, a deadlock; then an XEvent::Set ran a file
    // handle's Read). Otherwise a new object replaces the stash below.
    // Port 1003: a header the host made for this very object is answered whatever its type (stale_stash_rule.h).
    if (StashAnsweredBy(object.get(), as_type, native_ptr)) return object;
    if (auto own = ObjectOfHeader(kernel_state, native_ptr)) return own;  // port 1004
    static std::atomic<uint32_t> replaced{0};
    if (replaced.fetch_add(1, std::memory_order_relaxed) < 16)
      REXKRNL_WARN("[kobj] stale stashed handle {:08X} ({} {}, its own header {:08X}) on the type {} header at {:08X}: a "
                   "new object replaces it (kernel_stale_stash_check)",
                   handle, object ? "a live object of type" : "no object, type", object ? uint32_t(object->type()) : 0u,
                   object ? object->guest_object() : 0u, as_type,
                   kernel_state->memory()->HostToGuestVirtual(native_ptr));
  } else if (auto own = ObjectOfHeader(kernel_state, native_ptr)) {
    // Port 1004: a block of the host's whose fields lie over the stash (an enumerator's). It used to be taken for a header
    // the game had made: a new event, its handle written over the enumerator's fields, was what the caller got.
    return own;
  }
  {
    // First use (or a stale stash), create new.
    // https://www.nirsoft.net/kernel_struct/vista/KOBJECTS.html
    XObject* object = nullptr;
    switch (as_type) {
      case 0:  // EventNotificationObject
      case 1:  // EventSynchronizationObject
      {
        auto ev = new XEvent(kernel_state);
        ev->InitializeNative(native_ptr, header);
        object = ev;
      } break;
      case 2:  // MutantObject
      {
        auto mutant = new XMutant(kernel_state);
        mutant->InitializeNative(native_ptr, header);
        object = mutant;
      } break;
      case 5:  // SemaphoreObject
      {
        auto sem = new XSemaphore(kernel_state);
        auto success = sem->InitializeNative(native_ptr, header);
        // Can't report failure to the guest at late initialization:
        assert_true(success);
        object = sem;
      } break;
      case 3:   // ProcessObject
      case 4:   // QueueObject
      case 6:   // ThreadObject
      case 7:   // GateObject
      case 8:   // TimerNotificationObject
      case 9:   // TimerSynchronizationObject
      case 18:  // ApcObject
      case 19:  // DpcObject
      case 20:  // DeviceQueueObject
      case 21:  // EventPairObject
      case 22:  // InterruptObject
      case 23:  // ProfileObject
      case 24:  // ThreadedDpcObject
      default:
        assert_always();
        return NULL;
    }

    // Stash pointer in struct.
    // FIXME: This assumes the object contains a dispatch header (some don't!)
    StashHandle(header, object->handle());

    return object_ref<XObject>(object);
  }
}

}  // namespace rex::system
