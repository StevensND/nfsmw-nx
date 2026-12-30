/**
 * @file    gpu/guest/vblank.cpp
 * @brief   Port 1106: vblank.h.
 */
#include "renut_engine/gpu/guest/vblank.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/kernel/xboxkrnl/video.h>
#include <rex/system/function_dispatcher.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xmemory.h>
#include <rex/system/xthread.h>
#include <rex/system/xvideo.h>
#include <rex/thread.h>

#include "renut_engine/display_sync.h"  // rex::graphics::g_display_refresh_wait
#include "renut_engine/gpu/banjo_renut_select.h"
#include "renut_engine/gpu/d3d/d3d.h"
#include "renut_engine/gpu/guest/guest_memory.h"
#include "renut_engine/gpu/guest/vblank_rule.h"
#include "renut_engine/gpu/log.h"

REXCVAR_DECLARE(bool, banjo_vblank_from_display);  // port 172
REXCVAR_DEFINE_BOOL(renut_vblank_callback, true, "Renut",
                    "Renut's renderer: a game's D3DDevice_SetVerticalBlankCallback function is called at each vertical "
                    "blank, as Direct3D's interrupt handler does on the console (port 1106; tekken6-nx, gracemeria-nx: "
                    "without it such a game waits for ever after its first image). The display's refreshes with "
                    "banjo_vblank_from_display, else a 60 Hz timer. Only for a port that hooks the setter "
                    "(guest/vblank.cpp). false: the callback is only kept")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace renut::gpu::vblank {
namespace {

constexpr Offsets kOffsets{d3d::kDeviceOffsetVBlankCallback, d3d::kDeviceOffsetVBlankCount, d3d::kDeviceOffsetSwapCount};
static_assert(Usable(kOffsets, d3d::kDeviceAllocSize), "d3d.h: the vertical-blank words of this game's XDK");

std::atomic<u32> g_device{0};
std::atomic<bool> g_stop{false};
std::mutex g_mutex;  // g_thread
// Never destroyed: at the process's exit the kernel is gone before the statics are.
auto &g_thread = *new rex::system::object_ref<rex::system::XHostThread>();

int64_t NowNs() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

// One blank: the count, then the callback with D3DVBLANKDATA {VBlank, Swap, Flags}. Swap: the console's handler gives
// the swaps the display has taken; Renut's Swap takes each at once, so the Swap calls. Flags: 0, as the handler's.
void Blank(rex::system::KernelState *kernel, rex::system::XThread *thread, u32 data_va) {
  const u32 device = g_device.load(std::memory_order_acquire);
  auto *count = device ? GuestPtr<be_u32>(device + kOffsets.count) : nullptr;
  const auto *callback = device ? GuestPtr<const be_u32>(device + kOffsets.callback) : nullptr;
  const auto *swaps = device ? GuestPtr<const be_u32>(device + kOffsets.swaps) : nullptr;
  auto *data = GuestPtr<be_u32>(data_va);
  if (!count || !callback || !swaps || !data)
    return;
  *count = u32(*count) + 1;
  const u32 function = *callback;
  if (!function)
    return;
  data[0] = u32(*count);
  data[1] = u32(*swaps);
  data[2] = 0u;
  uint64_t args[] = {data_va};
  kernel->function_dispatcher()->ExecuteInterrupt(thread->thread_state(), function, args, 1);
}

int Loop(rex::system::KernelState *kernel, u32 data_va) {
  auto *thread = rex::system::XThread::GetCurrentThread();
  if (!thread)
    return 1;
  thread->SetActiveCpu(2);  // the processor D3D's interrupt handler runs on
  rex::system::X_VIDEO_MODE mode;
  rex::kernel::xboxkrnl::VdQueryVideoMode(&mode);
  const int64_t period = PeriodNs(double(float(mode.refresh_rate)));
  const bool follow_display = REXCVAR_GET(banjo_vblank_from_display);
  const auto running = [&] { return !g_stop.load(std::memory_order_acquire) && !kernel->is_terminating_title(); };

  int64_t due = NowNs() + period;
  uint64_t seen = 0;
  bool on_display = false;
  while (running()) {
    // The display's refreshes, as the SDK's own vblank worker (port 172); the timer's only while none comes.
    if (auto *wait = follow_display ? rex::graphics::g_display_refresh_wait : nullptr) {
      if (!on_display) {
        seen = wait(UINT64_MAX, 0);
        on_display = true;
      }
      const uint64_t refresh = wait(seen, uint64_t(period) * 3 / 2);
      const int64_t now = NowNs();
      if (refresh == seen && now < due)
        continue;
      seen = refresh;
      due = now + period;
      Blank(kernel, thread, data_va);
      continue;
    }
    const int64_t now = NowNs();
    if (now < due) {
      rex::thread::Sleep(std::chrono::microseconds(std::clamp<int64_t>((due - now) / 1000, 100, 50000)));
      continue;
    }
    due = NextDue(due, now, period);
    Blank(kernel, thread, data_va);
  }
  return 0;
}

}  // namespace

void SetCallback(u32 device_va, u32 callback) {
  auto *slot = device_va ? GuestPtr<be_u32>(device_va + kOffsets.callback) : nullptr;
  if (!slot)
    return;
  *slot = callback;
  static const bool on = REXCVAR_GET(renut_vblank_callback);
  RGPU_INFO("Vertical-blank callback {:08X} on device {:08X}{}", callback, device_va,
            on ? "" : " (not called: renut_vblank_callback is off)");
  if (!on || !callback)
    return;
  g_device.store(device_va, std::memory_order_release);
  std::lock_guard lock(g_mutex);
  if (g_thread || g_stop.load(std::memory_order_acquire))
    return;
  auto *kernel = REX_KERNEL_STATE();
  const u32 data_va = kernel && kernel->memory() ? kernel->memory()->SystemHeapAlloc(16) : 0;
  if (!data_va) {
    RGPU_ERROR("Vertical-blank callback: no kernel or no guest memory; it is not called");
    return;
  }
  g_thread = rex::system::object_ref<rex::system::XHostThread>(new rex::system::XHostThread(
      kernel, 128 * 1024, 0, [kernel, data_va] { return Loop(kernel, data_va); }));
  g_thread->set_name("Renut vertical blank");
  if (g_thread->Create() != 0) {  // X_STATUS_SUCCESS
    RGPU_ERROR("Vertical-blank callback: its thread cannot start; it is not called");
    g_thread.reset();
    kernel->memory()->SystemHeapFree(data_va);
  }
}

void ForgetDevice(u32 device_va) {
  u32 expected = device_va;
  if (device_va)
    g_device.compare_exchange_strong(expected, 0, std::memory_order_acq_rel);
}

void Stop() {
  g_stop.store(true, std::memory_order_release);
  std::lock_guard lock(g_mutex);
  if (!g_thread)
    return;
  uint64_t timeout = uint64_t(int64_t(-200) * 10000);  // 200 ms, relative, in 100 ns
  g_thread->Wait(0, 0, 0, &timeout);
}

}  // namespace renut::gpu::vblank

namespace {
[[maybe_unused]] void D3DDevice_SetVerticalBlankCallback_hook(u32 device, u32 callback) {
  renut::gpu::vblank::SetCallback(device, callback);
}
}  // namespace

// Not registered in the base (Katamari's image has no D3DDevice_SetVerticalBlankCallback). A port with it writes, in full (the
// post-codegen tools find hooks by their text), with the setter's address (Tekken 6: 824D9EA8; Ace Combat 6: 821F15A8):
//   BANJO_RENUT_HOOK(sub_XXXXXXXX, D3DDevice_SetVerticalBlankCallback_hook);
