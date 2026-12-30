/* See guest_memory_switch.h for the design and the reason behind each decision. */

#if defined(__SWITCH__)

#include "guest_memory_switch.h"
#include "lazy_ranges.h"  // port 993
#include "page_runs.h"    // port 1488
#include "window_tls_rule.h"  // port 1300

#include <malloc.h>
#include <stdio.h>
#include <string.h>
#include <switch.h>

#include <algorithm>
#include <memory>  // ssasr-nx (2026-11-27): the TLB test's heap line
#include <atomic>
#include <mutex>
#include <vector>

namespace {

constexpr size_t kPageSize  = 0x1000;
/*
 * Large chunks are requested 2 MB aligned, so the kernel can use block descriptors instead of a
 * page table.
 */
constexpr size_t kBlockSize = 0x200000;

/* kameo-nx (2026-11-05): banjo_window_blocks, see RexGmInit. */
bool g_window_blocks = true;

/*
 * Port 1300 (PES18-NX, JohnJames29, 2026-12-27): the window is kept out of the region the kernel puts the threads' local pages
 * in (window_tls_rule.h). libnx's search looks at what is mapped at that moment, and its reservations bind libnx alone; the
 * window is empty then and its chunks come in lazily, so a later thread's page could land inside it. The guest then read and
 * wrote that thread's local storage and IPC buffer at one of its addresses without a fault, and the chunk's map there failed
 * with 0xD401 (PES18-NX: a frozen console, once in some starts). With this key off: anywhere, as before.
 */
bool g_avoid_tls = true;
rex::gm::TlsSpan g_tls_span;
uint64_t g_tls_at = 0;
int g_tls_state = 0;  /* 0 not tried, 1 outside the span, 2 no room outside it */

/* port 56 (mk9-nx 1.0.5): waits of 100 ms for the kernel's memory blocks (RexGmCommit), for RexGmFallbacks. */
std::atomic<uint64_t> g_block_retries{0};

/*
 * Port 990 (Enslaved-NX, BlackDes1, and clos2-nx, jetstrike94; 2026-12-26): a page that a view lacks, counted as mapped.
 *
 * Port 56's page-by-page fallback took every page whose map failed for "already mapped" and noted the chunk as in the
 * view. When the kernel had refused the page for another reason (0xCE01: out of its memory blocks; 0xD401 also means that
 * the page behind it is in use, by an IPC call or a device map), it was missing and stayed missing: RexGmFaultIn answered
 * "already there", the SDK's handler "accessible, make the access again", and the access faulted for ever without a sleep.
 * On a sound thread above the system's own that froze the whole console (Enslaved-NX: once in 11 starts); on the main
 * thread it was a black start with 148,000 faults a second that took the console down (clos2-nx).
 *
 * The rule now: only the kernel says that a page is there (KernelHasPage). A chunk noted as in a view may have holes;
 * the first access to a hole maps that one page (HealHole). Out of kernel blocks: waited for as RexGmCommit does, but
 * outside the lock. Refused for another reason: the exception handler makes the access through the shadow, which is
 * always there, so the game goes on, exactly (exception_handler_switch.cpp, ServeRefusedFault). A page that is there and
 * faults again and again all the same is served the same way. What neither can serve ends with a report after 5 s, never
 * in an endless loop. A normal run takes none of this: one more kernel call only where a map had failed.
 *
 * false (switch_gm_heal_holes): as before the port.
 */
bool g_heal_holes = true;
/* switch_gm_test_holes, a test: every Nth chunk brought into a view loses every 16th page again. 0: off. */
uint32_t g_test_holes = 0;

/* Port 1488's key (switch_gm_protect_runs): a run of pages gets its new permission in one kernel call. false: a call a page. */
bool g_protect_runs = true;
constexpr Result kOutOfBlocks = REX_GM_ERR_OUT_OF_BLOCKS;
constexpr int kBlockWaits = 50;                    /* of 100 ms, for one access or one RexGmProtect */
constexpr uint32_t kStuckFaults = 64;              /* faults in a row on a page that is there */
constexpr uint64_t kStuckGapNs = 2000000ull;       /* a longer pause between two of them starts the count again */
constexpr uint64_t kRefusedLimitNs = 5000000000ull; /* RexGmRefusedWait */
constexpr uint64_t kRefusedGapNs = 100000000ull;
std::atomic<uint64_t> g_holes_healed{0}, g_holes_refused{0}, g_holes_left{0}, g_stuck_pages{0};

constexpr size_t AlignDown(size_t v, size_t a) { return v & ~(a - 1); }
constexpr size_t AlignUp(size_t v, size_t a) { return (v + a - 1) & ~(a - 1); }

/* A committed chunk: heap backing, its code alias (the shadow), and the span of the mapping it covers. */
struct Chunk {
    size_t offset;      /* offset in the mapping */
    size_t length;
    void*  backing;     /* from the heap. Inaccessible after mapping it as code */
    void*  shadow;      /* the codeAlias: always RW, a back door */
    /*
     * Port 1488: the views (a bit each) it is mapped into; a std::set of (view, chunk) pairs before. A chunk is not mapped
     * into all five views when it is committed: it enters each view the first time it is accessed there. The real ceiling
     * on Horizon is the process limit on mappable memory, and mapping too much exhausts it.
     */
    uint64_t in_views;

    bool InView(size_t view_index) const { return in_views >> view_index & 1; }
};
constexpr size_t kMaxViews = 64;  /* bits of in_views; the guest's memory map has ten or so */

/* A view: a span of the window that mirrors the mapping from `offset`. */
struct View {
    uint8_t* base;
    size_t   offset;
    size_t   length;
};

/* A span already mapped in this operation, so it can be undone if another fails. */
struct Span {
    size_t   win_off;
    uint8_t* src;
    size_t   len;
};

/*
 * The window size, without the lock
 *
 * InGuestWindow() is called on every fault (tens of thousands per second in a race) and only needs
 * to know whether the address falls inside the window. Reading it from State meant taking the global
 * lock, the same one the mappings use, and in the profile the thread that faulted most spent 22.8%
 * of its time in svcArbitrateLock because of this.
 *
 * base and size are set once in RexGmInit and only change again in RexGmShutdown, so an atomic copy
 * is enough and cannot get out of sync.
 */
std::atomic<size_t> g_size_fast{0};

/*
 * The base goes in its own atomic and is published after the size. That way, if a thread sees the
 * base, the size is already set: the other way round (as it used to be) the window could be seen
 * half-initialized, with a valid base and size 0, and then InGuestWindow said no and a legitimate
 * guest fault ended in a fatal stop.
 */
std::atomic<uint8_t*> g_base_fast{nullptr};

struct State {
    /*
     * Exclusive lock, and it cannot be replaced by a reader/writer one.
     *
     * shared_mutex was tried and it hung the game. The idea was sound on paper: the three calls of
     * the fault path only read, so they could run concurrently. But the performance profiler suspends
     * threads to sample them (svcSetThreadActivity in switch_perf.cpp) and then takes this same lock
     * to read the memory counters.
     *
     * With shared_mutex that is fatal: libstdc++ gives writers preference, so if a thread holding the
     * shared lock is suspended, the first writer to arrive queues up, and all following readers queue
     * behind it. The whole process stops. It hung exactly like that in a test: all 17 threads idle and
     * the profiler unable to write a single report.
     *
     * What did pay off from that attempt is in exception_handler_switch.cpp: asking once per fault
     * instead of five times. That reduces lock traffic without changing how it blocks.
     */
    std::mutex mutex;
    uint8_t* base = nullptr;
    size_t   size = 0;
    VirtmemReservation* reservation = nullptr;

    View   views[kMaxViews]{};
    size_t view_count = 0;
    /* sorted by offset: allows finding the one that covers an offset (port 1488: side by side, a std::map before) */
    std::vector<Chunk> chunks;
    /*
     * Logical permissions per page of the window, keyed by offset from base.
     * Only pages that are not REX_GM_WRITE are stored; REX_GM_WRITE is the common
     * case, so the table stays small. A page with an entry here is unmapped from
     * the window, whether it is committed or not.
     * Port 1488: runs of pages with one permission; a std::map with an entry a page before.
     */
    rex::memory::PageRuns protection;
    /*
     * Port 993 (Transformers3DOTM-NX, mzy1996, 2026-12-26; switch_lazy_commit_min_mb, 0 = never): committed for the guest,
     * backed at the first touch. That game commits 880 MB of its 64 KB heap in one call and uses part of it; backed whole,
     * the process has no memory left and the game does not start. Whole kBlockSize granules, as the chunks are.
     */
    rex::memory::LazyRanges lazy;

