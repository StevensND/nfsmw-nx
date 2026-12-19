/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2013 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#pragma once

#include <atomic>
#include <condition_variable>  // port 472
#include <mutex>
#include <queue>
#include <thread>

#include <rex/kernel.h>
#include <rex/memory.h>
#include <rex/system/interfaces/audio.h>
#include <rex/system/function_dispatcher.h>
#include <rex/system/xthread.h>
#include <rex/thread.h>
#include <rex/thread/mutex.h>

namespace rex::stream {
class ByteStream;
}  // namespace rex::stream

namespace rex::audio {

constexpr memory::fourcc_t kAudioSaveSignature = memory::make_fourcc("XAUD");

class AudioDriver;
class WmaPlayer;
class XmaDecoder;

// Hook before each audio frame requested from the game (robotic audio in the alley crashes): the app
// can wait there until the game's audio server thread has its packet, instead of letting the frame go
// out with that voice silent. Called by the Audio Worker thread right before the client callback, with
// no game locks held. nullptr = none. With audio_client_workers (port 472) each client has a worker of its own: the
// hook may then run for two different clients at once (never twice at once for one client).
using HookBeforeFrame = void (*)(size_t client_index);
void SetHookBeforeFrame(HookBeforeFrame hook);
// Port 734 (ds2-nx 0.0.7, b57e117): called on the audio worker when the client's callback has returned: the guest
// has rendered (and submitted) the frame, every source it read for it has been read. ds2-nx wakes FMOD's mixer from
// it (its crackle fix). nullptr = none (the default: one acquire load a frame).
using HookAfterFrame = void (*)(size_t client_index);
void SetHookAfterFrame(HookAfterFrame hook);

class AudioSystem : public system::IAudioSystem {
 public:
  virtual ~AudioSystem();

  memory::Memory* memory() const { return memory_; }
  runtime::FunctionDispatcher* function_dispatcher() const { return function_dispatcher_; }
  XmaDecoder* xma_decoder() const { return xma_decoder_.get(); }

  virtual X_STATUS Setup(system::KernelState* kernel_state);
  virtual void Shutdown();

  // hexic2-nx (2026-11-04): a client with a host callback, for host-side sound (WmaPlayer): called on the audio worker for each frame
  // the output consumes (with audio_client_workers, port 472: on its own worker), and it must SubmitFrame every time.
  // Unregistered like any other.
  using HostFrameCallback = void (*)(void* arg);
  X_STATUS RegisterClient(uint32_t callback, uint32_t callback_arg, size_t* out_index,
                          HostFrameCallback host_callback = nullptr, void* host_arg = nullptr);
  X_STATUS RegisterHostClient(HostFrameCallback callback, void* arg, size_t* out_index);
  WmaPlayer* wma_player() const { return wma_player_.get(); }
  void UnregisterClient(size_t index);
  void SubmitFrame(size_t index, uint32_t samples_ptr);

  bool Save(stream::ByteStream* stream);
  bool Restore(stream::ByteStream* stream);

  bool is_paused() const { return paused_.load(); }
  void Pause();
  void Resume();

 protected:
  explicit AudioSystem(runtime::FunctionDispatcher* function_dispatcher);

  virtual void Initialize();

  void WorkerThreadMain();
  // Port 472 (audio_client_workers): a client's own worker, its start, the callback run (both kinds of worker), and
  // a worker's stop while paused.
  void ClientWorkerMain(size_t index);
  bool StartClientWorker(size_t index);
  void RunClientCallback(system::XHostThread* thread, size_t index, uint32_t& diag_pump_count, bool own_worker);
  void ParkClientWorker();
  bool CallbackRunningElsewhere(size_t index) const;

  virtual X_STATUS CreateDriver(size_t index, rex::thread::Semaphore* semaphore,
                                AudioDriver** out_driver) = 0;
  virtual void DestroyDriver(AudioDriver* driver) = 0;

  static constexpr size_t kMaximumQueuedFrames = 64;

  memory::Memory* memory_ = nullptr;
  runtime::FunctionDispatcher* function_dispatcher_ = nullptr;
  std::unique_ptr<XmaDecoder> xma_decoder_;
  std::unique_ptr<WmaPlayer> wma_player_;
  uint32_t queued_frames_;

  std::atomic<bool> worker_running_ = {false};
  system::object_ref<system::XHostThread> worker_thread_;

  rex::thread::global_critical_region global_critical_region_;
  static const size_t kMaximumClientCount = 8;
  struct {
    AudioDriver* driver;
    uint32_t callback;
    uint32_t callback_arg;
    uint32_t wrapped_callback_arg;
    bool in_use;
    HostFrameCallback host_callback;
    void* host_arg;
  } clients_[kMaximumClientCount];

  int FindFreeClient();

  // banjo-nx: the client whose callback the worker thread is running (-1: none), set and cleared under the global
  // lock, and that thread. UnregisterClient waits for it (see there).
  std::atomic<int> dispatching_client_ = {-1};
  std::thread::id dispatch_thread_;

  // Port 472 (2026-12-01, audio_client_workers; the idea from ramonDias07's Budokai3-nx, audio_parallel_client_callbacks,
  // measured on the console at 1020 MHz: two mixers of ~2.8 ms each ran one after the other past the 5.33 ms audio
  // period, 54-260 starved requests every 10 s, 1.3 with a worker each). Read at Setup.
  bool client_workers_on_ = false;
  system::KernelState* kernel_state_ = nullptr;
  struct ClientWorker {
    system::object_ref<system::XHostThread> thread;  // "Audio Worker cN"
    std::unique_ptr<rex::thread::Event> wake;        // pause, shutdown
  };
  ClientWorker client_workers_[kMaximumClientCount];
  std::atomic<bool> own_worker_[kMaximumClientCount] = {};  // set once client N's worker runs: worker 0 leaves it
  std::atomic<bool> own_dispatching_[kMaximumClientCount] = {};  // client N's worker is in its callback (global lock)
  std::thread::id own_dispatch_thread_[kMaximumClientCount];
  std::mutex client_callback_mutex_[kMaximumClientCount];  // one callback of a client at a time (worker 0's last wait)
  std::mutex guest_callback_mutex_;  // guest callback code, given up in its guest waits (SetMutexReleasedDuringGuestWaits)
  std::mutex workers_mutex_;         // client_workers_[].thread
  std::mutex park_mutex_;            // the paused client workers (park_cv_, parked_, client_worker_count_)
  std::condition_variable park_cv_;
  size_t parked_ = 0, client_worker_count_ = 0;

  std::unique_ptr<rex::thread::Semaphore> client_semaphores_[kMaximumClientCount];
  // Event is always there in case we have no clients.
  std::unique_ptr<rex::thread::Event> shutdown_event_;
  rex::thread::WaitHandle* wait_handles_[kMaximumClientCount + 1];

  std::atomic<bool> paused_ = {false};  // port 472: read by every worker
  rex::thread::Fence pause_fence_;
  std::unique_ptr<rex::thread::Event> resume_event_;
};

}  // namespace rex::audio
