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

#include <fmt/format.h>

#include <rex/assert.h>
#include <rex/audio/audio_driver.h>
#include <rex/audio/audio_system.h>
#include <rex/audio/flags.h>
#include <rex/audio/wma_player.h>
#include <rex/audio/xma/decoder.h>
#include <rex/dbg.h>
#include <rex/logging.h>
#include <rex/math.h>
#include <rex/memory/ring_buffer.h>
#include <rex/platform.h>
#include <rex/stream.h>
#include <rex/string/buffer.h>
#include <rex/system/thread_state.h>
#include <rex/system/xobject.h>  // port 472
#include <rex/thread.h>
#include <rex/cvar.h>

REXCVAR_DEFINE_INT32(
    audio_maxqframes, 8, "Audio",
    "Max buffered audio frames (range 4-64). Lower reduces latency but may cause stuttering.");
REXCVAR_DEFINE_BOOL(audio_diag_critical_priority, false, "Audio",
                    "Diagnostic (PC only): Audio Worker and XMA Decoder at time-critical priority, "
                    "as on the Switch, where they run above the game threads and do not yield the "
                    "core while they have work");
// Port 472 (2026-12-01; the idea from ramonDias07's Budokai3-nx, its audio_parallel_client_callbacks): see
// AudioSystem::RunClientCallback.
// On by default at the user's word (2026-12-01: "try and make most of them on by default please").
REXCVAR_DEFINE_BOOL(audio_client_workers, true, "Audio",
                    "Each audio render client's game callback on an Audio Worker of its own, so the game's mixers "
                    "(music, effects) wait for their frames at the same time instead of one after the other; the "
                    "callbacks' own guest code still never overlaps (only their waits do). Not exact: a game whose "
                    "callback keeps state across its wait in memory another client's callback also uses would see "
                    "it changed (turn it off for that game). false = one Audio Worker calls them one after the "
                    "other, as on the 360. Read at start");

// As with normal Microsoft, there are like twelve different ways to access
// the audio APIs. Early games use XMA* methods almost exclusively to touch
// decoders. Later games use XAudio* and direct memory writes to the XMA
// structures (as opposed to the XMA* calls), meaning that we have to support
// both.
//
// For ease of implementation, most audio related processing is handled in
// AudioSystem, and the functions here call off to it.
// The XMA* functions just manipulate the audio system in the guest context
// and let the normal AudioSystem handling take it, to prevent duplicate
// implementations. They can be found in xboxkrnl_audio_xma.cc