    size_t   committed = 0;
    /* sasrt-nx (2026-11-09 night, RexGmDecommitFigures): bytes decommits asked for, and those they freed. */
    size_t   decommit_asked = 0, decommit_freed = 0;
    size_t   mapped = 0;
    uint32_t last_result = 0;
};

/*
 * Port 1488: made by the compiler, so that no call has to ask whether it is there yet; and never taken apart, as a thread may still fault
 * while the process ends.
 */
union StateStorage {
    State s;
    constexpr StateStorage() : s() {}
    ~StateStorage() {}
};
constinit StateStorage g_state;

State& S() { return g_state.s; }

// banjo-nx (2026-10-17): hbloader passes the process handle; an emulator (Ryujinx) runs NROs without a loader, so
// there is none, and the current-process pseudo-handle stands in for it.
/*
 * Port 832 (pes13-nx, f44d36ae, 2026-12-10, GPL-3.0): without a loader the pseudo-handle is not enough on every emulator.
 * Eden (like the real kernel, which resolves svcMapProcessMemory's handle without pseudo-handles) answered 0xE401 to
 * every view map ("[gm diag] ... last result 0xE401, mapped 0 KB"), and the game wrote into an unmapped window. A real
 * handle to this process comes from copying the pseudo-handle over IPC to ourselves: the kernel turns a copied
 * pseudo-handle into a real one. Done once, from RexGmInit, before virtmemLock (threadCreate takes it too).
 *
 * REX_GM_SELF_HANDLE (0 by default: the build option for an emulator that needs it; Ryujinx runs with the pseudo-handle
 * as before). Only without a loader (envGetOwnProcessHandle() is INVALID_HANDLE); any failure keeps the pseudo-handle.
 * The helper thread waits at most kSelfHandleWaitNs and the client session is closed before it is waited for, so a
 * kernel that does not support the IPC can neither hang the start nor leak a thread.
 */
#ifndef REX_GM_SELF_HANDLE
#define REX_GM_SELF_HANDLE 0
#endif
Handle g_self_handle = INVALID_HANDLE;
uint32_t g_self_handle_rc = 0xFFFFFFFFu;  /* not tried */

#if REX_GM_SELF_HANDLE
constexpr u64 kSelfHandleWaitNs = 2000000000ull;

struct SelfHandleServer {
    Handle server;
    Handle got;
    Result rc;
};

void SelfHandleServerMain(void* arg) {
    auto* ctx = static_cast<SelfHandleServer*>(arg);
    s32 idx = 0;
    ctx->rc = svcReplyAndReceive(&idx, &ctx->server, 1, INVALID_HANDLE, kSelfHandleWaitNs);
    if (R_FAILED(ctx->rc)) return;
    const HipcParsedRequest req = hipcParseRequest(armGetTls());
    if (req.meta.num_copy_handles == 1) ctx->got = req.data.copy_handles[0];
    hipcMakeRequestInline(armGetTls(), .type = 0);
    svcReplyAndReceive(&idx, &ctx->server, 0, ctx->server, 0);  /* the reply; its timeout result is expected */
}

void InitSelfHandle() {
    if (g_self_handle_rc != 0xFFFFFFFFu) return;
    if (envGetOwnProcessHandle() != INVALID_HANDLE) { g_self_handle_rc = 0; return; }
    Handle server = INVALID_HANDLE, client = INVALID_HANDLE;
    Result rc = svcCreateSession(&server, &client, false, 0);
    if (R_FAILED(rc)) { g_self_handle_rc = rc; return; }
    SelfHandleServer ctx{server, INVALID_HANDLE, 0};
    Thread t;
    rc = threadCreate(&t, SelfHandleServerMain, &ctx, nullptr, 0x4000, 0x2C, -2);
    if (R_SUCCEEDED(rc)) {
        rc = threadStart(&t);
        if (R_SUCCEEDED(rc)) {
            HipcRequest req = hipcMakeRequestInline(armGetTls(), .type = 4, .num_copy_handles = 1);
            req.copy_handles[0] = CUR_PROCESS_HANDLE;
            rc = svcSendSyncRequest(client);
        }
        svcCloseHandle(client);  /* also when the send failed: the server's wait ends (session closed) */
        client = INVALID_HANDLE;
        threadWaitForExit(&t);
        threadClose(&t);
    }
    if (client != INVALID_HANDLE) svcCloseHandle(client);
    svcCloseHandle(server);
    if (R_SUCCEEDED(rc) && R_FAILED(ctx.rc)) rc = ctx.rc;
    if (R_SUCCEEDED(rc) && ctx.got == INVALID_HANDLE) rc = REX_GM_ERR_NOMEM;  /* no handle came: any non-zero */
    if (R_SUCCEEDED(rc)) g_self_handle = ctx.got;
    g_self_handle_rc = R_SUCCEEDED(rc) ? 0 : rc;
}
#else
void InitSelfHandle() {}
#endif

Handle Proc() {
  const Handle h = envGetOwnProcessHandle();
  if (h != INVALID_HANDLE) return h;
  return g_self_handle != INVALID_HANDLE ? g_self_handle : CUR_PROCESS_HANDLE;
}

/*
 * banjo-nx (2026-10-17): without a loader (the same test) the views are mapped when a chunk is committed, not on the
 * first access: an emulator (Ryujinx) does not deliver data aborts to the homebrew's exception handler, so the fault
 * that RexGmFaultIn answers on a console ends the process there. A console always has the loader's handle and keeps
 * the lazy views (the process limit on mappable memory, see RexGmCommit).
 */
bool EagerViews() { return envGetOwnProcessHandle() == INVALID_HANDLE; }

bool Intersect(size_t a, size_t al, size_t b, size_t bl, size_t* lo, size_t* hi) {
    const size_t l = a > b ? a : b;
    const size_t ea = a + al, eb = b + bl;
    const size_t h = ea < eb ? ea : eb;
    if (l >= h) return false;
    *lo = l;
    *hi = h;
    return true;
}

/* The first chunk that begins behind an offset of the mapping. */
size_t ChunkBehind(const State& s, size_t offset) {
    return static_cast<size_t>(std::upper_bound(s.chunks.begin(), s.chunks.end(), offset,
                                                [](size_t at, const Chunk& c) { return at < c.offset; }) -
                               s.chunks.begin());
}

/* Finds the chunk that contains an offset of the mapping. (Port 1488: the pointer is good until a chunk is added or freed.) */
Chunk* ChunkAt(State& s, size_t offset) {
    const size_t behind = ChunkBehind(s, offset);
    if (!behind) return nullptr;
    Chunk& c = s.chunks[behind - 1];
    return offset < c.offset + c.length ? &c : nullptr;
}

/* The view that contains a window address. */
const View* ViewFor(const State& s, uint64_t addr) {
    for (const View* v = s.views; v != s.views + s.view_count; ++v)
        if (addr - reinterpret_cast<uint64_t>(v->base) < v->length) return v;
    return nullptr;
}

/* The logical permission of a page; *stop: where another one begins (port 1488). */
RexGmAccess AccessOf(const State& s, size_t page_off, size_t* stop = nullptr) {
    const auto* const run = s.protection.From(page_off);
    if (run == s.protection.end() || run->begin > page_off) {
        if (stop) *stop = run == s.protection.end() ? ~size_t(0) : run->begin;
        return REX_GM_WRITE;
    }
    if (stop) *stop = run->end();
    return static_cast<RexGmAccess>(run->value());
}

/* Port 993: the smallest commit that is backed at the first touch, in bytes; 0: every commit is backed at once. */
size_t g_lazy_commit_min = 0;
constexpr size_t kLazyChunk = 0x400000;  /* as the first touch of physical memory (exception_handler_switch.cpp) */
constexpr size_t kPhysicalOffset = 0x100000000ull;

bool CommitLocked(State& s, size_t begin, size_t end);

/* Port 993: is this offset committed and not backed yet? Then its 4 MB are backed now (zero-filled, as every new chunk). */
Chunk* BackLazyAt(State& s, size_t offset) {
    size_t lo = 0, hi = 0;
    if (s.lazy.empty() || !s.lazy.At(offset, &lo, &hi)) return nullptr;
    lo = std::max(lo, AlignDown(offset, kLazyChunk));
    hi = std::min(hi, AlignDown(offset, kLazyChunk) + kLazyChunk);
    if (!CommitLocked(s, lo, hi)) return nullptr;
    s.lazy.Remove(lo, hi);
    return ChunkAt(s, offset);
}

/* Is there committed backing behind this window address? (Port 993: or will there be at its first touch.) */
bool IsCommittedWindowAddress(State& s, uint64_t addr) {
    const View* v = ViewFor(s, addr);
    if (!v) return false;
    const size_t off = v->offset + static_cast<size_t>(addr - reinterpret_cast<uint64_t>(v->base));
    if (ChunkAt(s, off) != nullptr) return true;
    size_t lo, hi;
    return !s.lazy.empty() && s.lazy.At(off, &lo, &hi);
}

/* Port 990: does the kernel have a page at this window address? A query that fails says nothing: yes, as before. */
bool KernelHasPage(const uint8_t* page) {
    MemoryInfo info{};
    u32 page_info = 0;
    if (R_FAILED(svcQueryMemory(&info, &page_info, reinterpret_cast<u64>(page)))) return true;
    return (info.type & 0xFF) != MemType_Unmapped;
}

/*
 * Unmaps [win_off, win_off+len) from the window, skipping pages with logical
 * protection, which are already unmapped. `src` is the shadow address that
 * corresponds to win_off.
 *
 * Walk: `run` is the first run of protected pages that ends behind cur (port 1488); what lies before it is free.
 */
/*
 * Read-only page: try it, and if it is refused, go back to unmapping
 *
 * Why. Watching writes by unmapping the page has an expensive side effect: the
 * guest cannot read from it either, and every read is an exception. Measured in
 * a race: 108,000 emulated reads per second at about 9 us each, which is
 * practically the whole core of the main thread.
 *
 * With the page read-only, watching works the same (the write faults and the
 * handler services it) but reads are free.
 *
 * Why it is not a given. svcSetProcessMemoryPermission only accepts memory whose
 * state allows permission changes. The shadow is mapped with
 * svcMapProcessCodeMemory, which does allow it (it is already used there, with
 * Perm_Rw). The views are mapped with svcMapProcessMemory, and whether Horizon
 * allows it there too is not documented anywhere.
 *
 * So it is tried once. The first page that needs watching is tried with
 * permissions; if the kernel refuses, that is recorded and from then on pages
 * are unmapped as before. Nothing is left half done: if the call fails, it has
 * not changed anything.
 */
enum class ReadOnly { kNoTry, kSi, kNo };
ReadOnly g_read_only = ReadOnly::kNoTry;

/* Returns true if the page was protected through permissions. */
bool ProtectWithPermissions(uint8_t* page, bool read_only) {
    if (g_read_only == ReadOnly::kNo) return false;

    const Result rc = svcSetProcessMemoryPermission(
        Proc(), reinterpret_cast<u64>(page), kPageSize, read_only ? Perm_R : Perm_Rw);
    if (R_FAILED(rc)) {
        if (g_read_only == ReadOnly::kNoTry) {
            g_read_only = ReadOnly::kNo;  // do not try again
        }
        return false;
    }
    g_read_only = ReadOnly::kSi;
    return true;
}
/*
 * mk9-nx (2026-10-25; port 56): one unmap call for the range; if it fails (one page of it not mapped as the call
 * expects), the pages go one by one so the rest are not left mapped. A page left behind made a later chunk's map at
 * that place fail (0xD401), the suspected start of mk9-nx's rare boot hang. Counted for RexGmFallbacks.
 */
std::atomic<uint64_t> g_unmap_page_fallbacks{0}, g_unmap_page_failures{0};

void UnmapRangeOrPages(State& s, size_t win_off, uint8_t* src, size_t len) {
    if (R_SUCCEEDED(svcUnmapProcessMemory(s.base + win_off, Proc(), reinterpret_cast<u64>(src), len))) {
        s.mapped -= len;
        return;
    }
    g_unmap_page_fallbacks.fetch_add(1, std::memory_order_relaxed);
    for (size_t p = 0; p < len; p += kPageSize) {
        if (R_SUCCEEDED(svcUnmapProcessMemory(s.base + win_off + p, Proc(), reinterpret_cast<u64>(src + p), kPageSize)))
            s.mapped -= kPageSize;
        else
            g_unmap_page_failures.fetch_add(1, std::memory_order_relaxed);
    }
}

void UnmapWindowRange(State& s, size_t win_off, uint8_t* src, size_t len) {
    if (g_read_only == ReadOnly::kSi) {
        /* No holes here: everything was mapped, watched or not. */
        UnmapRangeOrPages(s, win_off, src, len);
        return;
    }
    const size_t end = win_off + len;
    size_t cur = win_off;
    for (const auto* run = s.protection.From(cur); cur < end; ++run) {
        const bool more = run != s.protection.end() && run->begin < end;
        const size_t stop = more ? run->begin : end;
        if (cur < stop) UnmapRangeOrPages(s, cur, src + (cur - win_off), stop - cur);  /* port 56 */
        if (!more) break;
        cur = run->end();
    }
}

/*
 * When watched pages are read-only instead of unmapped, the whole range is mapped
 * at once and the watched pages then get their permission lowered. Simpler and
 * faster than skipping them.
 */
bool MapWindowRangeReadOnly(State& s, size_t win_off, uint8_t* src, size_t len) {
    const Result rc =
        svcMapProcessMemory(s.base + win_off, Proc(), reinterpret_cast<u64>(src), len);
    if (R_FAILED(rc)) {
        s.last_result = rc;
        return false;
    }
    s.mapped += len;
    for (const auto* run = s.protection.From(win_off); run != s.protection.end() && run->begin < win_off + len; ++run) {
        for (size_t p = std::max(run->begin, win_off); p < std::min(run->end(), win_off + len); p += kPageSize)
            ProtectWithPermissions(s.base + p, true);
    }
    return true;
}

/*
 * Maps [win_off, win_off+len) honoring the logical protection. If a call fails,
 * it undoes what this call had mapped and returns false: it never leaves a range
 * half mapped.
 */
bool MapWindowRange(State& s, size_t win_off, uint8_t* src, size_t len) {
    if (g_read_only == ReadOnly::kSi) {
        return MapWindowRangeReadOnly(s, win_off, src, len);
    }
    const size_t end = win_off + len;
    size_t cur = win_off;
    for (const auto* run = s.protection.From(cur); cur < end; ++run) {
        const bool more = run != s.protection.end() && run->begin < end;
        const size_t stop = more ? run->begin : end;
        const Result rc = cur >= stop ? 0 : svcMapProcessMemory(s.base + cur, Proc(),
                                              reinterpret_cast<u64>(src + (cur - win_off)),
                                              stop - cur);
        if (R_FAILED(rc)) {
            s.last_result = rc;
            /*
             * The unmap walks the same way as this loop, so it removes exactly what was
             * mapped, no more and no less.
             */
            UnmapWindowRange(s, win_off, src, cur - win_off);
            return false;
        }
        if (cur < stop) s.mapped += stop - cur;
        if (!more) break;
        cur = run->end();
    }
    return true;
}

/*
 * Maps the range [offset, offset+length) of a chunk into every view that covers
 * it. This is where the 360 mirrors come from.
 *
 * All or nothing: if it fails in one view, it undoes the previous ones. The
 * alternative (leaving a view unmapped and carrying on) would make every access
 * to it be emulated one by one by the exception handler: it would work, but at a
 * fraction of the speed and without any warning. That is exactly the bug the
 * first version had.
 */
bool ViewIndexFor(const State& s, uint64_t addr, size_t* out) {
    const View* const v = ViewFor(s, addr);
    if (v) *out = static_cast<size_t>(v - s.views);
    return v != nullptr;
}

/* Maps a chunk into one view: the view of the faulting access. */
bool MapChunkIntoView(State& s, size_t view_index, Chunk& c) {
    const View& v = s.views[view_index];
    size_t lo, hi;
    if (!Intersect(c.offset, c.length, v.offset, v.length, &lo, &hi)) return false;
    const size_t win_off = static_cast<size_t>(v.base - s.base) + (lo - v.offset);
    uint8_t* src = static_cast<uint8_t*>(c.shadow) + (lo - c.offset);
    if (!MapWindowRange(s, win_off, src, hi - lo)) return false;
    c.in_views |= uint64_t(1) << view_index;
    if (g_test_holes && !EagerViews()) {  /* port 990 (Enslaved-NX's test): holes made on purpose, for HealHole */
        static uint32_t chunks = 0;
        if (++chunks % g_test_holes == 0) {
            for (size_t p = 0; p < hi - lo; p += 16 * kPageSize) {
                if (s.protection.Has(win_off + p)) continue;
                if (R_SUCCEEDED(svcUnmapProcessMemory(s.base + win_off + p, Proc(), reinterpret_cast<u64>(src + p), kPageSize)))
                    s.mapped -= kPageSize;
            }
        }
    }
    return true;
}

/*
 * mk9-nx (2026-10-25; port 56): its rare boot hang (1 boot in ~25). A chunk's map into a view failed with 0xD401
 * (InvalidCurrentMemory: part of the destination already mapped), so FaultIn answered no and the handler emulated the
 * access through the shadow; every following access to the chunk faulted again (1,200 failed maps a second, the game
 * frozen at boot). Here the chunk goes in page by page, the pages already mapped skipped, and is then counted as in the
 * view. Protected pages as MapWindowRange treats them: skipped (unmapped on purpose), or, where watched pages are
 * read-only (g_read_only kSi), mapped and made read-only. Counted, with the first failure, for RexGmFallbacks.
 *
 * Port 990: "already mapped" is asked of the kernel. A page that is not there is a hole: the chunk is noted as in the view
 * all the same (so that RexGmProtect watches its pages) and the hole is mapped at its first access (HealHole). Out of
 * kernel blocks, the rest of the pages are left as holes too: each further call would only fail.
 */
std::atomic<uint64_t> g_pagewise_runs{0};
std::atomic<uint32_t> g_pagewise_first_rc{0};

bool MapChunkIntoViewPagewise(State& s, size_t view_index, Chunk& c) {
    const View& v = s.views[view_index];
    size_t lo, hi;
    if (!Intersect(c.offset, c.length, v.offset, v.length, &lo, &hi)) return false;
    const size_t win_off = static_cast<size_t>(v.base - s.base) + (lo - v.offset);
    uint8_t* src = static_cast<uint8_t*>(c.shadow) + (lo - c.offset);
    uint32_t expected = 0;
    g_pagewise_first_rc.compare_exchange_strong(expected, s.last_result ? s.last_result : 1u);
    size_t mapped = 0, skipped = 0;
    for (size_t p = 0; p < hi - lo; p += kPageSize) {
        const bool protected_page = s.protection.Has(win_off + p);
        if (protected_page && g_read_only != ReadOnly::kSi) {
            /* Port 990: a watched page the failed map left behind (its undo was refused too) would not fault. */
            if (g_heal_holes && KernelHasPage(s.base + win_off + p) &&
                R_SUCCEEDED(svcUnmapProcessMemory(s.base + win_off + p, Proc(), reinterpret_cast<u64>(src + p), kPageSize)))
                s.mapped -= std::min(s.mapped, kPageSize);
            continue;
        }
        const Result rc = svcMapProcessMemory(s.base + win_off + p, Proc(), reinterpret_cast<u64>(src + p), kPageSize);
        if (R_SUCCEEDED(rc)) {
            s.mapped += kPageSize;
            mapped++;
            if (protected_page) ProtectWithPermissions(s.base + win_off + p, true);
        } else {
            skipped++;  /* already mapped (the overlap), or a hole (port 990) */
            if (g_heal_holes && !KernelHasPage(s.base + win_off + p)) {
                g_holes_left.fetch_add(1, std::memory_order_relaxed);
                if (rc == kOutOfBlocks) break;
            }
        }
    }
    g_pagewise_runs.fetch_add(1, std::memory_order_relaxed);
    c.in_views |= uint64_t(1) << view_index;
    return mapped > 0 || skipped > 0;
}

/* Port 990: what a thread's faults on one page have come to. Under the state's lock; a thread not in the table takes the
 * place of the one quiet for longest. */
struct FaultNote {
    const void* thread = nullptr;
    size_t page = 0;
    uint32_t in_a_row = 0;                      /* faults on a page that is there */
    uint64_t last_ns = 0;
    size_t refused_page = 0;
    uint64_t refused_since_ns = 0, refused_last_ns = 0;  /* RexGmRefusedWait */
};
FaultNote g_fault_notes[16];

FaultNote& FaultNoteOfThisThread() {
    const void* const me = armGetTls();
    FaultNote* quiet = &g_fault_notes[0];
    for (FaultNote& n : g_fault_notes) {
        if (n.thread == me) return n;
        if (std::max(n.last_ns, n.refused_last_ns) < std::max(quiet->last_ns, quiet->refused_last_ns)) quiet = &n;
    }
    *quiet = FaultNote{};
    quiet->thread = me;
    return *quiet;
}

uint64_t NowNs() { return armTicksToNs(armGetSystemTick()); }

/* Port 990: what one look at a fault came to. */
enum class FaultStep {
    kOther,          /* nothing to map for it: the handler's next steps (as RexGmFaultIn's false always meant) */
    kRetry,          /* mapped: make the access again */
    kWaitForBlocks,  /* the kernel is out of memory blocks: a moment later, without the lock */
    kRefused,        /* the page belongs there and cannot be had */
};

/*
 * Port 990: a fault on a page of a chunk that is noted as in the view, and not protected. The kernel does not have it: a
 * hole, mapped now from the chunk's shadow. The kernel has it: another thread has just brought it in (the next steps make
 * the access again, as before), unless this thread has faulted on it kStuckFaults times running.
 */
FaultStep HealHole(State& s, size_t win_page, const Chunk& c, size_t off_page, uint32_t* failure) {
    uint8_t* const page = s.base + win_page;
    if (KernelHasPage(page)) {
        FaultNote& n = FaultNoteOfThisThread();
        const uint64_t now = NowNs();
        n.in_a_row = n.page == win_page && now - n.last_ns < kStuckGapNs ? n.in_a_row + 1 : 1;
        n.page = win_page;
        n.last_ns = now;
        if (n.in_a_row < kStuckFaults) return FaultStep::kOther;
        if (n.in_a_row == kStuckFaults) g_stuck_pages.fetch_add(1, std::memory_order_relaxed);
        *failure = REX_GM_ERR_STUCK;
        return FaultStep::kRefused;
    }
    const Result rc = svcMapProcessMemory(
        page, Proc(), reinterpret_cast<u64>(c.shadow) + (off_page - c.offset), kPageSize);
    if (R_SUCCEEDED(rc)) {
        s.mapped += kPageSize;
        g_holes_healed.fetch_add(1, std::memory_order_relaxed);
        return FaultStep::kRetry;
    }
    s.last_result = rc;
    *failure = rc;
    if (rc == kOutOfBlocks) return FaultStep::kWaitForBlocks;
    g_holes_refused.fetch_add(1, std::memory_order_relaxed);
    return FaultStep::kRefused;
}

void UnmapChunkFromViews(State& s, Chunk& c) {
    for (size_t i = 0; i < s.view_count; i++) {
        if (!c.InView(i)) continue;  /* never entered this view */
        const View& v = s.views[i];
        size_t lo, hi;
        if (!Intersect(c.offset, c.length, v.offset, v.length, &lo, &hi)) continue;
        const size_t win_off = static_cast<size_t>(v.base - s.base) + (lo - v.offset);
        uint8_t* src = static_cast<uint8_t*>(c.shadow) + (lo - c.offset);
        UnmapWindowRange(s, win_off, src, hi - lo);
        c.in_views &= ~(uint64_t(1) << i);
    }
}

/*
 * Port 1301 (PES18-NX, JohnJames29, 2026-12-27): the kernel's answer was not looked at. While the code alias is there, the
 * heap behind it cannot be touched (free writes its list into it: a crash), and what still maps it (a view's page whose unmap
 * failed) would show the next owner's data. Such a backing is kept, not freed: lost memory, counted (RexGmKeptBackings).
 */
std::atomic<uint64_t> g_kept_backings{0}, g_kept_bytes{0};
void ReleaseChunk(const Chunk& c) {
    if (R_FAILED(svcUnmapProcessCodeMemory(Proc(), reinterpret_cast<u64>(c.shadow),
                                           reinterpret_cast<u64>(c.backing), c.length))) {
        g_kept_backings.fetch_add(1, std::memory_order_relaxed);
        g_kept_bytes.fetch_add(c.length, std::memory_order_relaxed);
        return;
    }
    free(c.backing);
}

}  // namespace

