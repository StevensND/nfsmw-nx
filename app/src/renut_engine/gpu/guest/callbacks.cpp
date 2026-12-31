/**
 * @file    gpu/guest/callbacks.cpp
 */
#include "renut_engine/gpu/guest/callbacks.h"

#include <atomic>
#include <chrono>
#include <condition_variable>  // port 1191
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

#include <rex/cvar.h>
#include <rex/latched_switch.h>  // port 1178
#include <rex/hook.h>
#include <rex/ppc.h>
#include <rex/kernel/guest_block_hook.h>  // game-code batch 4, idea 256
#include <rex/system/kernel_state.h>  // port 1191
#include <rex/system/xthread.h>  // culdcept-nx: SetGuestWaitHook

#include "renut_engine/gpu/ab_word.h"  // port 2027
#include "renut_engine/gpu/log.h"
#include "renut_engine/gpu/backend/render_thread.h"
#include "renut_engine/gpu/render/textures.h"
#include "renut_engine/gpu/banjo_renut_checks.h"  // banjo-nx (package 27c)
#include "renut_engine/gpu/host30_ab.h"  // renut-ultimate (2026-12-18): group A/B targets 695-699

// banjo-nx (2026-10-20, from sa2-nx): see g_waiting.
REXCVAR_DEFINE_BOOL(banjo_renut_callbacks_fast, true, "Banjo/Enhancements",
                    "Renut's renderer: every draw, clear and resolve hook first runs the guest's GPU callbacks the "
                    "render thread has reached; with none waiting (nearly always) it returns without "
                    "taking the two locks it took to find that out. Off: the locks every time")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// culdcept-nx (2026-11-19): the GPU callbacks the render thread has reached also run when a game thread enters a kernel
// wait or a sleep (rex::system::SetGuestWaitHook), not only in Renut's D3D hooks. On the console the GPU runs them as
// an interrupt whatever the game threads do. Culdcept Saga's movie skip waited for ever without it: the XMV renderer's
// frames in flight are counted down by each frame's callback, its control thread polls the count with Sleep(50), and
// no thread made another D3D call (Ryujinx, where the render thread had not yet reached the last frame's callback when
// the movie's last hook ran; the PC's had). Off: only the hooks run them, as before.
REXCVAR_DEFINE_BOOL(banjo_renut_callbacks_at_waits, true, "Banjo/Renut",
                    "Renut's renderer: a game thread entering a kernel wait or a sleep first runs the GPU callbacks "
                    "(D3DDevice_InsertCallback) the render thread has reached, as the console's GPU interrupt would; "
                    "off: only Renut's D3D hooks run them")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// renut-ultimate (2026-12-18, Katamari's draw thread): while a callback waits for the render thread, every draw, clear
// and resolve hook took the render thread's lock (CallbacksReached, which the render thread holds while it works) and
// g_mutex only to find the first one not reached yet (QueueDraw's pthread_mutex_lock / unlock in the console profile).
// The first one's sequence number is kept beside the count (under g_mutex, as the count), and the render thread's
// progress beside its own (CallbacksReachedSoFar): a hook that finds the progress short of the first number returns, as
// the locked look would have (the numbers rise in insertion order, so the first is the least). A progress a moment old
// is smaller, so the callback runs at the next hook, as with the count's relaxed look; a progress that reached a callback
// was stored after that callback's number (its marker was queued after the insert), so the number read is that one or
// later. Off: both locks at every look while one waits. A/B 702.
REXCVAR_DEFINE_BOOL(renut_callbacks_front_seq, true, "Renut",
                    "Renut's renderer: with a GPU callback waiting, the hooks compare the render thread's progress "
                    "with the first callback's number before taking the callbacks' lock. Exact. In-run A/B 702")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1191 (mf2_nx, MasaGratoR, 2026-11-10, its mf2_renut_callback_thread, from FF XIII-2; 2026-12-26): with the two above a
// callback runs when some game thread enters a hook, a wait or a sleep after the render thread has reached it. Left over is
// the game whose threads are all in waits already by then (FF XIII-2's frame inserts a callback that sets an event, kicks and
// waits on that event without a time limit), or one that spins in its own code on what the callback writes.
REXCVAR_DEFINE_BOOL(renut_callbacks_thread, false, "Renut",
                    "Renut's renderer: the game's GPU callbacks (D3DDevice_InsertCallback) also run on a thread of their own "
                    "as soon as the render thread has reached them, as the console's GPU interrupt ran them, for a game "
                    "that waits for one without calling Direct3D or the kernel again. Off: one more thread, and the callback "
                    "then runs beside the game's threads instead of inside one of them: a game that does not hang without "
                    "it needs none of that. Read at the game's first callback")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
