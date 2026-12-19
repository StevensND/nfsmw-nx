/*
 * Guest memory on Horizon: reservation, commit, aliases and protection.
 *
 * This is the core of the port. Everything here was measured on the console, not
 * assumed; see docs/platform-notes.md.
 *
 * The problem
 *
 * ReXGlue inherits from Xenia a memory map with three requirements:
 *   1. a contiguous reservation of 0x120000000 (4.5 GB) of virtual space
 *   2. aliases: several guest virtual windows pointing to the same
 *      physical memory (0xA0000000, 0xC0000000 and 0xE0000000 are mirrors)
 *   3. page faults to emulate MMIO and to watch writes
 *
 * And Horizon imposes three restrictions that clash head-on:
 *   1. there is no sparse memory: you cannot reserve 4.5 GB and then commit
 *      page by page. There is only 3.2 GB of RAM
 *   2. page permissions cannot be changed on what is mapped in the window:
 *      it is left in the ProcessMem state, which lacks PermChangeAllowed
 *   3. the exception handler cannot make system calls
 *
 * The design
 *
 * - The window is virtual space reserved with virtmemAddReservation. Empty.
 * - Memory is committed in chunks, and each chunk carries its shadow alias: the
 *   codeAlias that is needed anyway in order to map (see the dance below). That
 *   alias is always accessible, at a private address.
 * - A chunk committed at a mapping offset is mapped into every view that covers
 *   that offset, each view on its first access (RexGmFaultIn). That is where the
 *   360 mirrors come from, for free.
 * - "Protecting" a page means unmapping it from the window. Logical permissions
 *   are kept in a table of our own, because the kernel does not keep them for us.
 * - The exception handler emulates the access by writing or reading through the
 *   shadow alias. It never makes system calls.
 *
 * The commit dance, which is not obvious
 *
 *   memalign()                     backing, from the newlib heap
 *   virtmemFindCodeMemory()        free range in the code region
 *   svcMapProcessCodeMemory()      turns the backing into a code alias
 *   svcSetProcessMemoryPermission  RW permissions on that alias
 *   svcMapProcessMemory()          mirrors the alias into each view
 *
 * svcMapProcessMemory rejects heap memory as the source: it returns 0xD401
 * (Kernel/106, InvalidCurrentMemory). The detour through code memory is needed.
 * And beware: after svcMapProcessCodeMemory the original heap pointer is left
 * with permissions 0, marked as borrowed. It must not be touched.
 */
#pragma once

#if defined(__SWITCH__)

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Logical permissions, with the same values as rex::memory::PageAccess so that
 * the conversion is the identity.
 */
typedef enum {
    REX_GM_NONE  = 0,
    REX_GM_READ  = 1 << 0,
    REX_GM_WRITE = (1 << 0) | (1 << 1),  /* read + write */
} RexGmAccess;

/* Reserves the window. size is usually 0x120000000. Returns the base or NULL. */
uint8_t* RexGmInit(size_t size);

/* kameo-nx (2026-11-05): false, before RexGmInit: the window anywhere, on 4 KB pages (banjo_window_blocks). */
void RexGmSetWindowBlocks(bool on);

/* kameo-nx (2026-11-05): the TLB's cost in game memory and the NRO's code, a line of text at a time (banjo_tlb_test_s). */
void RexGmLatencyTest(void (*emit)(const char*));

/* * Releases everything. */
void RexGmShutdown(void);

/* Base of the window, or NULL if not initialized. */
uint8_t* RexGmBase(void);

/* Size of the reserved window, or 0 if not initialized. */
size_t RexGmSize(void);

/**
 * Translates a window address into the mapping offset it reflects, according to
 * the view that contains it. Returns false if it falls outside every view.
 *
 * A range [addr, addr+len) is translated by its first address, so the caller
 * must guarantee that it does not cross from one view into another. The SDK heaps
 * satisfy this by construction: each heap lives inside a single view.
 */
bool RexGmWindowToOffset(uint64_t window_address, size_t* offset_out);

/**
 * Registers a view: the part of the window that starts at `base` and is
 * `length` long reflects the mapping from offset `offset` onwards.
 *
 * Several views can share the same `offset`: that is exactly what creates the
 * 360 mirrors. Committing once fills them all.
 *
 * It does not map anything by itself; what is already committed is mapped on
 * the fly.
 */
bool RexGmAddView(uint8_t* base, size_t offset, size_t length);

/**
 * Commits real memory in [offset, offset+length) of the mapping. Each view that
 * covers it maps it on first access (RexGmFaultIn).
 *
 * Idempotent: what is already committed is left as it is.
 */
bool RexGmCommit(size_t offset, size_t length, RexGmAccess access);

/* The reverse. Frees the backing. */
bool RexGmDecommit(size_t offset, size_t length);

