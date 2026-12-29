// Port 1200 (fh1-nx, KazekiKitten; found by santiagax99 in its pull request 19, 2026-12-26): deko3d 0.5.0 loses a command
// buffer's control memory, and what plume does about it.
//
// A DkCmdBuf keeps its control commands (the GPU's list entries, compute shader and buffer binds, dispatches, fences,
// called lists) in chunks of 1 KB from the device's allocator. dk::detail::CmdBuf::clear, which dkCmdBufClear and
// dkCmdBufDestroy run, puts only the newest chunk on the free list and writes over its 'next': every other chunk of the
// list is forgotten for good. (libdeko3d.a, disassembled: ldr x1,[x0,#32] / ldr x2,[x0,#40] / str x2,[x1] /
// stp xzr,x1,[x0,#32].) A list that fits one chunk loses nothing; the frame generation's 100 dispatches need 14 chunks,
// so 13 KB went every real frame, 22 MB a minute at 30 fps (fh1-nx's measurement: std::bad_alloc after 28 minutes), and a
// game's own list loses a KB for every 63 entries it has over the first 63.
//
// The rule here: before the clear, the older chunks are put on the free list too, where deko3d looks first when it needs
// a chunk. The list's next recording uses them again; the destructor frees them. The commands in them are done with: the
// caller clears a list only when it may be recorded again, and deko3d read the chunks on the CPU at the submission.
//
// These are deko3d's private fields. plume_deko3d_commands.cpp proves the layout once at the start with a scratch command
// buffer and an allocator that counts (Deko3DProveCtrlChunks); where it does not hold, lists are cleared as before.
//
// No deko3d in this header: tools/tests/dk_ctrl_chunks_test.cpp runs it against a model of deko3d's command buffer.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace plume::ctrl_chunks {
    // A chunk's head, in deko3d's words: the chunk before it in its list, and the bytes behind the head.
    struct Head {
        void *next;
        size_t size;
    };
    constexpr size_t kCurrentAt = 32;    // CmdBuf: the newest chunk of the list being recorded
    constexpr size_t kFreeAt = 40;       // CmdBuf: the free list
    constexpr size_t kSmallest = 0x3F0;  // appendCtrlCmd's smallest chunk
    constexpr size_t kLargest = 1u << 20;
    constexpr uint32_t kMostChunks = 1u << 16;  // 64 MB of control commands: not a list, a loop

    inline void *loadPointer(const void *from, size_t at) {
        void *p;
        std::memcpy(&p, static_cast<const char *>(from) + at, sizeof(p));
        return p;
    }
    inline void storePointer(void *to, size_t at, void *p) {
        std::memcpy(static_cast<char *>(to) + at, &p, sizeof(p));
    }
    inline Head loadHead(const void *chunk) {
        Head h;
        std::memcpy(&h, chunk, sizeof(h));
        return h;
    }
    inline bool plausible(const void *chunk) {
        if (reinterpret_cast<uintptr_t>(chunk) & 15)
            return false;
        const Head h = loadHead(chunk);
        return h.size >= kSmallest && h.size <= kLargest;
    }

    // Before a clear: every chunk but the newest onto the free list; the clear does the newest. How many were kept (0: the
    // list has one chunk or none), or -1 where a chunk does not look like one: then nothing was changed.
    inline int keepOlder(void *cmdBuf) {
        void *const newest = loadPointer(cmdBuf, kCurrentAt);
        if (!newest)
            return 0;
        if (!plausible(newest))
            return -1;
        void *const older = loadPointer(newest, 0);
        if (!older)
            return 0;
        void *tail = older;
        uint32_t count = 0;
        for (void *c = older; c; c = loadPointer(c, 0)) {
            if (++count > kMostChunks || !plausible(c))
                return -1;
            tail = c;
        }
        storePointer(tail, 0, loadPointer(cmdBuf, kFreeAt));
        storePointer(cmdBuf, kFreeAt, older);
        storePointer(newest, 0, nullptr);
        return int(count);
    }
}