namespace renut::gpu {

namespace {

struct Callback {
  uint64_t seq = 0;
  u32 function = 0;
  u32 context = 0;
};

std::mutex g_mutex;
std::deque<Callback> g_callbacks;  // inserted, not run yet, in order
// Set while a thread runs callbacks: they run one at a time, in order.
bool g_running = false;
// banjo-nx (2026-10-20, from sa2-nx, banjo_renut_callbacks_fast): g_callbacks.size(), kept with it under g_mutex and read without it.
// A hook that reads 0 while another thread inserts one runs it at its next call; on the inserting thread the count is
// in program order.
std::atomic<size_t> &g_waiting = g_callback_line.waiting;  // renut-ultimate (A/B 716): the count, out of this file too
// renut-ultimate (A/B 702): the first callback's number (UINT64_MAX: none), kept with g_waiting.
std::atomic<uint64_t> &g_front_seq = g_callback_line.front_seq;  // (on the count's line)
// Under g_mutex, after g_callbacks changed. Game-code batch 4, idea 256: while one waits, a thread's kernel waits are full
// ones (which run the callbacks, SetGuestWaitHook).
void SetWaitingLocked() {
  g_front_seq.store(g_callbacks.empty() ? UINT64_MAX : g_callbacks.front().seq, std::memory_order_relaxed);
  g_waiting.store(g_callbacks.size(), std::memory_order_release);
  rex::kernel::SetWaitGate(rex::kernel::kWaitGateCallbacks, !g_callbacks.empty());
}

// Port 1191. Never destroyed: the thread waits on it until the process ends.
std::atomic<bool> g_thread_on{false};
std::condition_variable &InsertedCv() {
  static auto &cv = *new std::condition_variable;
  return cv;
}

int CallbackThreadMain() {
  for (;;) {
    {
      std::unique_lock lock(g_mutex);
      if (!InsertedCv().wait_for(lock, std::chrono::milliseconds(100), [] { return !g_callbacks.empty(); }))
        continue;
    }
    // One waits: until the render thread's next step (a callback reached or a fence done wakes this), a few ms at most.
    if (render_thread::CallbacksReachedSoFar() < g_front_seq.load(std::memory_order_relaxed) &&
        !render_thread::WaitForFenceProgress(std::chrono::milliseconds(4)))
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    RunReadyCallbacks();
  }
}

void StartCallbackThread() {
  auto *kernel = rex::system::kernel_state();
  if (!kernel)
    return;
  auto *thread = new rex::system::XHostThread(kernel, 128 * 1024, 0, &CallbackThreadMain);  // (kept for the process's life)
  thread->set_name("Renut GPU callbacks");
  if (XFAILED(thread->Create())) {
    RGPU_WARN("[callbacks] renut_callbacks_thread: the thread could not be made; the hooks and waits run them");
    return;
  }
  g_thread_on.store(true, std::memory_order_release);
  RGPU_INFO("[callbacks] the game's GPU callbacks also run on a thread of their own (renut_callbacks_thread)");
}

} // namespace

void InsertCallback(u32 function, u32 context) {
  // culdcept-nx (banjo_renut_callbacks_at_waits): set once, at the game's first callback.
  static std::once_flag wait_hook_once;
  std::call_once(wait_hook_once, [] {
    if (REXCVAR_GET(banjo_renut_callbacks_at_waits))
      rex::system::SetGuestWaitHook(&RunReadyCallbacks);
    if (REXCVAR_GET(renut_callbacks_thread))
      StartCallbackThread();  // port 1191
  });
  uint64_t seq;
  {
    std::lock_guard lock(g_mutex);
    seq = g_callback_line.last_seq.load(std::memory_order_relaxed) + 1;  // (written under this lock only)
    g_callback_line.last_seq.store(seq, std::memory_order_release);
    g_callbacks.push_back({seq, function, context});
    SetWaitingLocked();
  }
  if (g_thread_on.load(std::memory_order_relaxed))
    InsertedCv().notify_one();  // port 1191
  // The linear textures of the work before it are read now, not when the
  // command list is submitted: after the callback the game may rewrite them
  // (the XMV player's frames).
  // banjo-nx (package 27c): the vertex fills too, for the same reason.
  banjo::renut_gpu::checks::QueueKickFlush();
  render_thread::QueueCallbackMarker(seq);
}

std::atomic<int> g_hook_fast_paths{0};  // banjo-nx (from sa2-nx): callbacks.h

bool HookFastPathsInit() {
  const bool on = REXCVAR_GET(banjo_renut_callbacks_fast);
  g_hook_fast_paths.store(on ? 1 : -1, std::memory_order_relaxed);
  return on;
}

// Port 1439 (host code round, 2026-12-27): RunReadyCallbacks once the render thread has reached one (out of line: most calls
// end at one of its two first tests).
[[gnu::noinline]] static void RunReachedCallbacks();

void RunWaitingCallbacks() {  // (RunReadyCallbacks behind its first look: callbacks.h)
  // renut-ultimate (A/B 702): the first one not reached yet, with neither lock (CallbacksReached takes the render
  // thread's, which it holds while it works).
  static std::atomic<int8_t> front_seq_key_slot{0};  // port 1178
  const bool front_seq_key =
      ::rex::LatchedFlag(front_seq_key_slot, [] { return bool(REXCVAR_GET(renut_callbacks_front_seq)); });
  if (front_seq_key && render_thread::CallbacksReachedSoFar() < g_front_seq.load(std::memory_order_relaxed) &&
      !banjo::renut_gpu::H30AbOff(banjo::renut_gpu::g_ab_off_plain, 702))
    return;
  RunReachedCallbacks();
}

static void RunReachedCallbacks() {
  const uint64_t reached = render_thread::CallbacksReached();
  std::vector<Callback> ready;
  {
    std::lock_guard lock(g_mutex);
    if (g_running || g_callbacks.empty() || g_callbacks.front().seq > reached)
      return;
    while (!g_callbacks.empty() && g_callbacks.front().seq <= reached) {
      ready.push_back(g_callbacks.front());
      g_callbacks.pop_front();
    }
    SetWaitingLocked();
    g_running = true;
  }
  for (const Callback &callback : ready) {
    PPCFunc *function = rex::runtime::ResolveIndirectFunction(callback.function);
    if (!function) {
      RGPU_ERROR("InsertCallback: no guest function at {:08X}", callback.function);
      continue;
    }
    rex::ppc::GuestToHostFunction<void>(function, callback.context);
  }
  {
    std::lock_guard lock(g_mutex);
    g_running = false;
  }
  render_thread::CallbacksRun(ready.back().seq);
}

} // namespace renut::gpu
