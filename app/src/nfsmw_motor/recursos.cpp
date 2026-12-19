// The game's resources are its own objects (its 2005 D3D makes and destroys them), so only their host side is
// released here when the game destroys them. D3DResource_Destroy (82594C70, r3 = resource): Release (825953D8) calls
// it when the last reference goes, and so do the setters when they let go of the previous object. The release of the
// surface, of every variant of the texture and of the shader at that address is queued behind the work that already
// uses it (each does nothing if there is none), and then the original runs, which waits for the resource's fence
// (completed by the render thread: anillo.cpp) and frees its memory.
#include <rex/hook.h>
#include <rex/types.h>

#include "renut_engine/gpu/backend/queued.h"  // NFSMW (05/11): foto parcial
#include "renut_engine/gpu/backend/render_thread.h"
#include "seleccion.h"
#include "renut_engine/gpu/guest/resources.h"
#include "renut_engine/gpu/guest/guest_memory.h"
#include "store_cards.h"
#include "renut_engine/gpu/render/surfaces.h"
#include "renut_engine/gpu/render/textures.h"

using namespace renut::gpu;

DK_NFSMW_ORIGINAL(sub_82594C70);

// void D3DResource_Destroy(D3DResource *pThis) [82594C70]
DK_NFSMW_GANCHO_CRUDO(sub_82594C70) {
  const u32 recurso = ctx.r3.u32;
  if (recurso) {
    render_thread::Queue([recurso] {
      ReleaseHostSurfaceLocked(recurso);
      ReleaseHostTextureLocked(recurso);
      ReleaseGuestShaderLocked(recurso);
    });
  }
  __imp__sub_82594C70(ctx, base);
}

// D3DResource_Unlock (82595170, r3 = resource, r4/r5 = the addresses of the data). The textures are written between
// LockRect and UnlockRect (82589DF0 / 82589E08, which jumps here). The host's texture is uploaded again at its next
// use (NoteTextureUnlocked), and textures that do not change are no longer hashed each frame (textures.cpp).
DK_NFSMW_ORIGINAL(sub_82595170);

DK_NFSMW_GANCHO_CRUDO(sub_82595170) {
  const u32 recurso = ctx.r3.u32;
  __imp__sub_82595170(ctx, base);
  // The writes between Lock and Unlock have ended. Marks the data as well as invalidating the texture; the PC's SDK
  // keeps this off.
  if (RexStoreCardsEnabled()) {
    u32 datos_recurso = recurso;
    const auto *r = GuestPtr<const d3d::Resource>(recurso);
    // A texture level is unlocked as a surface: covering the whole parent's storage does not depend on which level or
    // rectangle was locked.
    if (r && d3d::CommonType(r->Common) == d3d::ResourceType::Surface &&
        (u32(r->Common) & d3d::kCommonSurfaceOfTexture)) {
      datos_recurso = GuestPtr<const d3d::Surface>(recurso)->Parent;
      r = GuestPtr<const d3d::Resource>(datos_recurso);
    }
    if (r) {
      switch (d3d::CommonType(r->Common)) {
        case d3d::ResourceType::Texture: {
          const auto *t = GuestPtr<const d3d::BaseTexture>(datos_recurso);
          const TextureFetch fetch = TextureFetch::FromHeader(t->Format);
          if (fetch.IsTexture()) {
            u32 base_bytes = 0, mip_bytes = 0;
            // Without TextureGuestExtent's memo, which belongs to the render thread.
            GetTextureDataSizes(fetch, base_bytes, mip_bytes);
            if (fetch.BasePage() && base_bytes)
              RexStoreCardsMarkPhysical(fetch.BasePage() << 12, base_bytes);
            if (fetch.MipPage() && mip_bytes)
              RexStoreCardsMarkPhysical(fetch.MipPage() << 12, mip_bytes);
          }
          break;
        }
        case d3d::ResourceType::VertexBuffer: {
          const auto *v = GuestPtr<const d3d::VertexBuffer>(recurso);
          RexStoreCardsMarkGuest(u32(v->Format.dword[0]) & ~3u, u32(v->Format.dword[1]) & 0x3FFFFFCu);
          break;
        }
        case d3d::ResourceType::IndexBuffer: {
          const auto *i = GuestPtr<const d3d::IndexBuffer>(recurso);
          RexStoreCardsMarkGuest(i->Address, i->Size);
          break;
        }
        default:
          break;
      }
    }
  }
  // nfsmw-nx (2026-12-07, tanda 7: port 407 of renut_nx_ultimate_base): the texture's written ranges (its base and mip
  // data), so a tiled texture's next check hashes it whole (textures.cpp CheckedHash). Here, once the writes are done:
  // NFSMW does not hook the lock (renut_nx_ultimate_base notes the range at both).
  if (recurso) {
    u32 datos = recurso;
    const auto *r = GuestPtr<const d3d::Resource>(recurso);
    if (r && d3d::CommonType(r->Common) == d3d::ResourceType::Surface &&
        (u32(r->Common) & d3d::kCommonSurfaceOfTexture)) {
      datos = GuestPtr<const d3d::Surface>(recurso)->Parent;
      r = GuestPtr<const d3d::Resource>(datos);
    }
    if (r && d3d::CommonType(r->Common) == d3d::ResourceType::Texture) {
      const TextureFetch fetch = TextureFetch::FromHeader(GuestPtr<const d3d::BaseTexture>(datos)->Format);
      if (fetch.IsTexture()) {
        u32 base_bytes = 0, mip_bytes = 0;
        GetTextureDataSizes(fetch, base_bytes, mip_bytes);
        if (fetch.BasePage() && base_bytes)
          NoteTextureLockRange(datos, fetch.BasePage() << 12, base_bytes);
        if (fetch.MipPage() && mip_bytes)
          NoteTextureLockRange(datos, fetch.MipPage() << 12, mip_bytes);
      }
    }
  }
  // In the render thread's queue, behind the draws before the Unlock and ahead of those after it. The Unlock's range
  // (port 407) on this thread and the mark on the render thread, in order with the draws (MarkTextureUnlockedLocked,
  // render/textures.cpp).
  if (recurso) {
    NoteTextureUnlockRange(recurso);
    render_thread::Queue([recurso] { MarkTextureUnlockedLocked(recurso); });
  }
}

