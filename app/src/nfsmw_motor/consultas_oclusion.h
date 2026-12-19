//The game's occlusion queries (the sun's flare), measured with the GPU.
//
// How the game uses them:
//   - Issue(BEGIN) (8258F810) marks with 0xFFFFFEED the words +0, +8, +16 and +24 of the last tile's count buffer and
//     calls 8258EA28(dev, query, 1); Issue(END) calls 8258EA28(dev, query, 0).
//   - 8258EA28 writes in the ring EVENT_WRITE_ZPD with RB_SAMPLE_COUNT_ADDR = buffer + 32 (BEGIN) or + 0 (END): the
//     Xbox 360 leaves there, little-endian, its 32-byte xe_gpu_depth_sample_counts.
//   - GetData (8258F998) never waits: while the marks are there, S_FALSE; otherwise the sum by tile of
//     ZPass_A(+16) + ZPass_B(+20) of END minus those of BEGIN (+48, +52). The flare (82225438) divides by the pixels of
//     the sun's square and smooths it.
// Each END submits its prefix; GetData without FLUSH polls without waiting. The slot keeps the closing of queries the
// game has not read.
#pragma once

#include <cstdint>

#include "renut_engine/gpu/backend/video.h"

namespace renut::gpu {

// The beginning (empezar) or the end of one of the game's queries: `cuentas` are the virtual addresses of the count
// buffers of its `mosaicos` (query+24+4i); `consulta` and `vida`, the object and its life (VidaConsulta) when marked.
// State().mutex, on the render thread.
void MarcaOclusionLocked(VideoState &s, bool empezar, const uint32_t *cuentas, uint32_t mosaicos, uint32_t consulta,
                         uint32_t vida);

// The life of each of the game's queries. The Release that frees it (8258F670, the reference from 1 to 0) calls
// ConsultaLiberada BEFORE it returns its buffers: it raises its life under the same lock as the write of the result,
// which only writes if the life is the one the mark had. So nothing is ever written to the buffers of a freed query,
// nor to those of another that reuses that memory. Any thread.
uint32_t VidaConsulta(uint32_t consulta);
void ConsultaLiberada(uint32_t consulta);

// Around the GPU's draw: the query it goes in (UINT32_MAX if no stretch is open or no queries are left). escala: the
// target's: the count is returned in the game's pixels. Only the extra samples the host imposes are taken off.
uint32_t EmpezarDibujoOclusionLocked(VideoState &s, float escala = 1.0f, uint32_t muestras_host = 1,
                                    uint32_t muestras_juego = 1);
void AcabarDibujoOclusionLocked(VideoState &s, uint32_t consulta);

// At the start of a command list, outside any pass (BeginListTiming): Vulkan resets the slot's queries in each
// frame's first list.
void ReiniciarOclusionLocked(VideoState &s);

// The GPU has finished slot `slot`: its stretches' counts go to the guest's memory. State().mutex.
void CompletarOclusionLocked(VideoState &s, uint32_t slot, bool retirar = true, uint32_t hasta = UINT32_MAX);
// With State().mutex: a poll from GetData (any thread), without waiting for the GPU.
bool OclusionActivaLocked();
// (nfsmw_oclusion_dibujos_inertes) A stretch is open, and draws that write nothing (neither colour nor depth: the
// square the game measures the sun with) are not skipped (render/draw.cpp, sasrt_gpu_skip_inert_draws).
bool OclusionGuardaInertesLocked();
void SondearOclusionLocked(VideoState &s, uint32_t consulta);
// nfsmw_diag_sol (diagnostics only): the draw an open query measures, with its DepthControl and its targets (size,
// EDRAM address and scale). Every second, a line with what was seen and the highest count written.
struct HostSurface;
void DiagSolDibujoLocked(uint32_t depth_control, const HostSurface *color, const HostSurface *depth, float escala);
// nfsmw_diag_sol_sin_z_s (diagnostics only): with N > 0, in the odd seconds of each N s stretch the measured draws go
// without a depth test (render/draw.cpp, the pipeline's key), to see whether their count of 0 is the depth.
bool DiagSolSinZLocked();

}  // namespace renut::gpu