/* Zero a range through the committed chunks' RW aliases, leaving view protections alone (peggle2-nx: decommit and
 * release semantics, see memory_switch.cpp). */
bool RexGmZero(size_t offset, size_t length);

/*
 * Maps into the window the chunk that covers window_address, and only in the
 * view that address belongs to. Chunks are not mapped when they are committed:
 * the Xbox 360 sees the same memory from up to five addresses, and mapping every
 * chunk into all of them exhausts the process limit on mappable memory
 * (2001-0103, resource exhausted), which is the real ceiling on Horizon.
 *
 * Returns true if it mapped something, that is, if the faulting access can now
 * be retried. Returns false if there is no committed chunk there or it was
 * already mapped: then the fault is something else. Called by the exception
 * handler.
 */
bool RexGmFaultIn(uint64_t window_address);

/**
 * Changes the logical permissions of a range of the window.
 *
 * On Horizon there are no page permissions on the window, so this is done by
 * mapping and unmapping:
 *   REX_GM_WRITE  -> mapped and accessible
 *   REX_GM_READ   -> unmapped. Beware: reads fault too, and have to be
 *                    emulated. That is the price of not having real permissions
 *   REX_GM_NONE   -> unmapped
 *
 * If the kernel accepts svcSetProcessMemoryPermission on the views, REX_GM_READ
 * pages are made read-only instead (see RexGmProtectionMode).
 *
 * If out_old is not NULL, it receives the previous permissions.
 */
bool RexGmProtect(uint8_t* address, size_t length, RexGmAccess access, RexGmAccess* out_old);

/* Queries the logical permissions. length receives the size of the uniform range. */
bool RexGmQueryProtect(uint8_t* address, size_t* length, RexGmAccess* out_access);
/* Port 960: committed backing behind this window address (false outside every view). */
bool RexGmIsCommitted(uint64_t window_address);

/**
 * Equivalent address in the shadow alias, always accessible even where the
 * window is unmapped. It is what the exception handler emulates through.
 *
 * Returns NULL if that address is not committed.
 */
void* RexGmShadowFor(uint64_t window_address);

/* Bytes of backing committed right now. For diagnostics. */
size_t RexGmCommittedBytes(void);
/* sasrt-nx (2026-11-09 night; port 58): the backing committed and its chunks, and the bytes decommits asked for
 * against those they freed (a chunk goes only when a decommit covers all of it). For the memory report. */
void RexGmDecommitFigures(size_t* committed, size_t* chunks, size_t* asked, size_t* freed);

/* Number of committed chunks (each is a code alias and up to one mapping per view). */
size_t RexGmChunkCount(void);

/**
 * Bytes mapped in the window, counting each mirror separately.
 *
 * This is the figure that hits Horizon's mapping ceiling (MarathonRecomp-NX puts
 * it at ~2.25 GB). With the ReXGlue memory map, physical memory alone appears in
 * five views, so this figure grows much faster than the backing one.
 */
size_t RexGmMappedBytes(void);

/*
 * Tells whether watched pages are protected with permissions (readable) or by
 * unmapping (not readable). It is printed in the profile header to show which
 * of the two paths Horizon took. 0 = not tried yet, 1 = permissions,
 * 2 = unmapping.
 */
int RexGmProtectionMode(void);

/**
 * Result of the last system call that failed, or one of the REX_GM_ERR_* codes.
 * 0 if nothing has failed.
 *
 * Failure semantics of RexGmCommit: the failing range is undone entirely, so
 * nothing is left half committed. What earlier ranges of the same call
 * committed stays, because committing is idempotent and a retry resumes where
 * it stopped.
 */
uint32_t RexGmLastResult(void);

/* port 832 (pes13-nx): how the real process handle was had without a loader (REX_GM_SELF_HANDLE=1): 0 = a real handle
 * (the loader's, or the pseudo-handle copied over IPC to ourselves), else the failing result; 0xFFFFFFFF not tried. */
uint32_t RexGmSelfHandleResult(void);

/* port 56 (mk9-nx's boot-hang fallbacks): the waits of 100 ms for the kernel's memory blocks (RexGmCommit), the
 * chunks FaultIn mapped page by page, the unmaps done page by page and their failed pages, and the result of the first
 * chunk map that failed (1 when it was none recorded). memory_switch.cpp logs them when they change. */
void RexGmFallbacks(uint64_t* block_retries, uint64_t* pagewise_maps, uint64_t* unmap_fallbacks,
                    uint64_t* unmap_page_failures, uint32_t* first_map_failure);

#define REX_GM_ERR_NOMEM    0xFFFF0001u  /* memalign of the backing store failed */
#define REX_GM_ERR_NOCODEVA 0xFFFF0002u  /* no free space left in the code region */

#ifdef __cplusplus
}
#endif

#endif /* __SWITCH__ */