extern "C" {

[[gnu::cold]] uint8_t* RexGmInit(size_t size) {
    State& s = S();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (s.base) return s.base;
    InitSelfHandle();  /* port 832: before virtmemLock (see Proc) */

    /*
     * kameo-nx (2026-11-05, found by the Torchlight port): the second argument of virtmemFindAslr is a guard, not an
     * alignment. So the window was never on a 2 MB boundary, its 2 MB chunks never lined up with their physical
     * addresses, and the kernel used 4 KB pages for all of the game's memory. 2 MB more is asked for and the base rounded
     * up. The view at 0xE0000000 maps 0x1000 further on (xmemory.cpp), so it can never line up and stays on 4 KB pages.
     */
    virtmemLock();
    {
        const size_t extra = g_window_blocks ? kBlockSize : 0;
        VirtmemReservation* keep_out = nullptr;  /* port 1300: only while the window is looked for */
        if (g_avoid_tls) {
            u64 aslr_start = 0, aslr_size = 0;
            if (R_SUCCEEDED(svcGetInfo(&aslr_start, InfoType_AslrRegionAddress, CUR_PROCESS_HANDLE, 0)) &&
                R_SUCCEEDED(svcGetInfo(&aslr_size, InfoType_AslrRegionSize, CUR_PROCESS_HANDLE, 0))) {
                g_tls_at = reinterpret_cast<uint64_t>(armGetTls());
                g_tls_span = rex::gm::TlsSpanToAvoid(aslr_start, aslr_size, g_tls_at);
                if (g_tls_span.hi > g_tls_span.lo)
                    keep_out = virtmemAddReservation(reinterpret_cast<void*>(g_tls_span.lo), g_tls_span.hi - g_tls_span.lo);
            }
        }
        uintptr_t found = reinterpret_cast<uintptr_t>(virtmemFindAslr(size + extra, kBlockSize));
        if (keep_out) {
            virtmemRemoveReservation(keep_out);
            g_tls_state = found ? 1 : 2;
            if (!found) found = reinterpret_cast<uintptr_t>(virtmemFindAslr(size + extra, kBlockSize));
        }
        if (found) s.base = reinterpret_cast<uint8_t*>(g_window_blocks ? AlignUp(found, kBlockSize) : found);
    }
    if (s.base) s.reservation = virtmemAddReservation(s.base, size);
    virtmemUnlock();

    if (!s.base || !s.reservation) {
        s.base = nullptr;
        return nullptr;
    }
    s.size = size;
    g_size_fast.store(size, std::memory_order_release);
    g_base_fast.store(s.base, std::memory_order_release);
    return s.base;
}

[[gnu::cold]] void RexGmShutdown(void) {
    State& s = S();
    std::lock_guard<std::mutex> lock(s.mutex);

    for (Chunk& c : s.chunks) {
        UnmapChunkFromViews(s, c);
        ReleaseChunk(c);
    }
    s.chunks.clear();
    s.view_count = 0;
    s.protection.clear();
    s.lazy.clear();  /* port 993 */
    s.committed = 0;
    s.mapped = 0;

    if (s.reservation) {
        virtmemLock();
        virtmemRemoveReservation(s.reservation);
        virtmemUnlock();
        s.reservation = nullptr;
    }
    s.base = nullptr;
    s.size = 0;
    /*
     * Reverse order from startup: the base is cleared first, so nobody gets in with
     * a size that is no longer valid.
     */
    g_base_fast.store(nullptr, std::memory_order_release);
    g_size_fast.store(0, std::memory_order_release);
}

void RexGmSetAvoidTls(bool on) { g_avoid_tls = on; }

int RexGmTlsSpan(uint64_t* tls, uint64_t* lo, uint64_t* hi) {
    *tls = g_tls_at;
    *lo = g_tls_span.lo;
    *hi = g_tls_span.hi;
    return g_tls_state;
}

uint8_t* RexGmBase(void) { return g_base_fast.load(std::memory_order_acquire); }

size_t RexGmSize(void) { return g_size_fast.load(std::memory_order_acquire); }

bool RexGmWindowToOffset(uint64_t window_address, size_t* offset_out) {
    State& s = S();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (!s.base) return false;
    const View* v = ViewFor(s, window_address);
    if (!v) return false;
    if (offset_out) {
        *offset_out =
            v->offset + static_cast<size_t>(window_address - reinterpret_cast<uint64_t>(v->base));
    }
    return true;
}

size_t RexGmCommittedBytes(void) {
    State& s = S();
    std::lock_guard<std::mutex> lock(s.mutex);
    return s.committed;
}

size_t RexGmChunkCount(void) {
    State& s = S();
    std::lock_guard<std::mutex> lock(s.mutex);
    return s.chunks.size();
}

/* Port 1540 (mem_where_switch.cpp): where the index-th piece of the guest's memory is backed, by the alias the host may read; 0: no more. */
extern "C" size_t RexGmBacking(size_t index, uint64_t* address, size_t* length) {
    State& s = S();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (index >= s.chunks.size()) return 0;
    *address = reinterpret_cast<uint64_t>(s.chunks[index].shadow);
    *length = s.chunks[index].length;
    return s.chunks.size() - index;
}

size_t RexGmMappedBytes(void) {
    State& s = S();
    std::lock_guard<std::mutex> lock(s.mutex);
    return s.mapped;
}

int RexGmProtectionMode(void) {
    switch (g_read_only) {
        case ReadOnly::kSi: return 1;
        case ReadOnly::kNo: return 2;
        default: return 0;
    }
}

uint32_t RexGmSelfHandleResult(void) { return g_self_handle_rc; }

uint32_t RexGmLastResult(void) {
    State& s = S();
    std::lock_guard<std::mutex> lock(s.mutex);
    return s.last_result;
}

void RexGmFallbacks(uint64_t* block_retries, uint64_t* pagewise_maps, uint64_t* unmap_fallbacks,
                    uint64_t* unmap_page_failures, uint32_t* first_map_failure) {
    *block_retries = g_block_retries.load(std::memory_order_relaxed);
    *pagewise_maps = g_pagewise_runs.load(std::memory_order_relaxed);
    *unmap_fallbacks = g_unmap_page_fallbacks.load(std::memory_order_relaxed);
    *unmap_page_failures = g_unmap_page_failures.load(std::memory_order_relaxed);
    *first_map_failure = g_pagewise_first_rc.load(std::memory_order_relaxed);
}

uint64_t RexGmKeptBackings(uint64_t* bytes) {
    *bytes = g_kept_bytes.load(std::memory_order_relaxed);
    return g_kept_backings.load(std::memory_order_relaxed);
}

void RexGmSetHealHoles(bool on, uint32_t test_every) {
    g_heal_holes = on;
    g_test_holes = test_every;
}

void RexGmSetProtectRuns(bool on) { g_protect_runs = on; }

void RexGmHoles(uint64_t* left, uint64_t* healed, uint64_t* refused, uint64_t* stuck) {
    *left = g_holes_left.load(std::memory_order_relaxed);
    *healed = g_holes_healed.load(std::memory_order_relaxed);
    *refused = g_holes_refused.load(std::memory_order_relaxed);
    *stuck = g_stuck_pages.load(std::memory_order_relaxed);
}

[[gnu::cold]] bool RexGmAddView(uint8_t* base, size_t offset, size_t length) {
    State& s = S();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (!s.base) return false;
    if (base < s.base || static_cast<size_t>(base - s.base) + length > s.size)
        return false;  /* outside the reserved window */
    if (s.view_count == kMaxViews) {  /* port 1488 */
        s.last_result = REX_GM_ERR_NOMEM;
        return false;
    }

    const View v{base, offset, length};

    /*
     * Nothing is mapped here: what is already committed enters this view the first
     * time it is touched.
     */
    const size_t vi = s.view_count++;
    s.views[vi] = v;
    if (EagerViews()) {
        /* banjo-nx: no faults to map it later (EagerViews): every committed chunk this view covers, now. */
        for (Chunk& c : s.chunks) {
            size_t lo, hi;
            if (Intersect(c.offset, c.length, v.offset, v.length, &lo, &hi))
                MapChunkIntoView(s, vi, c);
        }
    }
    return true;
}

bool RexGmCommit(size_t offset, size_t length, RexGmAccess access) {
    /*
     * Memory is always committed accessible. Restricting permissions is the job of
     * RexGmProtect, which works on window addresses and not on mapping offsets (and
     * it has to, because the same offset can be mirrored in several windows with
     * different permissions: the 360 does exactly that).
     *
     * `access` stays in the signature because the natural caller is
     * AllocFixed(kCommit, access), and removing it would invite forgetting to apply
     * it. Pages that already had logical protection keep it.
     */
    (void)access;
    if (length == 0) return true;

    State& s = S();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (!s.base) return false;

    /*
     * Committed in whole kBlockSize granules, not just the requested pages. Guest
     * heaps with 64 KB pages grow one page at a time, and a chunk per request (each
     * a code alias plus one mapping per view that touches it) exhausts the kernel's
     * memory blocks long before the mapping limit: measured, 0xCE01 (2001-0103) on a
     * 64 KB commit with only 329 MB of backing. The extra pages are backing only;
     * guest-level commit state is still kept by the heaps in xmemory.cpp.
     */
    const size_t begin = AlignDown(offset, kBlockSize);
    const size_t end   = std::min(AlignUp(offset + length, kBlockSize), s.size);

    /*
     * Port 993: a very large commit of virtual memory is noted, and backed 4 MB at a time at the first touch. Not without
     * the fault handler (EagerViews), and not physical memory (its first touch is the handler's step 3). What is noted
     * already stays so; a smaller commit is backed at once as always.
     */
    if (g_lazy_commit_min && !EagerViews() && end <= kPhysicalOffset) {
        if (s.lazy.All(begin, end)) return true;
        if (end - begin >= g_lazy_commit_min) {
            s.lazy.Add(begin, end);  /* the chunks there are found first: ChunkAt before the ranges, everywhere */
            return true;
        }
        s.lazy.Remove(begin, end);
    }
    return CommitLocked(s, begin, end);
}

}  // extern "C"