// LockRect waits only for the luminance's resolves.
#include "lecturas_resueltas.h"
#if defined(NFSMW_LOCKRECT_PREVIO)
REX_EXTERN(nfsmw_lockrect_anterior);
#else
REX_EXTERN(__imp__sub_82589DF0);
#define nfsmw_lockrect_anterior __imp__sub_82589DF0
#endif
REX_EXTERN(nfsmw_luminancia_anterior);

REX_HOOK_RAW(sub_82589DF0) {
  if (deko3d_nfsmw::Activo()) {
    const auto *texture = GuestPtr<const d3d::BaseTexture>(ctx.r3.u32);
    const u32 address = texture ? (TextureFetch::FromHeader(texture->Format).BasePage() << 12) & 0x1FFFFFFFu : 0;
    if (address == 0x08B46000u || address == 0x08B4A000u) {
      const bool al_dia = LuminanciaAlDia(address);
      const bool corta = !al_dia && EsperarLuminanciaCorta(address);
      if (!al_dia && !corta) {
        render_thread::Queue([address] { EsperarLecturaLocked(State(), address); });
        render_thread::Drain();
      }
      NotarLockLuminancia(al_dia ? 0 : corta ? 1 : 2);
    }
    InformarLecturasOmitidas();
  }
  nfsmw_lockrect_anterior(ctx, base);
}

REX_HOOK_RAW(sub_82223308) {
  if (deko3d_nfsmw::Activo()) {
    const u32 address = ctx.r3.u32;
    if ((address & 0x1FFFFFFFu) == 0x08B46000u || (address & 0x1FFFFFFFu) == 0x08B4A000u) {
      const bool al_dia = LuminanciaAlDia(address);
      const bool corta = !al_dia && EsperarLuminanciaCorta(address);
      if (!al_dia && !corta) {
        render_thread::Queue([address] { EsperarLecturaLocked(State(), address); });
        render_thread::Drain();
      }
      NotarLockLuminancia(al_dia ? 0 : corta ? 1 : 2);
    }
    InformarLecturasOmitidas();
  }
  nfsmw_luminancia_anterior(ctx, base);
}
