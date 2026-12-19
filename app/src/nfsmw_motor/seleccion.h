// The hooks of the game's D3D (2005 XDK) for the deko3d renderer at Direct3D level. How they are installed: this port
// already hooks many of these addresses (the D3D trace, FlushState's marker, F1, the ring's waits, the creation of
// shaders...). So no REX_FUNC is defined here: each hook is a function `dk_nfsmw_sub_X(ctx, base)`, and the port
// calls it at the beginning of its own hook of that address with this renderer chosen (`nfsmw_renderizador =
// "deko3d_d3d"`), or defines the REX_FUNC if it has no hook there. With another renderer none of this runs.
#pragma once

#include <rex/hook.h>
#include <rex/ppc.h>

namespace deko3d_nfsmw {

// nfsmw_renderizador == "deko3d_d3d", read once (the choice holds for the whole session). The integration defines it.
bool Activo();

}  // namespace deko3d_nfsmw

// A hook with typed arguments: rex::ppc::HostToGuestFunction takes them from r3...
#define DK_NFSMW_GANCHO(subrutina, funcion)                                    \
  extern "C" void dk_nfsmw_##subrutina(PPCContext& ctx, uint8_t* base) {       \
    ::rex::ppc::HostToGuestFunction<funcion>(ctx, base);                       \
  }

// A hook that works with the context (the body goes after the macro).
#define DK_NFSMW_GANCHO_CRUDO(subrutina) \
  extern "C" void dk_nfsmw_##subrutina([[maybe_unused]] PPCContext& __restrict ctx, [[maybe_unused]] uint8_t* base)

// To call the original from a raw hook: __imp__sub_X(ctx, base).
#define DK_NFSMW_ORIGINAL(subrutina) REX_EXTERN(__imp__##subrutina)