namespace {

/* Backs [begin, end), whole granules, where there is no chunk yet (RexGmCommit's body before port 993). */
bool CommitLocked(State& s, size_t begin, size_t end) {
    size_t cur = begin;
    while (cur < end) {
        if (Chunk* existing = ChunkAt(s, cur)) {
            cur = existing->offset + existing->length;
            continue;
        }

        /* Where the gap ends: the next chunk, or the end. */
        size_t gap_end = end;
        const size_t behind = ChunkBehind(s, cur);
        if (behind < s.chunks.size() && s.chunks[behind].offset < gap_end)
            gap_end = s.chunks[behind].offset;

        const size_t sz = gap_end - cur;
        const size_t align = (sz >= kBlockSize && (cur & (kBlockSize - 1)) == 0)
                                 ? kBlockSize : kPageSize;

        void* backing = memalign(align, sz);
        if (!backing) {
            s.last_result = REX_GM_ERR_NOMEM;
            return false;
        }
        memset(backing, 0, sz);

        /*
         * mk9-nx 1.0.5 (port 56): 0xCE01 (2001-0103, out of the kernel's memory blocks) at start, with next to nothing
         * mapped, ended a game started seconds after the last one closed: the blocks are the whole console's, and a
         * process being torn down may still hold them. So a moment later, up to 5 s, before this counts as a failure.
         */
        void* shadow = nullptr;
        Result rc = 0;
        for (int attempt = 0;; ++attempt) {
            virtmemLock();
            shadow = virtmemFindCodeMemory(sz, align);
            rc = shadow ? svcMapProcessCodeMemory(Proc(), reinterpret_cast<u64>(shadow),
                                                  reinterpret_cast<u64>(backing), sz)
                        : 0;
            virtmemUnlock();
            if (!shadow || rc != kOutOfBlocks || attempt >= 50) break;
            g_block_retries.fetch_add(1, std::memory_order_relaxed);
            svcSleepThread(100000000);
        }

        if (!shadow) {
            free(backing);
            s.last_result = REX_GM_ERR_NOCODEVA;
            return false;
        }
        if (R_FAILED(rc)) {
            free(backing);
            s.last_result = rc;
            return false;
        }

        /* The code alias starts without write access; it has to be opened. */
        for (int attempt = 0;; ++attempt) {
            rc = svcSetProcessMemoryPermission(Proc(), reinterpret_cast<u64>(shadow), sz, Perm_Rw);
            if (rc != kOutOfBlocks || attempt >= 50) break;  /* port 56: the blocks, as above */
            g_block_retries.fetch_add(1, std::memory_order_relaxed);
            svcSleepThread(100000000);
        }
        if (R_FAILED(rc)) {
            ReleaseChunk(Chunk{0, sz, backing, shadow});  /* port 1301: freed only if the alias comes down */
            s.last_result = rc;
            return false;
        }

        /*
         * Not mapped into the views: each view gets it on first access
         * (RexGmFaultIn). Mapping it into all five 360 views multiplies by five the
         * use of the process limit on mappable memory.
         */
        Chunk& c = *s.chunks.insert(s.chunks.begin() + static_cast<ptrdiff_t>(behind), Chunk{cur, sz, backing, shadow, 0});
        s.committed += sz;
        if (EagerViews()) {
            /* banjo-nx: no faults to map it later (EagerViews): into every view that covers it, now. */
            for (size_t vi = 0; vi < s.view_count; vi++) {
                size_t lo, hi;
                if (Intersect(c.offset, c.length, s.views[vi].offset, s.views[vi].length, &lo, &hi))
                    MapChunkIntoView(s, vi, c);
            }
        }

        cur = gap_end;
    }
    return true;
}

/* One look at a fault, under the state's lock (RexGmFaultIn's body before port 990). `guess`: a look-ahead's load
 * (SkipSpeculativeLoad): nothing is backed for it. */
FaultStep FaultStepLocked(State& s, uint64_t window_address, bool guess, uint32_t* failure) {
    if (!s.base) return FaultStep::kOther;

    size_t vi = 0;
    if (!ViewIndexFor(s, window_address, &vi)) return FaultStep::kOther;

    /*
     * Page with logical protection: it is unmapped on purpose (write watching, MMIO,
     * read-only). Mapping the chunk would not bring it in (protected pages are
     * skipped), so answering yes would leave the fault repeating forever. The next
     * steps of the handler deal with it.
     */
    const size_t win_off =
        static_cast<size_t>(window_address - reinterpret_cast<uint64_t>(s.base));
    if (s.protection.Has(win_off)) return FaultStep::kOther;

    const size_t off = s.views[vi].offset +
                       static_cast<size_t>(window_address -
                                           reinterpret_cast<uint64_t>(s.views[vi].base));
    Chunk* c = ChunkAt(s, off);
    if (!c && !guess) {  /* port 993: committed, and this is its first touch */
        size_t lo, hi;
        if (!s.lazy.empty() && s.lazy.At(off, &lo, &hi) && !(c = BackLazyAt(s, off))) {
            *failure = s.last_result;  /* out of memory: the handler tries for 5 s, then ends with this result */
            return FaultStep::kRefused;
        }
    }
    if (!c) return FaultStep::kOther;                            /* not committed */
    if (c->InView(vi)) {                                         /* already there, or a hole (port 990) */
        return g_heal_holes ? HealHole(s, AlignDown(win_off, kPageSize), *c, AlignDown(off, kPageSize), failure)
                            : FaultStep::kOther;
    }
    const uint32_t earlier = s.last_result;
    s.last_result = 0;
    const bool mapped = MapChunkIntoView(s, vi, *c);
    const uint32_t rc = s.last_result;
    if (!rc) s.last_result = earlier;  /* RexGmLastResult: the last call that failed */
    if (mapped) return FaultStep::kRetry;
    if (g_heal_holes && rc == kOutOfBlocks) {  /* port 990: page by page would need more of them still */
        *failure = rc;
        return FaultStep::kWaitForBlocks;
    }
    return MapChunkIntoViewPagewise(s, vi, *c) ? FaultStep::kRetry : FaultStep::kOther;  /* port 56: mk9-nx's fallback */
}

}  // namespace