namespace rex::audio {

namespace {
constexpr std::chrono::milliseconds kWorkerShutdownTimeout{500};
std::atomic<HookBeforeFrame> g_hook_before_frame{nullptr};
std::atomic<HookAfterFrame> g_hook_after_frame{nullptr};  // port 734
}  // namespace

void SetHookBeforeFrame(HookBeforeFrame hook) {
  g_hook_before_frame.store(hook, std::memory_order_release);
}

void SetHookAfterFrame(HookAfterFrame hook) {  // port 734
  g_hook_after_frame.store(hook, std::memory_order_release);
}

AudioSystem::AudioSystem(runtime::FunctionDispatcher* function_dispatcher)
    : memory_(function_dispatcher->memory()),
      function_dispatcher_(function_dispatcher),
      worker_running_(false) {
  std::memset(clients_, 0, sizeof(clients_));

  queued_frames_ = std::min(
      static_cast<uint32_t>(kMaximumQueuedFrames),
      std::max(static_cast<uint32_t>(REXCVAR_GET(audio_maxqframes)), static_cast<uint32_t>(4)));

  for (size_t i = 0; i < kMaximumClientCount; ++i) {
    client_semaphores_[i] = rex::thread::Semaphore::Create(0, queued_frames_);
    assert_not_null(client_semaphores_[i]);
    wait_handles_[i] = client_semaphores_[i].get();
  }
  shutdown_event_ = rex::thread::Event::CreateAutoResetEvent(false);
  assert_not_null(shutdown_event_);
  wait_handles_[kMaximumClientCount] = shutdown_event_.get();

  xma_decoder_ = std::make_unique<rex::audio::XmaDecoder>(function_dispatcher_);

  resume_event_ = rex::thread::Event::CreateAutoResetEvent(false);
  assert_not_null(resume_event_);

  wma_player_ = std::make_unique<WmaPlayer>(this);
}

AudioSystem::~AudioSystem() {
  if (xma_decoder_) {
    xma_decoder_->Shutdown();
  }
}

X_STATUS AudioSystem::Setup(system::KernelState* kernel_state) {
  X_STATUS result = xma_decoder_->Setup(kernel_state);
  if (result) {
    return result;
  }

  kernel_state_ = kernel_state;  // port 472
  client_workers_on_ = REXCVAR_GET(audio_client_workers);
  for (size_t i = 0; client_workers_on_ && i < kMaximumClientCount; ++i) {
    client_workers_[i].wake = rex::thread::Event::CreateAutoResetEvent(false);
    if (!client_workers_[i].wake) {
      client_workers_on_ = false;  // (no worker of its own for any client: worker 0 serves them all)
    }
  }
  if (client_workers_on_) {
    REXLOG_INFO("[audio] audio_client_workers: each render client's callback on an Audio Worker of its own");
  }

  worker_running_ = true;
  worker_thread_ = system::object_ref<system::XHostThread>(
      new system::XHostThread(kernel_state, 128 * 1024, 0, [this]() {
        WorkerThreadMain();
        return 0;
      }));

  worker_thread_->set_name("Audio Worker");
  worker_thread_->Create();
#if REX_PLATFORM_WIN32
  // Diagnostic audio_diag_critical_priority: as on the Switch, above the game threads
  // (THREAD_PRIORITY_TIME_CRITICAL = 15).
  if (REXCVAR_GET(audio_diag_critical_priority) && worker_thread_->thread()) {
    worker_thread_->thread()->set_priority(15);
  }
#endif

  return X_STATUS_SUCCESS;
}

void AudioSystem::WorkerThreadMain() {
  // Initialize driver and ringbuffer.
  Initialize();

  // Main run loop.
  uint32_t diag_pump_count = 0;
  while (worker_running_) {
    // These handles signify the number of submitted samples. Once we reach
    // 64 samples, we wait until our audio backend releases a semaphore
    // (signaling a sample has finished playing)
    // Port 472: with audio_client_workers, the clients served here (no worker of their own yet) and the event; the
    // event (shutdown_event_) is also set when a client's worker starts, so the list is made again.
    rex::thread::WaitHandle* own_list[kMaximumClientCount + 1];
    size_t own_clients[kMaximumClientCount + 1];
    size_t own_count = 0;
    if (client_workers_on_) {
      for (size_t i = 0; i < kMaximumClientCount; ++i) {
        if (!own_worker_[i].load(std::memory_order_acquire)) {
          own_list[own_count] = client_semaphores_[i].get();
          own_clients[own_count++] = i;
        }
      }
      own_list[own_count] = shutdown_event_.get();
      own_clients[own_count] = kMaximumClientCount;
    }
    auto result = client_workers_on_
                      ? rex::thread::WaitAny(own_list, own_count + 1, true, std::chrono::milliseconds(500))
                      : rex::thread::WaitAny(wait_handles_, rex::countof(wait_handles_), true,
                                             std::chrono::milliseconds(500));
    if (client_workers_on_ && result.first == rex::thread::WaitResult::kSuccess && result.second <= own_count) {
      result.second = own_clients[result.second];
    }
    if (result.first == rex::thread::WaitResult::kFailed) {
      REXAPU_WARN("AudioWorker: WaitAny failed");
      continue;
    }

    if (result.first == rex::thread::WaitResult::kTimeout) {
      if (diag_pump_count < 5) {
        REXAPU_NOISY_DEBUG("AudioWorker: WaitAny timed out (no semaphore signals)");
      }
    }

    if (result.first == thread::WaitResult::kSuccess && result.second == kMaximumClientCount) {
      // Shutdown event signaled.
      if (paused_) {
        pause_fence_.Signal();
        thread::Wait(resume_event_.get(), false);
      }

      continue;
    }

    // Number of clients pumped
    bool pumped = false;
    if (result.first == rex::thread::WaitResult::kSuccess) {
      RunClientCallback(worker_thread_.get(), result.second, diag_pump_count, false);
      pumped = true;
    }

    if (!worker_running_) {
      break;
    }

    if (!pumped) {
      SCOPE_profile_cpu_i("apu", "Sleep");
      rex::thread::Sleep(std::chrono::milliseconds(500));
    }
  }
  worker_running_ = false;

  // TODO(benvanik): call module API to kill?
}

// One callback of client `index`, on worker 0 (own_worker false) or on the client's own worker. Port 472
// (audio_client_workers): the client's own lock first, so worker 0 (whose wait list held the client until its worker
// started) and that worker never run it at once; then the guest code under guest_callback_mutex_, which the thread
// gives up only while the callback blocks in a guest wait (its wait for the game's mixer thread), so two clients'
// guest code never runs at once, as on the 360, and only their waits overlap. Without the key: as before.
void AudioSystem::RunClientCallback(system::XHostThread* thread, size_t index, uint32_t& diag_pump_count,
                                    bool own_worker) {
  if (index >= kMaximumClientCount || !thread) {
    return;
  }
  std::unique_lock<std::mutex> client_lock(client_callback_mutex_[index], std::defer_lock);
  if (client_workers_on_) {
    client_lock.lock();
  }
  auto global_lock = global_critical_region_.Acquire();
  uint32_t client_callback = clients_[index].callback;
  uint32_t client_callback_arg = clients_[index].wrapped_callback_arg;
  const HostFrameCallback host_callback = clients_[index].host_callback;  // hexic2-nx (2026-11-04)
  void* const host_arg = clients_[index].host_arg;
  if (client_callback || host_callback) {  // (UnregisterClient waits for this callback: see there)
    if (own_worker) {
      own_dispatch_thread_[index] = std::this_thread::get_id();
      own_dispatching_[index].store(true, std::memory_order_release);
    } else {
      dispatch_thread_ = std::this_thread::get_id();
      dispatching_client_.store(int(index), std::memory_order_release);
    }
  }
  global_lock.unlock();

  // hexic2-nx (2026-11-04): a host client (WmaPlayer) runs host code only: no hook before the frame and, under port 472,
  // no guest_callback_mutex_ (its frame goes in through SubmitFrame, under the global lock).
  if (host_callback) {
    host_callback(host_arg);
    if (own_worker) {
      own_dispatching_[index].store(false, std::memory_order_release);
    } else {
      dispatching_client_.store(-1, std::memory_order_release);
    }
    return;
  }
  if (!client_callback) {
    REXAPU_DEBUG("AudioWorker: semaphore signaled for client {} but callback is 0", index);
    return;
  }
  if (diag_pump_count < 10) {
    REXAPU_DEBUG("AudioWorker: dispatching callback {:08X} with arg {:08X} for client {}", client_callback,
                 client_callback_arg, index);
  }
  if (const HookBeforeFrame hook = g_hook_before_frame.load(std::memory_order_acquire)) {
    hook(index);
  }
  {
    SCOPE_profile_cpu_i("apu", "rex::audio::AudioSystem->client_callback");
    uint64_t args[] = {client_callback_arg};
    std::unique_lock<std::mutex> guest_lock(guest_callback_mutex_, std::defer_lock);
    if (client_workers_on_) {
      guest_lock.lock();
      system::SetMutexReleasedDuringGuestWaits(&guest_callback_mutex_);
    }
    function_dispatcher_->Execute(thread->thread_state(), client_callback, args, rex::countof(args));
    if (client_workers_on_) {
      system::SetMutexReleasedDuringGuestWaits(nullptr);
    }
  }
  // Port 734: the frame is rendered and submitted (after the guest lock, before this client is free again).
  if (const HookAfterFrame hook = g_hook_after_frame.load(std::memory_order_acquire)) {
    hook(index);
  }
  if (own_worker) {
    own_dispatching_[index].store(false, std::memory_order_release);
  } else {
    dispatching_client_.store(-1, std::memory_order_release);
  }
  if (diag_pump_count < 10) {
    REXAPU_DEBUG("AudioWorker: callback returned for client {}", index);
  }
  diag_pump_count++;
}

// Port 472: client `index`'s own worker: its semaphore and its wake event.
void AudioSystem::ClientWorkerMain(size_t index) {
  rex::thread::WaitHandle* handles[2] = {client_semaphores_[index].get(), client_workers_[index].wake.get()};
  uint32_t diag_pump_count = 0;
  while (worker_running_) {
    if (paused_.load()) {
      ParkClientWorker();
      continue;
    }
    auto result = rex::thread::WaitAny(handles, 2, true, std::chrono::milliseconds(500));
    if (result.first != rex::thread::WaitResult::kSuccess || result.second != 0) {
      continue;  // the wake event (pause, shutdown), a timeout, an APC: checked again at the top
    }
    RunClientCallback(client_workers_[index].thread.get(), index, diag_pump_count, true);
  }
}

// Port 472: a client worker waits here while the audio is paused (Pause returns once all have).
void AudioSystem::ParkClientWorker() {
  std::unique_lock<std::mutex> lock(park_mutex_);
  ++parked_;
  park_cv_.notify_all();
  park_cv_.wait(lock, [this] { return !paused_.load() || !worker_running_; });
  --parked_;
}

// Port 472: client `index`'s worker, started at its first registration and kept (a slot registered again reuses it;
// an unregistered slot's worker idles on its empty semaphore). False: worker 0 keeps serving the client.
bool AudioSystem::StartClientWorker(size_t index) {
  if (!client_workers_on_ || index >= kMaximumClientCount) {
    return false;
  }
  std::lock_guard<std::mutex> workers_lock(workers_mutex_);
  if (client_workers_[index].thread) {
    return true;
  }
  if (!worker_running_ || !kernel_state_) {
    return false;
  }
  auto thread = system::object_ref<system::XHostThread>(
      new system::XHostThread(kernel_state_, 128 * 1024, 0, [this, index]() {
        ClientWorkerMain(index);
        return 0;
      }));
  // The "Audio Worker" prefix gives it the audio worker's priority and core (xthread.cpp).
  thread->set_name(fmt::format("Audio Worker c{}", index));
  client_workers_[index].thread = thread;  // before Create: the thread reads it
  {
    std::lock_guard<std::mutex> park_lock(park_mutex_);
    ++client_worker_count_;
  }
  if (XFAILED(thread->Create())) {
    REXLOG_WARN("[audio] audio_client_workers: client {}'s worker could not be started; the Audio Worker serves it",
                index);
    client_workers_[index].thread.reset();
    std::lock_guard<std::mutex> park_lock(park_mutex_);
    --client_worker_count_;
    park_cv_.notify_all();
    return false;
  }
#if REX_PLATFORM_WIN32
  if (REXCVAR_GET(audio_diag_critical_priority) && thread->thread()) {
    thread->thread()->set_priority(15);
  }
#endif
  own_worker_[index].store(true, std::memory_order_release);
  shutdown_event_->Set();  // worker 0 makes its wait list again (without this client)
  REXLOG_INFO("[audio] audio_client_workers: render driver client {} has an Audio Worker of its own", index);
  return true;
}

// The client's callback is running on a thread other than this one (UnregisterClient waits for it).
bool AudioSystem::CallbackRunningElsewhere(size_t index) const {
  const auto self = std::this_thread::get_id();
  if (dispatching_client_.load(std::memory_order_acquire) == int(index) && self != dispatch_thread_) {
    return true;
  }
  return index < kMaximumClientCount && own_dispatching_[index].load(std::memory_order_acquire) &&
         self != own_dispatch_thread_[index];
}

int AudioSystem::FindFreeClient() {
  for (size_t i = 0; i < kMaximumClientCount; i++) {
    auto& client = clients_[i];
    if (!client.in_use) {
      return i;
    }
  }

  return -1;
}

void AudioSystem::Initialize() {}

void AudioSystem::Shutdown() {
  // hexic2-nx (2026-11-04): its thread reads through the file system and pushes into its client, both about to go.
  if (wma_player_) {
    wma_player_->Shutdown();
  }
  if (!worker_running_) {
    return;
  }

  // Shut down XMA decoder first - its worker can stall in FFmpeg
  if (xma_decoder_) {
    xma_decoder_->Shutdown();
  }

  worker_running_ = false;
  shutdown_event_->Set();
  if (worker_thread_) {
    // The worker may be stuck inside a guest callback that is itself blocked on
    // guest objects (e.g. KeWaitForMultipleObjects), so terminating is the last
    // resort. Give it a chance to unwind first: TerminateThread abandons any
    // lock the thread holds, including the CRT heap lock.
    rex::thread::Thread* host_thread = worker_thread_->thread();
    bool exited = host_thread && rex::thread::Wait(host_thread, false, kWorkerShutdownTimeout) ==
                                     rex::thread::WaitResult::kSuccess;
    if (!exited) {
      REXAPU_WARN("Audio worker did not exit within {} ms; terminating",
                  kWorkerShutdownTimeout.count());
      worker_thread_->Terminate(0);
    }
    worker_thread_.reset();
  }
  // Port 472: the clients' own workers, with the same time to unwind.
  if (client_workers_on_) {
    {
      std::lock_guard<std::mutex> park_lock(park_mutex_);
    }
    park_cv_.notify_all();
    std::lock_guard<std::mutex> workers_lock(workers_mutex_);
    for (auto& w : client_workers_) {
      if (w.thread && w.wake) {
        w.wake->Set();
      }
    }
    const auto deadline = std::chrono::steady_clock::now() + kWorkerShutdownTimeout;
    for (size_t i = 0; i < kMaximumClientCount; ++i) {
      auto& w = client_workers_[i];
      if (!w.thread) {
        continue;
      }
      const auto now = std::chrono::steady_clock::now();
      const auto left = now < deadline ? std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now)
                                       : std::chrono::milliseconds(0);
      rex::thread::Thread* host_thread = w.thread->thread();
      const bool exited =
          host_thread && rex::thread::Wait(host_thread, false, left) == rex::thread::WaitResult::kSuccess;
      if (!exited) {
        REXAPU_WARN("Audio worker of client {} did not exit in time; terminating", i);
        w.thread->Terminate(0);
      }
      w.thread.reset();
      own_worker_[i].store(false, std::memory_order_release);
    }
  }

