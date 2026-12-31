// gears-nx (2026-11-28): a port's look at the files the game opens. NtCreateFile (xboxkrnl_io.cpp) calls the hook on
// the opening thread with the guest's path (e.g. "D:\WarGame\Movies\EpicLogo.bik") before it opens the file, so a
// port can hold that thread there: Gears of War's disclaimer waits for A before the first movie is opened.
#pragma once

#include <cstdint>
#include <string_view>

namespace rex::kernel::xboxkrnl {

using BeforeOpenHook = void (*)(std::string_view path);
// One hook; null for none (the default).
void SetBeforeOpenHook(BeforeOpenHook hook);

// pgr3-nx (2026-12-03): the overlapped reads completed in the background (pgr3_io_async_min_kb) write guest memory
// while the game runs on. Waits, at most max_ms, until none of them still in flight writes the physical bytes
// [physical_first, physical_first + length); returns the microseconds waited, 1 at least (0 at once when none does, the
// common case: one atomic load). For a reader of guest memory on another thread than the game's (Renut's render thread
// before it reads a texture).
uint64_t WaitAsyncReadsOver(uint32_t physical_first, uint32_t length, uint32_t max_ms);

// Port 549 (fnxf_xiii-2, 2026-11-10): called on the reading thread before each synchronous NtReadFile writes guest
// memory, with the buffer and its length (render/draw.cpp: the memexports pending over it written first). One hook;
// null for none (the default).
using BeforeReadHook = void (*)(uint32_t guest_buffer, uint32_t bytes);
void SetBeforeReadHook(BeforeReadHook hook);

}  // namespace rex::kernel::xboxkrnl