extern "C" {

bool RexGmFaultIn(uint64_t window_address) {
    State& s = S();
    uint32_t failure = 0;
    std::lock_guard<std::mutex> lock(s.mutex);
    return FaultStepLocked(s, window_address, true, &failure) == FaultStep::kRetry;
}

/* Port 990: see the header. The waits are made without the lock, so the other threads' faults go on meanwhile. */
RexGmFault RexGmFaultInResult(uint64_t window_address, uint32_t* failure) {
    *failure = 0;
    State& s = S();
    for (int waits = 0;; ++waits) {
        FaultStep step;
        {
            std::lock_guard<std::mutex> lock(s.mutex);
            step = FaultStepLocked(s, window_address, false, failure);
        }
        switch (step) {
            case FaultStep::kRetry: *failure = 0; return REX_GM_FAULT_RETRY;
            case FaultStep::kOther: *failure = 0; return REX_GM_FAULT_OTHER;
            case FaultStep::kRefused: return REX_GM_FAULT_REFUSED;
            case FaultStep::kWaitForBlocks: break;
        }
        if (waits >= kBlockWaits) return REX_GM_FAULT_REFUSED;
        g_block_retries.fetch_add(1, std::memory_order_relaxed);
        svcSleepThread(100000000);
    }
}

/* Port 990: see the header. */
bool RexGmRefusedWait(uint64_t window_address) {
    State& s = S();
    {
        std::lock_guard<std::mutex> lock(s.mutex);
        FaultNote& n = FaultNoteOfThisThread();
        const size_t page = AlignDown(static_cast<size_t>(window_address), kPageSize);
        const uint64_t now = NowNs();
        if (n.refused_page != page || now - n.refused_last_ns > kRefusedGapNs) n.refused_since_ns = now;
        n.refused_page = page;
        n.refused_last_ns = now;
        if (now - n.refused_since_ns > kRefusedLimitNs) return false;
    }
    svcSleepThread(200000);
    return true;
}

void RexGmDecommitFigures(size_t* committed, size_t* chunks, size_t* asked, size_t* freed) {
    State& s = S();
    std::lock_guard<std::mutex> lock(s.mutex);
    *committed = s.committed;
    *chunks = s.chunks.size();
    *asked = s.decommit_asked;
    *freed = s.decommit_freed;
}

bool RexGmDecommit(size_t offset, size_t length) {
    State& s = S();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (!s.base) return false;

    const size_t begin = AlignDown(offset, kPageSize);
    const size_t end   = AlignUp(offset + length, kPageSize);
    s.decommit_asked += end - begin;  /* sasrt-nx (2026-11-09 night) */
    s.lazy.Remove(AlignUp(begin, kBlockSize), AlignDown(end, kBlockSize));  /* port 993: whole granules, as the chunks */

    size_t kept = 0;  /* (port 1488: the chunks that stay close up in one walk) */
    for (Chunk& c : s.chunks) {
        /*
         * Only chunks entirely contained in the range are freed: splitting a chunk
         * would also mean splitting its backing, and the backing is a single heap
         * allocation. Partial chunks stay committed, which is conservative but correct.
         */
        if (c.offset >= begin && c.offset + c.length <= end) {
            UnmapChunkFromViews(s, c);
            ReleaseChunk(c);
            s.committed -= c.length;
            s.decommit_freed += c.length;  /* sasrt-nx (2026-11-09 night) */
        } else {
            s.chunks[kept++] = c;
        }
    }
    s.chunks.erase(s.chunks.begin() + static_cast<ptrdiff_t>(kept), s.chunks.end());
    return true;
}

/*
 * peggle2-nx: zero a range of the mapping through each committed chunk's always-RW alias (shadow), whatever the
 * protection of its views. memory_switch.cpp calls it when the guest decommits or releases memory: the backing
 * stays committed there (see that file's header), and the Xbox 360, like VirtualAlloc on the PC, hands out
 * zero-filled pages when the range is committed again. Without this the next commit found the old contents.
 * Chunks never committed are left alone (they are zero-filled when created).
 */
bool RexGmZero(size_t offset, size_t length) {
    State& s = S();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (!s.base || !length) return false;
    const size_t begin = offset, end = offset + length;
    for (const Chunk& c : s.chunks) {
        const size_t lo = std::max(begin, c.offset);
        const size_t hi = std::min(end, c.offset + c.length);
        if (lo < hi && c.shadow) {
            memset(static_cast<uint8_t*>(c.shadow) + (lo - c.offset), 0, hi - lo);
        }
    }
    return true;
}

bool RexGmProtect(uint8_t* address, size_t length, RexGmAccess access, RexGmAccess* out_old) {
    State& s = S();
    std::unique_lock<std::mutex> lock(s.mutex);  /* port 990: given up while it waits for the kernel's blocks */
    if (!s.base) return false;

    const uint64_t addr  = reinterpret_cast<uint64_t>(address);
    const uint64_t wbase = reinterpret_cast<uint64_t>(s.base);
    if (addr < wbase || addr + length > wbase + s.size) return false;

    const size_t begin = AlignDown(static_cast<size_t>(addr - wbase), kPageSize);
    const size_t end   = AlignUp(static_cast<size_t>(addr - wbase) + length, kPageSize);

    if (out_old) *out_old = AccessOf(s, begin);

    /*
     * banjo-nx (2026-10-17): without a loader (EagerViews: an emulator) the pages keep full access. Ryujinx delivers no
     * data abort, so a protected page ends the process at its next access instead of being watched; and its
     * svcSetProcessMemoryPermission throws on the views rather than refusing (the deko3d renderer's first emulator
     * runs). A console takes the path below.
     */
    if (EagerViews()) return true;

    const bool must_be = (access == REX_GM_WRITE);
    int block_waits = 0;  /* port 990 */

    /*
     * Fast path, and the common one: asking for full access on a range that has no
     * protected page. AllocFixed(kCommit) does it for every allocation of the game
     * heap, and without this it would walk the range page by page (131,072
     * iterations for the 512 MB of physical memory) to do nothing.
     */
    if (must_be && !s.protection.Any(begin, end)) return true;

    /*
     * Port 1488: a run of pages that one permission, one view and one chunk (or none) covers is one step and one kernel
     * call; it was a call, a look-up of each and an entry a page. Where the kernel refuses the call for the run, its pages
     * go one by one, each with the answers of port 990, as before.
     */
    size_t one_by_one_until = 0;
    for (size_t p = begin; p < end;) {
        size_t stop = 0;
        const bool was = (AccessOf(s, p, &stop) == REX_GM_WRITE);
        stop = std::min(stop, end);

        if (was != must_be) {
            /*
             * The view is looked up again where it ends: a range can cross the boundary
             * between two views with different offsets.
             */
            if (const View* v = ViewFor(s, wbase + p)) {
                const size_t in_view_at = p - static_cast<size_t>(v->base - s.base);
                const size_t off_mapping = v->offset + in_view_at;
                stop = std::min(stop, p + AlignUp(v->length - in_view_at, kPageSize));
                const size_t behind = ChunkBehind(s, off_mapping);
                Chunk* c = ChunkAt(s, off_mapping);
                if (c) stop = std::min(stop, p + (c->offset + c->length - off_mapping));
                else if (behind < s.chunks.size()) stop = std::min(stop, p + (s.chunks[behind].offset - off_mapping));
                /*
                 * If the chunk has not entered this view yet, there is nothing to map
                 * or unmap: the permission is recorded and the first access will bring
                 * the chunk in with the right permission already.
                 */
                if (c && c->InView(static_cast<size_t>(v - s.views))) {
                    const u64 src = reinterpret_cast<u64>(
                        static_cast<uint8_t*>(c->shadow) + (off_mapping - c->offset));
                    /*
                     * Permissions are tried first, which keeps the page readable. If the
                     * kernel refuses, it falls back to the usual unmap. ProtectWithPermissions
                     * remembers whether it works.
                     */
                    if (!g_protect_runs || g_read_only != ReadOnly::kNo || p < one_by_one_until) stop = p + kPageSize;
                    if (!ProtectWithPermissions(s.base + p, was)) {
                        const Result rc =
                            was ? svcUnmapProcessMemory(s.base + p, Proc(), src, stop - p)
                                   : svcMapProcessMemory(s.base + p, Proc(), src, stop - p);
                        if (R_FAILED(rc)) {
                            if (stop - p > kPageSize) {
                                one_by_one_until = stop;
                                continue;
                            }
                            s.last_result = rc;
                            if (!g_heal_holes) return false;
                            /*
                             * Port 990: what counts is what the kernel has now. A page to be mapped that it refused is a
                             * hole: its first access brings it in (HealHole), so the watch goes all the same (left in the
                             * table it kept the page faulting with nobody left to answer). A page to be unmapped that is
                             * not there is as it has to be. One that is there and stays (unmapping one page of a range
                             * needs blocks too) would be a watch that never fires: waited for, else a failure as before.
                             */
                            const bool there = KernelHasPage(s.base + p);
                            if (was && there) {
                                if (rc != kOutOfBlocks || block_waits >= kBlockWaits) return false;
                                ++block_waits;
                                g_block_retries.fetch_add(1, std::memory_order_relaxed);
                                lock.unlock();
                                svcSleepThread(100000000);
                                lock.lock();
                                if (!s.base) return false;
                                continue;  /* the same page again, from the state as it is now */
                            }
                            if (!was && !there) g_holes_left.fetch_add(1, std::memory_order_relaxed);
                        } else if (was) {
                            s.mapped -= stop - p;
                        } else {
                            s.mapped += stop - p;
                        }
                    }
                }
                /*
                 * Not committed: nothing to map, but the permission is still recorded
                 * and RexGmCommit will honor it on commit.
                 */
            } else {
                stop = p + kPageSize;
            }
        }

        if (must_be) s.protection.Clear(p, stop);
        else s.protection.Set(p, stop, access);
        p = stop;
    }
    return true;
}

/* Port 960 (renut-ultimate, 2026-12-19): is there committed backing behind this window address (outside every view:
 * no)? For the exception handler's commit-on-first-touch step (RexGmQueryProtect answers such a page as found, no
 * access). */
bool RexGmIsCommitted(uint64_t window_address) {
    State& s = S();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (!s.base) return false;
    return IsCommittedWindowAddress(s, window_address);
}

bool RexGmQueryProtect(uint8_t* address, size_t* length, RexGmAccess* out_access) {
    State& s = S();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (!s.base) return false;

    const uint64_t addr  = reinterpret_cast<uint64_t>(address);
    const uint64_t wbase = reinterpret_cast<uint64_t>(s.base);
    if (addr < wbase || addr >= wbase + s.size) return false;

    const size_t begin = AlignDown(static_cast<size_t>(addr - wbase), kPageSize);

    /*
     * An uncommitted page is reported as having no access, even if its logical
     * permission is the default one.
     *
     * This matters a lot: after a fault, the SDK's MMIO handler queries this, and if
     * it sees the page as accessible it concludes that another thread already
     * unprotected it and retries the instruction. If the page does not really exist,
     * the retry faults again... forever. A silent hang.
     */
    if (!IsCommittedWindowAddress(s, wbase + begin)) {
        if (out_access) *out_access = REX_GM_NONE;
        if (length) *length = kPageSize;
        return true;
    }

    const RexGmAccess a = AccessOf(s, begin);
    if (out_access) *out_access = a;

    /*
     * On input *length is the maximum to walk (0 = one page); on output, the size of
     * the committed range with the same permission.
     */
    size_t max = (length && *length) ? *length : kPageSize;
    if (begin + max > s.size) max = s.size - begin;

    size_t p = begin;
    const size_t cap = begin + max;
    while (p < cap && AccessOf(s, p) == a && IsCommittedWindowAddress(s, wbase + p))
        p += kPageSize;
    if (length) *length = p - begin;
    return true;
}

/* Port 993: see the header. */
void RexGmSetLazyCommit(size_t min_bytes) { g_lazy_commit_min = min_bytes; }

bool RexGmAnyLazy(size_t offset, size_t length) {
    State& s = S();
    std::lock_guard<std::mutex> lock(s.mutex);
    return s.base && !s.lazy.empty() && s.lazy.Any(offset, offset + length);
}

size_t RexGmLazyBytes(void) {
    State& s = S();
    std::lock_guard<std::mutex> lock(s.mutex);
    return s.lazy.bytes();
}

void* RexGmShadowFor(uint64_t window_address) {
    State& s = S();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (!s.base) return nullptr;

    const View* v = ViewFor(s, window_address);
    if (!v) return nullptr;

    const size_t off_mapping =
        v->offset + static_cast<size_t>(window_address - reinterpret_cast<uint64_t>(v->base));
    Chunk* c = ChunkAt(s, off_mapping);
    if (!c) c = BackLazyAt(s, off_mapping);  /* port 993 */
    if (!c) return nullptr;

    return static_cast<uint8_t*>(c->shadow) + (off_mapping - c->offset);
}

}  // extern "C"