  // Destroy all active client drivers (closes SDL audio devices, stopping
  // callback threads) before the semaphores they reference are destroyed.
  for (size_t i = 0; i < kMaximumClientCount; i++) {
    if (clients_[i].in_use) {
      DestroyDriver(clients_[i].driver);
      if (clients_[i].wrapped_callback_arg) {
        memory()->SystemHeapFree(clients_[i].wrapped_callback_arg);
      }
      clients_[i] = {nullptr, 0, 0, 0, false};
    }
  }
}

X_STATUS AudioSystem::RegisterClient(uint32_t callback, uint32_t callback_arg, size_t* out_index,
                                     HostFrameCallback host_callback, void* host_arg) {
  REXAPU_DEBUG("AudioSystem::RegisterClient: callback={:08X} callback_arg={:08X}", callback,
               callback_arg);
  auto global_lock = global_critical_region_.Acquire();

  auto index = FindFreeClient();
  assert_true(index >= 0);
  REXAPU_DEBUG("AudioSystem::RegisterClient: using client index={} queued_frames={}", index,
               queued_frames_);

  auto client_semaphore = client_semaphores_[index].get();
  auto ret = client_semaphore->Release(queued_frames_, nullptr);
  assert_true(ret);

  AudioDriver* driver;
  auto result = CreateDriver(index, client_semaphore, &driver);
  if (XFAILED(result)) {
    return result;
  }
  assert_not_null(driver);

  uint32_t ptr = memory()->SystemHeapAlloc(0x4);
  memory::store_and_swap<uint32_t>(memory()->TranslateVirtual(ptr), callback_arg);

  clients_[index] = {driver, callback, callback_arg, ptr, true, host_callback, host_arg};
  REXLOG_INFO("[audio] render driver client {} registered (callback {:08X})", index, callback);

  if (out_index) {
    *out_index = index;
  }
  global_lock.unlock();
  if (client_workers_on_) {  // port 472: its own worker (outside the lock: a thread start takes kernel locks)
    StartClientWorker(size_t(index));
  }

  return X_STATUS_SUCCESS;
}

