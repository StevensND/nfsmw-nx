// blur-nx (2026-11-14): see rex/system/wait_registry.h.
#include <rex/platform.h>
#include <rex/kernel/guest_block_hook.h>  // port 1463
#include <rex/system/wait_registry.h>

#include <chrono>

#include <rex/thread.h>

#if REX_PLATFORM_SWITCH
#include <switch.h>
#endif

namespace {
// mua2-nx (2026-12-08): who the waiter or setter is: libnx's handle on the Switch (the stall dumps name threads by
// it), the OS thread id elsewhere (the log's [tNNN]).
uint32_t HostThreadId() {
#if REX_PLATFORM_SWITCH
  return threadGetCurHandle();
#else
  return rex::thread::current_thread_system_id();
#endif
}
}  // namespace

namespace rex::system::waitreg {

std::atomic<bool> g_on{false};
std::atomic<bool> g_reads_on{false};
std::atomic<bool> g_objects_on{false};  // port 592

void TurnOn(bool waits, bool reads) {
  if (waits) {
    g_on.store(true, std::memory_order_relaxed);
    // Port 1463: as the Switch's stall watch does with it (the kernel's imports and XObject::Wait ask the gate, one word).
    rex::kernel::SetWaitGate(rex::kernel::kWaitGateNotes, true);
  }
  if (reads) g_reads_on.store(true, std::memory_order_relaxed);
}

namespace {

constexpr size_t kSlots = 256;
constexpr size_t kSignals = 4096;  // a power of two
constexpr int kProbes = 4;

// One per guest thread that has blocked; seq is a sequence lock (odd while the owner writes the fields).
struct Slot {
  std::atomic<uint32_t> owner{0};  // 1: a live thread has it
  std::atomic<uint32_t> seq{0};
  std::atomic<uint32_t> host_thread{0};
  std::atomic<uint32_t> handle{0};
  std::atomic<uint32_t> object_type{0};
  std::atomic<uint32_t> count{0};
  std::atomic<uint32_t> kind{0};
  std::atomic<int64_t> timeout_ms{0};
  std::atomic<uint64_t> since_ns{0};  // 0: not blocked
  std::atomic<uint32_t> guest[5] = {};  // port 167: WaitGuestCallers
  std::atomic<uint32_t> object_guest{0};  // port 592: NoteObject
  std::atomic<const void*> object_host{nullptr};
  std::atomic<uint32_t> kthread{0};  // port 592: the slot's thread's KTHREAD (while it owns the slot)
};
Slot g_slots[kSlots];

struct Signal {
  std::atomic<uint32_t> handle{0};
  std::atomic<uint32_t> sets{0};
  std::atomic<uint32_t> resets{0};
  std::atomic<uint64_t> last_set_ns{0};
  std::atomic<uint64_t> last_reset_ns{0};
  std::atomic<uint32_t> last_setter{0};  // mua2-nx (2026-12-08): HostThreadId() of the last set
  std::atomic<uint32_t> last_set_lr{0};      // Port 678 (prototype-nx, 2026-11-28): the guest LR of the last set / release
  std::atomic<uint32_t> last_set_thread{0};  // and its host thread (Switch: libnx's handle)
};
Signal g_signals[kSignals];

std::atomic<uint64_t> g_file_reads{0};
std::atomic<uint64_t> g_file_read_bytes{0};

// The thread's slot, given back when the thread exits.
//
// Port 1500 (2026-12-27): it was not on the Switch. devkitA64's GCC (built with --disable-__cxa_atexit) registers the
// destructor of a thread_local only when it is declared inside a function; one of a namespace or a class loses it without
// a word. So every guest thread that had ever blocked kept its slot: after 256 of them a new thread's waits were missing
// from the stall reports, and a KTHREAD address used again named the thread that had ended (HostThreadOfKthread takes the
// first slot that has it).
thread_local int t_slot = -1;  // -1: not claimed yet, -2: none free, or given back

struct GiveSlotBack {
  int index = -1;
  ~GiveSlotBack() {
    if (index < 0) return;
    Slot& s = g_slots[index];
    const uint32_t q = s.seq.load(std::memory_order_relaxed);
    s.seq.store(q + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    s.since_ns.store(0, std::memory_order_relaxed);
    s.kthread.store(0, std::memory_order_relaxed);  // port 592
    s.seq.store(q + 2, std::memory_order_release);
    t_slot = -2;  // (a wait of what still runs at the thread's end finds no slot, not another thread's)
    s.owner.store(0, std::memory_order_release);
  }
};

Slot* MySlot() {
  if (t_slot == -1) {
    t_slot = -2;
    for (size_t i = 0; i < kSlots; i++) {
      uint32_t expected = 0;
      if (g_slots[i].owner.compare_exchange_strong(expected, 1, std::memory_order_acq_rel)) {
        thread_local GiveSlotBack at_end;  // (inside a function: see above)
        at_end.index = t_slot = int(i);
        g_slots[i].host_thread.store(HostThreadId(), std::memory_order_relaxed);
        break;
      }
    }
  }
  return t_slot >= 0 ? &g_slots[t_slot] : nullptr;
}

Signal& SignalOf(uint32_t handle) {
  const size_t home = size_t((handle * 0x9E3779B1u) >> 20) & (kSignals - 1);
  for (int i = 0; i < kProbes; i++) {
    Signal& e = g_signals[(home + size_t(i)) & (kSignals - 1)];
    uint32_t cur = e.handle.load(std::memory_order_relaxed);
    if (cur == handle) return e;
    if (cur == 0 && e.handle.compare_exchange_strong(cur, handle, std::memory_order_relaxed)) return e;
    if (cur == handle) return e;  // another thread claimed it for the same handle
  }
  // Every probe taken by other handles: the home entry starts over for this one (its history is lost).
  Signal& e = g_signals[home];
  e.handle.store(handle, std::memory_order_relaxed);
  e.sets.store(0, std::memory_order_relaxed);
  e.resets.store(0, std::memory_order_relaxed);
  e.last_set_ns.store(0, std::memory_order_relaxed);
  e.last_reset_ns.store(0, std::memory_order_relaxed);
  return e;
}

}  // namespace

uint64_t NowNs() {
#if REX_PLATFORM_SWITCH
  // Port 1461 (host code round, 2026-12-27; idea 6609): the system counter, one register read. steady_clock is the same counter through
  // four calls and three divisions, twice at every wait for a critical section. Only differences of this clock are used.
  return armTicksToNs(armGetSystemTick());
#else
  return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                      std::chrono::steady_clock::now().time_since_epoch())
                      .count());
#endif
}

