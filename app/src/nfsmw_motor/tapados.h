#pragma once

// nfsmw-nx (2026-12-08, nfsmw_tapados, docs/diseno-recorte-tapados.md): scenery objects hidden behind others. The render
// thread reduces a view's depth to cells of 8x8 guest pixels (draw.cpp, TapadosReducirLocked): the scene's when the game
// resolves it, the road reflection's and the cube faces' at the colour resolve that clears it after. Once the GPU has run
// that frame it publishes the cells with the view-projection matrix of that frame (Publicar). The game thread tests each
// box of those views against them in GetVisibleState (app/src/nfsmw/nfsmw_d3d_registros_nativo.cpp).
// nfsmw_tapados: 0 off, 1 count only (the image is the same), 2 cut.

#include <cstdint>

namespace renut::gpu::tapados {

// The views: 0 the scene (view 1 of the game's table), 1 the road reflection (view 4), 2-7 the cube faces (18-23).
constexpr uint32_t kVistas = 8;

// 0 off, 1 count only, 2 cut (nfsmw_tapados, read once).
int Modo();

// Game thread, GetVisibleState of view 'v': the address of its eViewPlatInfo (three 4x4 matrices, view, projection and
// view-projection, then the six planes at +192).
void Vista(int v, uint32_t platinfo_va);

// Game thread, when a colour resolve that clears its depth after is queued: the view (1-7) asked about since the last
// such resolve, or -1 when none or several (the game culled them together: which one this is cannot be told).
int VistaDelBorrado();

// Game thread, when a resolve is queued: view 'v's view-projection matrix now, if its planes agree with the six the
// game keeps (the guard: else false, and that reduction is not made).
bool LeerVP(int v, float vp[16]);

// Render thread, when the GPU has run the frame of a reduction of view 'v': its cells (largest and smallest depth each,
// row after row) and that frame's matrix.
void Publicar(int v, uint32_t cells_x, uint32_t cells_y, const float *cells, const float vp[16]);

// Game thread: whether the world box [lo, hi] is hidden behind view 'v's last published depth (with margins).
bool Tapado(int v, const float lo[3], const float hi[3]);

// Game thread: the [tapados] line every 10 s (INFO).
void Informe();

}  // namespace renut::gpu::tapados
