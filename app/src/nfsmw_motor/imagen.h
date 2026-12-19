// The settings of the menu's Picture tab (yellow filter and motion blur) over the base's engine. Both are made with
// the constants the game sends to the final pass (VisualTreatment), without touching the shaders: they are changed in
// the device's mirror just before that draw and put back just after it, so the game never sees them changed. With
// both as on the Xbox 360 nothing is done. Implemented in shaders.cpp, beside the registry of the game's shaders.
#pragma once

#include <atomic>

#include "nfsmw_d3d.h"

namespace deko3d_nfsmw {

// Some setting differs from the original.
extern std::atomic<bool> g_imagen_activa;

// One of the game's pixel shaders just made (game thread): notes whether it is one of the passes with the colour
// curve.
void NotarShaderImagen(u32 objeto, u64 huella);

// The constants changed while it lives, if the current pixel shader is one of those passes.
class ConstantesImagen {
 public:
  explicit ConstantesImagen(u32 dev) {
    if (g_imagen_activa.load(std::memory_order_relaxed)) [[unlikely]]
      Poner(dev);
  }
  ~ConstantesImagen() {
    if (cuantas_) [[unlikely]]
      Quitar();
  }
  ConstantesImagen(const ConstantesImagen &) = delete;
  ConstantesImagen &operator=(const ConstantesImagen &) = delete;

 private:
  void Poner(u32 dev);
  void Quitar();
  void Cambiar(u32 registro, u32 componente, float valor);

  Dispositivo d_;
  u64 grupos_ = 0;
  u32 cuantas_ = 0;
  struct {
    u32 offset, antes;
  } previas_[19];
};

}  // namespace deko3d_nfsmw