X_STATUS AudioSystem::RegisterHostClient(HostFrameCallback callback, void* arg, size_t* out_index) {
  // The host callback goes in with the client, under the lock the worker reads a client under, so a worker cannot see
  // the client without it and spend a frame slot on it, which would never come back. (pgr3-nx, 2026-12-01, on port
  // 472: set inside RegisterClient, which starts the client's own worker after it lets the lock go; hexic2-nx held
  // the recursive lock around RegisterClient instead, which would now start that thread under it.)
  return RegisterClient(0, 0, out_index, callback, arg);
}

void AudioSystem::SubmitFrame(size_t index, uint32_t samples_ptr) {
  SCOPE_profile_cpu_f("apu");

  static uint32_t submit_count = 0;
  if (submit_count < 10) {
    REXAPU_DEBUG("AudioSystem::SubmitFrame called: index={} samples_ptr={:08X}", index,
                 samples_ptr);
    submit_count++;
  }

  auto global_lock = global_critical_region_.Acquire();
  assert_true(index < kMaximumClientCount);
  // banjo-nx: a frame for a client that is no longer registered has nowhere to go. Banjo destroys and recreates
  // its audio renderer about ten seconds into start-up; a callback of the old client that was still running when
  // it was unregistered arrived here and called through a null driver (the console's start-up crash of 2026-10-14,
  // twice out of two starts at 1020 MHz, where that callback takes longest).
  if (index >= kMaximumClientCount || clients_[index].driver == nullptr) [[unlikely]] {
    static std::atomic<uint32_t> dropped{0};
    if (dropped.fetch_add(1, std::memory_order_relaxed) < 8)
      REXLOG_WARN("[audio] frame for render driver client {} dropped: it is not registered", index);
    return;
  }
  (clients_[index].driver)->SubmitFrame(samples_ptr);
}

