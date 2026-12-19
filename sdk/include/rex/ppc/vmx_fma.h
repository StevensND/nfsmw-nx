#pragma once
// nfsmw-nx (2026-12-02, rebase): from NFSMW's SDK (rexglue-sdk-sw8); the 287's natives (nfsmw_matrices_nativo.cpp) use it.

// 08/10/2026 (NFSMW): multiplicación-suma vectorial con UN solo redondeo, como vmaddfp / vmaddcfp128 / vnmsubfp de la
// Xbox 360 (Xenia las modela como MulAdd fusionado; en vnmsubfp: «only one rounding should take place»).
//
// Por qué hace falta: el código del juego se compila con -ffp-contract=off para que GCC no fusione por su cuenta
// multiplicaciones y sumas que en la 360 eran dos instrucciones (fmul + fadd escalares, productos escalares). Antes
// esa fusión automática era la que daba a estas tres instrucciones su redondeo único; ahora se pide explícitamente.
// En ARM es la misma instrucción que generaba GCC (fmla), con el mismo FPCR: el resultado no cambia respecto a antes.
// Lo usa el generador con la opción vmx_fused_madd.

#include <cmath>
#include <cstring>

#include <simde/x86/sse.h>

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

namespace rex::ppc {

// a * b + c, un redondeo.
inline simde__m128 VmxMadd(simde__m128 a, simde__m128 b, simde__m128 c) noexcept {
#if defined(__aarch64__)
  float32x4_t na, nb, nc;
  std::memcpy(&na, &a, sizeof(na));
  std::memcpy(&nb, &b, sizeof(nb));
  std::memcpy(&nc, &c, sizeof(nc));
  const float32x4_t r = vfmaq_f32(nc, na, nb);
  simde__m128 out;
  std::memcpy(&out, &r, sizeof(out));
  return out;
#else
  float fa[4], fb[4], fc[4], fr[4];
  std::memcpy(fa, &a, sizeof(fa));
  std::memcpy(fb, &b, sizeof(fb));
  std::memcpy(fc, &c, sizeof(fc));
  for (int i = 0; i < 4; ++i) {
    fr[i] = std::fmaf(fa[i], fb[i], fc[i]);
  }
  simde__m128 out;
  std::memcpy(&out, fr, sizeof(out));
  return out;
#endif
}

// a * b - c, un redondeo (fma(a, b, -c): negar c es exacto).
inline simde__m128 VmxMsub(simde__m128 a, simde__m128 b, simde__m128 c) noexcept {
#if defined(__aarch64__)
  float32x4_t na, nb, nc;
  std::memcpy(&na, &a, sizeof(na));
  std::memcpy(&nb, &b, sizeof(nb));
  std::memcpy(&nc, &c, sizeof(nc));
  const float32x4_t r = vfmaq_f32(vnegq_f32(nc), na, nb);
  simde__m128 out;
  std::memcpy(&out, &r, sizeof(out));
  return out;
#else
  float fa[4], fb[4], fc[4], fr[4];
  std::memcpy(fa, &a, sizeof(fa));
  std::memcpy(fb, &b, sizeof(fb));
  std::memcpy(fc, &c, sizeof(fc));
  for (int i = 0; i < 4; ++i) {
    fr[i] = std::fmaf(fa[i], fb[i], -fc[i]);
  }
  simde__m128 out;
  std::memcpy(&out, fr, sizeof(out));
  return out;
#endif
}

}  // namespace rex::ppc
