// What the hooks of the game's D3D share. It takes the place of d3d_native.h, whose offsets are those of another
// game's device (2008) and do not fit here.
#pragma once

#include <bit>

#include <rex/types.h>

#include "renut_engine/gpu/d3d/d3d.h"
#include "renut_engine/gpu/d3d/d3d_native.h"  // TouchBit, TouchSlotOf and g_touch (the chunks' marks)
#include "renut_engine/gpu/guest/guest_memory.h"
#include "store_cards.h"

namespace deko3d_nfsmw {

using renut::gpu::GuestPtr;

// The bytes of the guest's device (big-endian), with the offsets of d3d.h. Writes to the device do not mark store
// cards: the renderer only tests with them its copies of vertices and indices, and the device never holds them; if it
// shares a page with a buffer, the buffer's bytes do not change with these writes and its copy is still valid. The
// layer's writes mark their chunk like the base's setters (d3d_native.h Device::SetW: compare when setting, and mark
// only a new value), in the device's touch slot MarkedDelta reads (DeltaMarksOf). With nfsmw_marcados_siempre = false
// those chunks are not compared at each draw (queued.cpp): only the marks, the tags and the spaced check count (with
// renut_marks_learn).
struct Dispositivo {
  u32 va = 0;
  u8 *bytes = nullptr;

  explicit operator bool() const { return bytes != nullptr; }

  void Marcar(u32 offset, u32 size) const {
    renut::gpu::native::g_touch[renut::gpu::native::TouchSlotOf(va)].chunks |=
        renut::gpu::native::TouchBit(offset) | renut::gpu::native::TouchBit(offset + size - 1);
  }
  u32 W(u32 offset) const { return *reinterpret_cast<const be_u32 *>(bytes + offset); }
  void SetW(u32 offset, u32 value) {
    be_u32 &w = *reinterpret_cast<be_u32 *>(bytes + offset);
    if (u32(w) == value) {
      return;
    }
    w = value;
    Marcar(offset, 4);
  }
  u8 B(u32 offset) const { return bytes[offset]; }
  void SetB(u32 offset, u8 value) {
    if (bytes[offset] == value) {
      return;
    }
    bytes[offset] = value;
    Marcar(offset, 1);
  }
  float F(u32 offset) const { return std::bit_cast<float>(W(offset)); }
  u64 Q(u32 offset) const { return *reinterpret_cast<const be_u64 *>(bytes + offset); }
  void SetQ(u32 offset, u64 value) {
    be_u64 &q = *reinterpret_cast<be_u64 *>(bytes + offset);
    if (u64(q) == value) {
      return;
    }
    q = value;
    Marcar(offset, 8);
  }
};

inline Dispositivo DispositivoEn(u32 va) {
  return Dispositivo{va, va ? GuestPtr<u8>(va) : nullptr};
}

// The renderer is ready to take work (the host made and not closing).
bool Listo();

// Diagnostics: the destination texture of the last Resolve the game asked for (game thread).
extern u32 g_ultimo_resolve;

// FlushState (825A40C0) without packets (dibujos.cpp): the game's streams and shaders, and the masks as the original.
void FlushStateSinPaquetes(u32 dev, bool dibujo_inmediato = false);

// nfsmw_diag_saltos (dibujos.cpp, diagnostics only): counts the draw for the pairs of shaders that appear or
// disappear from one frame to the next. Does nothing with the cvar off.
void DiagnosticarSaltosDev(u32 dev, u32 cuenta_dibujo);

// nfsmw_diag_sol (consultas.cpp, diagnostics only): the draws made with one of the game's queries open. BeginVertices
// passes its vertices (the game writes them later; they are read at the END); the others, nullptr. Game thread.
void NotarDibujoConsulta(const u8 *vertices, u32 zancada, u32 cuenta);

}  // namespace deko3d_nfsmw