void AudioSystem::UnregisterClient(size_t index) {
  SCOPE_profile_cpu_f("apu");

  auto global_lock = global_critical_region_.Acquire();
  assert_true(index < kMaximumClientCount);
  // banjo-nx: the console's kernel does not return from this call while the client's callback is running; here the
  // worker thread may be in the middle of it (it took the callback under this lock and released the lock to run
  // it). Wait for that callback to return before the driver and the callback's argument go away: the lock is given
  // up while waiting, since the callback itself submits its frame under it. Bounded, in case the callback is
  // waiting for something the caller holds, and not when the callback itself unregisters.
  if (CallbackRunningElsewhere(index)) {  // port 472: worker 0's or the client's own
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
    bool returned = false;
    for (;;) {
      global_lock.unlock();
      rex::thread::Sleep(std::chrono::microseconds(200));
      global_lock.lock();
      if (!CallbackRunningElsewhere(index)) {
        returned = true;
        break;
      }
      if (std::chrono::steady_clock::now() >= deadline) break;
    }
    REXLOG_INFO("[audio] render driver client {}: unregistered while its callback was running; {}", index,
                returned ? "waited for it to return" : "it did not return within 250 ms");
  }
  REXLOG_INFO("[audio] render driver client {} unregistered (callback {:08X}, driver {})", index,
              clients_[index].callback, clients_[index].driver ? "present" : "none");
  if (clients_[index].driver == nullptr) {  // (not registered: nothing to destroy)
    clients_[index] = {nullptr, 0, 0, 0, false};
    return;
  }
  DestroyDriver(clients_[index].driver);
  memory()->SystemHeapFree(clients_[index].wrapped_callback_arg);
  clients_[index] = {nullptr, 0, 0, 0, false};

  // Drain the semaphore of its count.
  auto client_semaphore = client_semaphores_[index].get();
  rex::thread::WaitResult wait_result;
  do {
    wait_result = rex::thread::Wait(client_semaphore, false, std::chrono::milliseconds(0));
  } while (wait_result == rex::thread::WaitResult::kSuccess);
  assert_true(wait_result == rex::thread::WaitResult::kTimeout);
}