/*
 * kameo-nx (2026-11-05): how much the TLB costs, on the console (banjo_tlb_test_s). From the Torchlight port's method: the
 * same number of cache lines in random order, first one to a page over thousands of pages, then packed into a few pages.
 * Both come mostly from the L2 cache, so the difference is the cost of finding the page. A regular order would measure
 * the prefetcher and the L2 instead. svcQueryPhysicalAddress refuses these mappings, so this is the evidence there is. An
 * emulator's numbers mean nothing here: it only shows that the test runs.
 */
extern "C" char _start;  /* the executable's first instruction; __start__ is never relocated */

namespace {

constexpr size_t kChaseLines = 2048;

/*
 * Which line of a page the i-th page uses. It has to look random: physically contiguous memory (which blocks need) indexes
 * the 2 MB, 16-way L2 by address bits 6 to 16, and the first version's (i % 64) made bits 12 to 16 follow from bits 6 to 11.
 * That put 2048 lines in 64 sets, 32 to a set: every load missed the L2, and the test measured RAM instead of the TLB
 * (+112 to +153 ns on the console, in all but the ret test and a view of 1024 lines).
 */
size_t LineOfPage(size_t i) { return static_cast<size_t>((u64(i + 1) * 0x9E3779B97F4A7C15ull) >> 58); }

/* ns per load, the best of 8 passes after a warm-up. Each load's address depends on the last load, so they can't overlap. */
[[gnu::noinline]] double ChaseNs(const uintptr_t* addrs, size_t n) {
    u64 best = ~u64(0);
    u64 dep = 0;
    for (int pass = 0; pass < 9; pass++) {
        const u64 start = armGetSystemTick();
        for (size_t i = 0; i < n; i++) {
            u64 value;
            __asm__ volatile(
                "ldr %[v], [%[a], %[d]]\n"
                "and %[d], %[v], xzr\n"
                : [v] "=&r"(value), [d] "+r"(dep)
                : [a] "r"(addrs[i])
                : "memory");
        }
        const u64 ticks = armGetSystemTick() - start;
        if (pass > 0 && ticks < best) best = ticks;
    }
    return double(armTicksToNs(best)) / double(n);
}

/* The same for instruction fetches: every address holds a ret, so a call does nothing but fetch it. */
[[gnu::noinline]] double FetchNs(const uintptr_t* addrs, size_t n) {
    u64 best = ~u64(0);
    for (int pass = 0; pass < 9; pass++) {
        const u64 start = armGetSystemTick();
        for (size_t i = 0; i < n; i++) reinterpret_cast<void (*)()>(addrs[i])();
        const u64 ticks = armGetSystemTick() - start;
        if (pass > 0 && ticks < best) best = ticks;
    }
    return double(armTicksToNs(best)) / double(n);
}

/* Port 1488: the addresses of a race, side by side in one block, and one Race for the six kinds of memory. */
struct Lines {
    size_t n = 0;
    uintptr_t at[kChaseLines];
    void Add(uintptr_t a) { at[n++] = a; }
    bool Full() const { return n >= kChaseLines; }
};
struct Lists {
    Lines scattered, grouped;
};

void Shuffle(Lines& a) {
    u64 x = 0x9E3779B97F4A7C15ull;
    for (size_t i = a.n; i > 1; i--) {
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        std::swap(a.at[i - 1], a.at[x % i]);
    }
}

void EmitPair(void (*emit)(const char*), const char* what, double scattered, double grouped, size_t ns, size_t ng) {
    char line[160];
    snprintf(line, sizeof(line), "[tlb] %s: scattered %.1f ns, grouped %.1f ns, +%.1f ns (%zu and %zu lines)", what, scattered,
             grouped, scattered - grouped, ns, ng);
    emit(line);
}

/* Shuffles both lists and times them: the ns a line, scattered and grouped. */
[[gnu::noinline]] void Race(Lists& l, double (*time)(const uintptr_t*, size_t), double* far, double* near) {
    Shuffle(l.scattered);
    Shuffle(l.grouped);
    *far = time(l.scattered.at, l.scattered.n);
    *near = time(l.grouped.at, l.grouped.n);
}

void CodeAddresses(u64 va, u64 size, bool rets, Lists& l) {
    l.scattered.n = l.grouped.n = 0;
    const size_t pages = size / kPageSize;
    const size_t stride = std::max<size_t>(1, pages / kChaseLines);
    constexpr u32 kRet = 0xD65F03C0;
    /* A line's first ret (none: nothing is added), or the line itself. */
    const auto add = [rets](Lines& to, u64 at, u64 end) {
        for (; rets && at < end && *reinterpret_cast<const u32*>(at) != kRet;) at += 4;
        if (at < end) to.Add(at);
    };
    for (size_t i = 0; i < kChaseLines && i * stride < pages; i++) {
        const u64 page = va + i * stride * kPageSize;
        add(l.scattered, page + LineOfPage(i) * 64, page + kPageSize);
    }
    const u64 middle = va + (pages / 2) * kPageSize;
    const u64 end = va + size;
    /* At most one to a line, so that they don't share a fetch. */
    for (u64 line = middle; line + 64 <= end && (!rets || line < middle + 512 * kPageSize) && !l.grouped.Full(); line += 64)
        add(l.grouped, line, line + 64);
}

void CodeRace(void (*emit)(const char*), const char* what, u64 va, u64 size, bool rets) {
    const std::unique_ptr<Lists> l(new Lists);
    CodeAddresses(va, size, rets, *l);
    double far = 0, near = 0;
    Race(*l, rets ? FetchNs : ChaseNs, &far, &near);
    EmitPair(emit, what, far, near, l->scattered.n, l->grouped.n);
}

}  // namespace

