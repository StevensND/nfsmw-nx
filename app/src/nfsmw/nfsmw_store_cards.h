// Marking after native writes; the PC's SDK does not export store cards.
// Marking inline gave no gain on the console, so the call to the SDK stays. Before the call, the filter of
// banjo::hand::CardPage (cpu/banjo_hot_common.h): the renderer only reads the cards of the views of physical memory
// (0x7F000000-0x7FFFFFFF and from 0xA0000000) and that of the page before each one (render/draw.cpp, PhysicalOf and
// PagesCleanImpl), so a write of up to 4 KB (two pages at most) at any other address changes nothing that is read:
// the effects, materials, matrices and glue write to the virtual heap. Exact; the rest (over 4 KB, the raw physical
// view) goes to the call.
#pragma once

#if defined(__SWITCH__) || defined(NFSMW_SDK_STORE_CARDS)
#include <cstddef>
#include <cstdint>

#include <rex/system/xmemory.h>

namespace nfsmw::tarjetas {
[[gnu::always_inline]] inline bool PaginaLeida(uint32_t pagina) {
  return pagina - 0x9FFFFu <= 0x60000u || pagina - 0x7EFFFu <= 0x1000u;
}
[[gnu::always_inline]] inline bool NadieLee(uint64_t va, size_t bytes) {
  return va < 0x100000000ull && bytes - 1 < 4096u && !PaginaLeida(uint32_t(va >> 12)) &&
         !PaginaLeida(uint32_t((va + bytes - 1) >> 12));
}
[[gnu::always_inline]] inline void MarcarHost(const void* destino, size_t bytes) {
  if (NadieLee(uint64_t(static_cast<const uint8_t*>(destino) - RexStoreCardsData()), bytes)) {
    return;
  }
  RexStoreCardsMarkHost(destino, bytes);
}
[[gnu::always_inline]] inline void MarcarGuest(uint32_t direccion, size_t bytes) {
  if (NadieLee(direccion, bytes)) {
    return;
  }
  RexStoreCardsMarkGuest(direccion, bytes);
}
}  // namespace nfsmw::tarjetas

#define NFSMW_STORE_CARDS_GUEST(direccion, bytes) ::nfsmw::tarjetas::MarcarGuest((direccion), (bytes))
#define NFSMW_STORE_CARDS_HOST(destino, bytes) ::nfsmw::tarjetas::MarcarHost((destino), (bytes))
#define NFSMW_STORE_CARDS_PHYSICAL(direccion, bytes) RexStoreCardsMarkPhysical((direccion), (bytes))
#else
#define NFSMW_STORE_CARDS_GUEST(direccion, bytes) ((void)0)
#define NFSMW_STORE_CARDS_HOST(destino, bytes) ((void)0)
#define NFSMW_STORE_CARDS_PHYSICAL(direccion, bytes) ((void)0)
#endif
