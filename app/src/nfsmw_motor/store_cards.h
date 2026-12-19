// Store cards of the Switch's SDK; the PC's SDK does not offer this interface.
#pragma once

#include <cstddef>
#include <cstdint>
#include <rex/platform.h>

#if REX_PLATFORM_SWITCH
#include <rex/system/xmemory.h>
#else
// Without references to the Switch runtime and without access to the guest's memory.
extern "C" {
inline uint8_t *RexStoreCardsData() { return nullptr; }
inline bool RexStoreCardsEnabled() { return false; }
inline bool RexStoreCardsVerifyEnabled() { return false; }
inline void RexStoreCardsMarkGuest(uint32_t, size_t) {}
inline void RexStoreCardsMarkHost(const void *, size_t) {}
inline void RexStoreCardsMarkPhysical(uint32_t, size_t) {}
inline uint32_t RexStoreCardsPhysicalOf(const void *) { return UINT32_MAX; }
inline uint64_t RexStoreCardsHostBytes(int) { return 0; }
inline void RexStoreCardsReportMiss(const void *, size_t) {}
}
#endif