extern "C" void RexGmSetWindowBlocks(bool on) { g_window_blocks = on; }

extern "C" [[gnu::cold]] void RexGmLatencyTest(void (*emit)(const char*)) {
    State& s = S();
    char line[160];
    snprintf(line, sizeof(line), "[tlb] window at 0x%llX: %s a 2 MB boundary", (unsigned long long)RexGmBase(),
             (reinterpret_cast<uintptr_t>(RexGmBase()) & (kBlockSize - 1)) ? "NOT on" : "on");
    emit(line);

    const size_t view_count = [&] {
        std::lock_guard<std::mutex> lock(s.mutex);
        return s.view_count;
    }();
    for (size_t vi = 0; vi < view_count; vi++) {
        const std::unique_ptr<Lists> l(new Lists);
        double far = 0, near = 0;
        size_t view_start = 0;
        {
            /* The lock keeps every page of the lists mapped while they are read, so none of this can fault. */
            std::lock_guard<std::mutex> lock(s.mutex);
            if (vi >= s.view_count) break;
            const View& v = s.views[vi];
            view_start = static_cast<size_t>(v.base - s.base);
            for (const Chunk& c : s.chunks) {
                if (l->scattered.Full()) break;
                if (!c.InView(vi)) continue;
                size_t lo, hi;
                if (!Intersect(c.offset, c.length, v.offset, v.length, &lo, &hi)) continue;
                const size_t win = view_start + (lo - v.offset);
                for (size_t off = 0; off + kPageSize <= hi - lo && !l->scattered.Full(); off += kPageSize) {
                    if (s.protection.Has(win + off)) continue;
                    if (!KernelHasPage(s.base + win + off)) continue;  /* port 990: a fault here would wait for this lock */
                    const uintptr_t page = reinterpret_cast<uintptr_t>(s.base) + win + off;
                    l->scattered.Add(page + LineOfPage(l->scattered.n) * 64);
                    for (size_t k = 0; k < 64 && !l->grouped.Full(); k++) l->grouped.Add(page + k * 64);
                }
            }
            if (l->scattered.n < kChaseLines / 2) continue;  /* too little of this view is in use */
            Race(*l, ChaseNs, &far, &near);
        }
        char what[48];
        snprintf(what, sizeof(what), "game memory, view at +0x%zX", view_start);
        EmitPair(emit, what, far, near, l->scattered.n, l->grouped.n);
    }

    MemoryInfo text = {}, ro = {};
    u32 page_info = 0;
    if (R_FAILED(svcQueryMemory(&text, &page_info, reinterpret_cast<u64>(&_start)))) return;
    CodeRace(emit, "text, read", text.addr, text.size, false);
    CodeRace(emit, "text, run", text.addr, text.size, true);
    if (R_SUCCEEDED(svcQueryMemory(&ro, &page_info, text.addr + text.size)) && ro.size >= 64 * kPageSize) {
        CodeRace(emit, "read-only data", ro.addr, ro.size, false);
        // ssasr-nx (2026-11-27, loads batch L24): the data and bss after it (on blocks with ssasr_code_blocks_data).
        // The first writable region after the read-only data: the relocation part (.init_array, .data.rel.ro, .got,
        // read-only after start) can lie between them (loadsE's census race printed no line: it took that part).
        MemoryInfo rw = {};
        u64 at = ro.addr + ro.size;
        for (int k = 0; k < 3 && R_SUCCEEDED(svcQueryMemory(&rw, &page_info, at)) && rw.size &&
                        (rw.perm & Perm_Rw) != Perm_Rw;
             ++k)
            at = rw.addr + rw.size;
        if ((rw.perm & Perm_Rw) == Perm_Rw && rw.size >= 64 * kPageSize) CodeRace(emit, "data and bss", rw.addr, rw.size, false);
    }
    // ssasr-nx (2026-11-27, the 2 MB follow-up; loads batch L80: 72 % of the game thread's heap samples in one 2.2 MB
    // region, the guest register context and the hot host structures): the host heap's own mapping, from the region
    // a fresh allocation lands in. 2048 pages over a 64 MB window around it: on 4 KB pages that is a TLB miss a
    // load, on 2 MB blocks 32 blocks (no miss). Only loads; the heap is committed whole (svcSetHeapSize).
    {
        const std::unique_ptr<u8[]> probe(new u8[64]);
        MemoryInfo heap = {};
        if (R_SUCCEEDED(svcQueryMemory(&heap, &page_info, reinterpret_cast<u64>(probe.get()))) &&
            (heap.perm & Perm_Rw) == Perm_Rw && heap.size >= 64 * kPageSize) {
            constexpr u64 kWindow = 64ull << 20;
            const u64 at = reinterpret_cast<u64>(probe.get());
            u64 lo = heap.addr, size = heap.size;
            if (size > kWindow) {
                lo = std::max<u64>(heap.addr, (at - std::min<u64>(at - heap.addr, kWindow / 2)) & ~u64(kPageSize - 1));
                size = std::min<u64>(kWindow, heap.addr + heap.size - lo);
            }
            char what[96];
            snprintf(what, sizeof(what), "host heap (type %u, %llu MB region, %llu MB of it)", unsigned(heap.type),
                     static_cast<unsigned long long>(heap.size >> 20), static_cast<unsigned long long>(size >> 20));
            CodeRace(emit, what, lo, size, false);
        }
    }
}

#endif /* __SWITCH__ */