std::atomic<WaitEndHook> g_wait_end_hook{nullptr};  // port 1185 (wait_trace.cpp)

void BeginSlow(uint32_t handle, uint32_t object_type, uint32_t count, uint32_t kind, int64_t timeout_ms) {
  Slot* s = MySlot();
  if (s == nullptr) return;
  const uint32_t q = s->seq.load(std::memory_order_relaxed);
  s->seq.store(q + 1, std::memory_order_relaxed);
  std::atomic_thread_fence(std::memory_order_release);
  s->handle.store(handle, std::memory_order_relaxed);
  s->object_type.store(object_type, std::memory_order_relaxed);
  s->count.store(count, std::memory_order_relaxed);
  s->kind.store(kind, std::memory_order_relaxed);
  s->timeout_ms.store(timeout_ms, std::memory_order_relaxed);
  uint32_t guest[5] = {};
  WaitGuestCallers(guest);  // port 167
  for (int i = 0; i < 5; ++i)
    s->guest[i].store(guest[i], std::memory_order_relaxed);
  s->object_guest.store(0, std::memory_order_relaxed);  // port 592: NoteObject sets them after
  s->object_host.store(nullptr, std::memory_order_relaxed);
  const uint64_t now = NowNs();
  s->since_ns.store(now != 0 ? now : 1, std::memory_order_relaxed);
  s->seq.store(q + 2, std::memory_order_release);
}

void EndSlow() {
  if (t_slot < 0) return;
  Slot& s = g_slots[t_slot];
  if (s.since_ns.load(std::memory_order_relaxed) == 0) return;
  if (const WaitEndHook hook = g_wait_end_hook.load(std::memory_order_acquire)) [[unlikely]] {  // port 1185
    WaitEnd e;
    e.since_ns = s.since_ns.load(std::memory_order_relaxed);
    e.host_thread = s.host_thread.load(std::memory_order_relaxed);
    for (int i = 0; i < 3; ++i) e.guest[i] = s.guest[i].load(std::memory_order_relaxed);
    e.handle = s.handle.load(std::memory_order_relaxed);
    e.kind = s.kind.load(std::memory_order_relaxed);
    hook(e);
  }
  const uint32_t q = s.seq.load(std::memory_order_relaxed);
  s.seq.store(q + 1, std::memory_order_relaxed);
  std::atomic_thread_fence(std::memory_order_release);
  s.since_ns.store(0, std::memory_order_relaxed);
  s.seq.store(q + 2, std::memory_order_release);
}

void NoteSignalSlow(uint32_t handle, uint32_t kind) {
  Signal& e = SignalOf(handle);
  const uint64_t now = NowNs();
  if (kind == kReset) {
    e.last_reset_ns.store(now, std::memory_order_relaxed);
    e.resets.fetch_add(1, std::memory_order_relaxed);
  } else {
    e.last_set_ns.store(now, std::memory_order_relaxed);
    e.last_setter.store(HostThreadId(), std::memory_order_relaxed);
    e.sets.fetch_add(1, std::memory_order_relaxed);
    uint32_t callers[5] = {};
    WaitGuestCallers(callers);
    e.last_set_lr.store(callers[0], std::memory_order_relaxed);
#if defined(__SWITCH__)
    e.last_set_thread.store(threadGetCurHandle(), std::memory_order_relaxed);
#endif
  }
}