bool AudioSystem::Save(stream::ByteStream* stream) {
  stream->Write(kAudioSaveSignature);

  // Count the number of used clients first.
  // Any gaps should be handled gracefully.
  uint32_t used_clients = 0;
  for (size_t i = 0; i < kMaximumClientCount; i++) {
    if (clients_[i].in_use) {
      used_clients++;
    }
  }

  stream->Write(used_clients);
  for (uint32_t i = 0; i < kMaximumClientCount; i++) {
    auto& client = clients_[i];
    if (!client.in_use) {
      continue;
    }

    stream->Write(i);
    stream->Write(client.callback);
    stream->Write(client.callback_arg);
    stream->Write(client.wrapped_callback_arg);
  }

  return true;
}

bool AudioSystem::Restore(stream::ByteStream* stream) {
  if (stream->Read<uint32_t>() != kAudioSaveSignature) {
    REXAPU_ERROR("AudioSystem::Restore - Invalid magic value!");
    return false;
  }

  uint32_t num_clients = stream->Read<uint32_t>();
  for (uint32_t i = 0; i < num_clients; i++) {
    auto id = stream->Read<uint32_t>();
    assert_true(id < kMaximumClientCount);

    auto& client = clients_[id];

    // Reset the semaphore and recreate the driver ourselves.
    if (client.driver) {
      UnregisterClient(id);
    }

    client.callback = stream->Read<uint32_t>();
    client.callback_arg = stream->Read<uint32_t>();
    client.wrapped_callback_arg = stream->Read<uint32_t>();

    client.in_use = true;

    auto client_semaphore = client_semaphores_[id].get();
    auto ret = client_semaphore->Release(queued_frames_, nullptr);
    assert_true(ret);

    AudioDriver* driver = nullptr;
    auto status = CreateDriver(id, client_semaphore, &driver);
    if (XFAILED(status)) {
      REXAPU_ERROR(
          "AudioSystem::Restore - Call to CreateDriver failed with status "
          "{:08X}",
          status);
      return false;
    }

    assert_not_null(driver);
    client.driver = driver;
  }

  return true;
}

void AudioSystem::Pause() {
  if (paused_) {
    return;
  }
  paused_ = true;

  // Kind of a hack, but it works.
  shutdown_event_->Set();
  pause_fence_.Wait();
  if (client_workers_on_) {  // port 472: and every client worker parked
    {
      std::lock_guard<std::mutex> workers_lock(workers_mutex_);
      for (auto& w : client_workers_) {
        if (w.thread && w.wake) {
          w.wake->Set();
        }
      }
    }
    std::unique_lock<std::mutex> park_lock(park_mutex_);
    park_cv_.wait_for(park_lock, std::chrono::seconds(2),
                      [this] { return parked_ >= client_worker_count_ || !worker_running_; });
  }

  xma_decoder_->Pause();
}

void AudioSystem::Resume() {
  if (!paused_) {
    return;
  }
  paused_ = false;

  resume_event_->Set();
  if (client_workers_on_) {  // port 472
    {
      std::lock_guard<std::mutex> park_lock(park_mutex_);
    }
    park_cv_.notify_all();
  }

  xma_decoder_->Resume();
}

}  // namespace rex::audio
