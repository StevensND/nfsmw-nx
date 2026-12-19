#pragma once

/*
 * THE DEKO3D RENDERER AT DIRECT3D LEVEL, BEHIND nfsmw_renderizador = "deko3d_d3d". Only compiled with the CMake
 * option NFSMW_DEKO3D_D3D. Here is what the port needs to hand over to it the D3D addresses it already hooks:
 *   NFSMW_DEKO3D_D3D_CEDER(82593A10);   // at the start of the body of one of the port's hooks
 * With the renderer chosen it calls dk_nfsmw_sub_X and leaves; otherwise it does nothing and the hook goes on as
 * always. Without the CMake option it compiles nothing.
 */

#include <cstdint>

#include <rex/ppc.h>

#if NFSMW_DEKO3D_D3D

#define NFSMW_DK_GANCHOS(X)                                                                                   \
  X(82593A10) X(82593C50) X(825A40C0) X(8259BC90) X(8259C038) X(8259C470) X(82594C70) X(82596C18) X(82596F90) \
  X(825AAC08) X(82597D48) X(825A5D18) X(825989D8) X(8259A500) X(82592538) X(825992F0) X(82599680) X(825932D8) \
  X(82593600) X(825A1658) X(82598868) X(8258EA28) X(825999D8) X(82599A88) X(8258F670) X(82595170)

#define NFSMW_DK_DECLARAR(addr) extern "C" void dk_nfsmw_sub_##addr(PPCContext& ctx, uint8_t* base);
NFSMW_DK_GANCHOS(NFSMW_DK_DECLARAR)
#undef NFSMW_DK_DECLARAR

namespace nfsmw::deko3d_d3d {

// nfsmw_renderizador == "deko3d_d3d" (read once: it holds for the whole session).
bool Activo();

using Gancho = void (*)(PPCContext&, uint8_t*);

// The renderer's hook for an address, or nullptr (resolved at compile time).
template <uint32_t kDireccion>
constexpr Gancho GanchoDe() {
#define NFSMW_DK_CASO(addr)            \
  if constexpr (kDireccion == 0x##addr) \
    return &dk_nfsmw_sub_##addr;
  NFSMW_DK_GANCHOS(NFSMW_DK_CASO)
#undef NFSMW_DK_CASO
  return nullptr;
}

}  // namespace nfsmw::deko3d_d3d

#define NFSMW_DEKO3D_D3D_CEDER(addr)                                                                \
  if constexpr (constexpr auto dk_gancho = ::nfsmw::deko3d_d3d::GanchoDe<0x##addr>(); dk_gancho != nullptr) { \
    if (::nfsmw::deko3d_d3d::Activo()) {                                                           \
      dk_gancho(ctx, base);                                                                        \
      return;                                                                                      \
    }                                                                                              \
  }

#else

#define NFSMW_DEKO3D_D3D_CEDER(addr)

namespace nfsmw::deko3d_d3d {
constexpr bool Activo() {
  return false;
}
}  // namespace nfsmw::deko3d_d3d

#endif
