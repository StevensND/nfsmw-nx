/*
 * Port 1300 (PES18-NX, JohnJames29, 2026-12-27): where the guest's window must not lie. The kernel places every thread's
 * thread-local page itself (svcCreateThread, a memory state of its own), somewhere at random in one region: 64 GB of a 39-bit
 * address space, the 2 GB at the bottom of a 36-bit one. No svcGetInfo names that region, so libnx's search does not know it.
 * The process's threads all have their pages there, so the main thread's says where it is: less than its size away on each side.
 * Tested by tools/tests/window_tls_rule_test.cpp.
 */
#pragma once

#include <cstdint>

namespace rex::gm {

struct TlsSpan {
    uint64_t lo = 0, hi = 0;  /* [lo, hi); hi == lo: nothing to keep out of */
};

/* aslr_start, aslr_size: InfoType_AslrRegion*; tls: any thread's thread-local address. */
constexpr TlsSpan TlsSpanToAvoid(uint64_t aslr_start, uint64_t aslr_size, uint64_t tls) {
    constexpr uint64_t kGb = uint64_t(1) << 30;
    if (aslr_size == 0 || aslr_start + aslr_size < aslr_start || tls == 0) return {};
    const uint64_t region = aslr_size > 64 * kGb ? 64 * kGb : 2 * kGb;
    const uint64_t end = aslr_start + aslr_size;
    const uint64_t below = tls > region ? tls - region : 0;
    const uint64_t lo = (below > aslr_start ? below : aslr_start) & ~uint64_t(0xFFF);
    const uint64_t above = tls + region < end ? tls + region : end;
    const uint64_t hi = (above + 0xFFF) & ~uint64_t(0xFFF);
    return hi > lo ? TlsSpan{lo, hi} : TlsSpan{};
}

}  // namespace rex::gm
