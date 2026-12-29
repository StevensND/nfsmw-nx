// Port 1057 (Enslaved-NX F12, 2026-12-26): what the rest of the program calls in Renut's files, for a build without them (CMake
// BANJO_RENUT_RENDERER=OFF: a new game's first boots on the SDK's own renderer). It did not link. No display thread here: the frame
// limiter paces on its own clock; no frame figures; the anti-aliasing keys are one value for both console modes.
#include <atomic>
#include <cstdint>

#include "renut_engine/display_sync.h"
#include "renut_engine/gpu/banjo_renut_deko3d.h"
#include "renut_engine/gpu/banjo_renut_tuning.h"
#include "renut_engine/perf/frame_stats.h"

#if BANJO_RENUT_RENDERER
#error "src/renut_off_stubs.cpp is for a build without Renut's renderer (app/CMakeLists.txt)"
#endif

namespace renut::gpu {
void S4CaptureRequest(int, const char*) {}  // the capture combo (L3 + R3): the renderer's own frames, none here
}  // namespace renut::gpu

namespace banjo::renut_gpu::deko3d {
ShaderPrepProgress& ShaderPrep() {  // the "preparing shaders" screen asks it every frame: never active
  static ShaderPrepProgress none;
  return none;
}
}  // namespace banjo::renut_gpu::deko3d

namespace renut::frame_stats {
Snapshot Get() { return {}; }
Numbers GetNumbers() { return {}; }  // port 1691
PacingSnapshot GetPacingSnapshot() { return {}; }
void OnGameThreadWait(double, int) {}
}  // namespace renut::frame_stats

namespace banjo::display_sync {
void Start() {}
uint64_t NextRelease(uint64_t, uint64_t, uint64_t, bool* anchored) {
  *anchored = false;
  return 0;  // (not known: the limiter's own timer)
}
void NoteRelease(uint64_t, bool) {}
bool QueueDrainOn() { return false; }
bool FramePacingOn() { return false; }
void WaitForFrameStart() {}
bool TakeHold() { return false; }
}  // namespace banjo::display_sync

namespace banjo::renut_gpu {
// The in-run A/B (renut_ab_auto) belongs to the renderer: always its "on" half, for the generated code and the natives that ask.
#if !defined(SSASR_NO_AB)  // port 2027
std::atomic<int> g_ab_off{0};
int g_ab_off_plain = 0;
#endif
uint64_t g_ab_draws = 0;
bool SmaaPerMode() { return false; }
bool MsaaPerMode() { return false; }
}  // namespace banjo::renut_gpu