// Port 592 (Theft4-NX U45): after BeginSlow on the same thread; nothing when Begin found no slot.
void NoteObjectSlow(uint32_t object_guest, const void* object_host, uint32_t own_kthread) {
  if (t_slot < 0) return;
  Slot& s = g_slots[t_slot];
  const uint32_t q = s.seq.load(std::memory_order_relaxed);
  s.seq.store(q + 1, std::memory_order_relaxed);
  std::atomic_thread_fence(std::memory_order_release);
  s.object_guest.store(object_guest, std::memory_order_relaxed);
  s.object_host.store(object_host, std::memory_order_relaxed);
  if (own_kthread != 0) s.kthread.store(own_kthread, std::memory_order_relaxed);
  s.seq.store(q + 2, std::memory_order_release);
}

uint32_t HostThreadOfKthread(uint32_t kthread) {
  if (kthread == 0) return 0;
  for (Slot& s : g_slots)
    if (s.owner.load(std::memory_order_acquire) != 0 && s.kthread.load(std::memory_order_relaxed) == kthread)
      return s.host_thread.load(std::memory_order_relaxed);
  return 0;
}

CritSecView ReadCriticalSection(uint32_t object_guest, const void* object_host) {
  CritSecView v;
  // The words end 28 bytes past the header; the header's page is mapped (the wait read it), the next one may not be.
  if (object_guest == 0 || object_host == nullptr || (object_guest & 0xFFFu) > 0x1000u - 28u) return v;
  const auto* p = static_cast<const volatile uint8_t*>(object_host);
  const auto be32 = [p](size_t at) {
    return uint32_t(p[at]) << 24 | uint32_t(p[at + 1]) << 16 | uint32_t(p[at + 2]) << 8 | uint32_t(p[at + 3]);
  };
  v.read = true;
  v.lock_count = int32_t(be32(16));
  v.recursion = int32_t(be32(20));
  v.owner = be32(24);
  v.fits = v.lock_count >= 0 && v.recursion >= 1 && v.recursion < 0x10000 && v.owner != 0;
  return v;
}

void NoteFileReadSlow(uint64_t bytes) {
  g_file_reads.fetch_add(1, std::memory_order_relaxed);
  g_file_read_bytes.fetch_add(bytes, std::memory_order_relaxed);
}

size_t CopyWaits(WaitView* out, size_t max) {
  size_t n = 0;
  for (size_t i = 0; i < kSlots && n < max; i++) {
    Slot& s = g_slots[i];
    if (s.owner.load(std::memory_order_acquire) == 0) continue;
    for (int attempt = 0; attempt < 3; attempt++) {
      const uint32_t q1 = s.seq.load(std::memory_order_acquire);
      if (q1 & 1) continue;
      WaitView v;
      v.host_thread = s.host_thread.load(std::memory_order_relaxed);
      v.handle = s.handle.load(std::memory_order_relaxed);
      v.object_type = s.object_type.load(std::memory_order_relaxed);
      v.count = s.count.load(std::memory_order_relaxed);
      v.kind = s.kind.load(std::memory_order_relaxed);
      v.timeout_ms = s.timeout_ms.load(std::memory_order_relaxed);
      v.since_ns = s.since_ns.load(std::memory_order_relaxed);
      for (int k = 0; k < 5; ++k)
        v.guest[k] = s.guest[k].load(std::memory_order_relaxed);  // port 167
      v.object_guest = s.object_guest.load(std::memory_order_relaxed);  // port 592
      v.object_host = s.object_host.load(std::memory_order_relaxed);
      std::atomic_thread_fence(std::memory_order_acquire);
      if (s.seq.load(std::memory_order_relaxed) != q1) continue;
      if (v.since_ns != 0) out[n++] = v;
      break;
    }
  }
  return n;
}

SignalView FindSignal(uint32_t handle) {
  SignalView v;
  if (handle == 0) return v;
  const size_t home = size_t((handle * 0x9E3779B1u) >> 20) & (kSignals - 1);
  for (int i = 0; i < kProbes; i++) {
    Signal& e = g_signals[(home + size_t(i)) & (kSignals - 1)];
    if (e.handle.load(std::memory_order_relaxed) != handle) continue;
    v.seen = true;
    v.sets = e.sets.load(std::memory_order_relaxed);
    v.resets = e.resets.load(std::memory_order_relaxed);
    v.last_set_ns = e.last_set_ns.load(std::memory_order_relaxed);
    v.last_reset_ns = e.last_reset_ns.load(std::memory_order_relaxed);
    v.last_setter = e.last_setter.load(std::memory_order_relaxed);
    v.last_set_lr = e.last_set_lr.load(std::memory_order_relaxed);
    v.last_set_thread = e.last_set_thread.load(std::memory_order_relaxed);
    break;
  }
  return v;
}

uint64_t FileReads() { return g_file_reads.load(std::memory_order_relaxed); }
uint64_t FileReadBytes() { return g_file_read_bytes.load(std::memory_order_relaxed); }

}  // namespace rex::system::waitreg
