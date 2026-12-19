// CPU readback of resolved textures; luminance with a fence of its own up to LockRect.
#pragma once

#include <cstdint>

#include <rex/types.h>

#include "renut_engine/gpu/backend/video.h"
#include "renut_engine/gpu/render/texture_layout.h"
#include "renut_engine/gpu/render/textures.h"

namespace renut::gpu {

// After the colour Resolve to `dest` (already in SHADER_READ): if it is small (up to 4,096 texels), of 4 bytes a
// texel and at scale 1, it copies the rectangle (host_x, host_y, width x height) to the current slot's readback
// buffer and notes where it goes in the guest (`fetch` of the destination, at guest_x/guest_y; textura_va, its
// header). State().mutex. If a resolve to a destination of width x height is read for the guest (up to 64x64 texels),
// the base's hand-over must not leave it in the image: it would be neither copied nor read.
bool LecturaResueltaPara(uint32_t ancho, uint32_t alto);
// A resolve to texture `textura_va` queued (game thread, QueueResolve), and whether the last one queued to the
// luminance of `direccion` is already written in the guest's memory (the LockRect does not wait then).
void NotarResolveLuminancia(uint32_t textura_va);
bool LuminanciaAlDia(uint32_t direccion);
// false if it did not queue it (the base's readbacks take it then).
bool LeerResueltaLocked(VideoState &s, HostTexture &dest, const TextureFetch &fetch, uint32_t host_x, uint32_t host_y,
                        uint32_t ancho, uint32_t alto, uint32_t guest_x, uint32_t guest_y, uint32_t textura_va);

// The GPU has finished slot `slot`: its readbacks go to the guest's memory, marking the physical cards after each
// copied texel (tiled ones too). State().mutex.
void CompletarLecturasLocked(uint32_t slot, uint32_t hasta = UINT32_MAX, bool retirar = true);
// nfsmw-nx (2026-12-08, nfsmw_tapados): the reduced depth of a frame slot the GPU has run (render/draw.cpp).
void TapadosCompletarLocked(uint32_t frame_slot);
// Submission at the resolve, and a wait only when the luminance is locked.
void EnviarLecturasLocked(VideoState &s);
void EsperarLecturaLocked(VideoState &s, uint32_t direccion);
void InformarLecturasOmitidas();
// (nfsmw_lum_sondeo) Publishes the luminances whose fence has passed, without waiting (render thread, at each kick).
// State().mutex.
void SondearLuminanciasLocked(VideoState &s);
// (nfsmw_lum_espera_corta) Waits for that luminance only (up to 30 ms), and the game's thread publishes it as soon as
// its fence passes; false = the queue has to be drained. Without State().mutex (it takes it).
bool EsperarLuminanciaCorta(uint32_t direccion);
// Counts the luminance's LockRect calls (game thread): 0 up to date, 1 after the short wait, 2 draining the render
// queue. A line every 10 s.
void NotarLockLuminancia(int como);

}  // namespace renut::gpu
