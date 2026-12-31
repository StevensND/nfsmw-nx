//
// plume deko3d back end (banjo-nx, 2026-10-17): command lists, the queue and the swapchain (plume_deko3d.cpp has the
// device). docs/deko3d-renderer.md section 4 maps each plume call to deko3d.
//
#include "plume_deko3d.h"
#include "plume_deko3d_swapchain_rules.h"  // ports 1110, 1113, 1123

#include <malloc.h>
#include <switch.h>

#include <algorithm>
#include <cassert>
#include <cinttypes>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <utility>  // port 1174: std::exchange

#include "plume_deko3d_ctrl_chunks.h"  // port 1200

namespace plume {
    namespace {
        uint32_t traceImage(const void *p);  // sasrt-nx (2026-11-08, the trace): below
    }
    // banjo-nx (2026-10-26): setVertexBuffers' filter of unchanged slots (banjo_deko3d_vtx_dedupe).
    bool g_vtxDedupe = true;
    DkImageFormat toDkFormat(RenderFormat format);

    void deko3dLog(const char *fmt, ...); // plume_deko3d.cpp
#define logf deko3dLog

    static constexpr uint32_t alignUp(uint32_t v, uint32_t a) { return (v + a - 1) / a * a; }

    // Port 1450 (host code round, 2026-12-27): a relaxed load as one plain load of the aligned word, which is what it is on this
    // CPU. GCC gives an atomic one no address with an offset (an 'add' before every 'ldr'). Loads only.
    template <class T>
    static inline T relaxed(const std::atomic<T> &a) {
        static_assert(sizeof(a) == sizeof(T) && std::atomic<T>::is_always_lock_free);
        return *reinterpret_cast<const volatile T *>(&a);
    }

    // Port 1660 (host code round 2, 2026-12-27; plume_deko3d_sample_marks.h): which textures the lists sampled, in the order they are
    // recorded.
    static Deko3DSampleMarks g_sampleMarks;
    struct SampleCheck {
        uint32_t name;
        uint64_t sampled, used;  // the epochs of its last sampling
    };
    static std::vector<SampleCheck> g_sampleCheck;  // comparing (mode 2)
    [[gnu::noinline, gnu::cold]] static SampleCheck &sampleCheck(uint32_t name) {
        for (SampleCheck &c : g_sampleCheck)
            if (c.name == name)
                return c;
        return g_sampleCheck.emplace_back(name, 0, 0);
    }
    void Deko3DMarksGiving(const Deko3DDescriptorSet &set) { g_sampleMarks.Giving(set.imageNames); }
    Deko3DSampleMarks &Deko3DSampleMarksNow() { return g_sampleMarks; }
    // A list begins with another way to note them, or the one before never ended: nothing is known of what was sampled so far.
    [[gnu::noinline, gnu::cold]] static void changeSampleMarks(uint8_t mode) {
        g_sampleMarks.names = nullptr;
        g_sampleMarks.mode = mode;
        g_sampleMarks.Unknown();
        g_sampleCheck.clear();
    }

    // Port 167 (from fnxf_xiii, its note of 2026-10-27): why the GPU stopped, logged before deko3d aborts. A GPU fault
    // (an address the GPU may not read, work that ran too long) only puts the queue in an error state; deko3d's release
    // build then aborts at the next submission or flush with nothing but result 2359-0001. Here the channel's error
    // notification and info are read and logged first (deko3d.log writes such a line at once), with what the faulting
    // address is in. Logging only: what happens next is as before (deko3d's own abort, or the fence wait giving up).
    // deko3d 0.5.0's Queue holds its NvGpuChannel at +0x18 (dkQueueIsInErrorState and Queue::checkError, disassembled by
    // fnxf_xiii).
    static const char *notificationName(uint32_t type) {
        switch (type) {
        case 8: return "FifoErrorIdleTimeout (work ran too long)";
        case 13: return "GrErrorSwNotify";
        case 24: return "GrSemaphoreTimeout (a semaphore wait ran too long)";
        case 25: return "GrIllegalNotify";
        case 31: return "FifoErrorMmuErrFlt (the GPU used an address with no memory behind it)";
        case 32: return "PbdmaError (bad command data)";
        case 43: return "ResetChannelVerifError";
        case 80: return "PbdmaPushbufferCrcMismatch";
        default: return "?";
        }
    }

    static std::atomic<Deko3DDevice *> g_faultDevice{nullptr};

    // The channel's report, logged once: the notification, the error info, what a fault's address is in. 'rc': the
    // kickoff's result when a kickoff failed (0 otherwise).
    static void reportChannel(NvGpuChannel *channel, const char *where, uint32_t rc) {
        static std::atomic<bool> reported{false};
        if (!channel || reported.exchange(true))
            return;
        NvNotification n{};
        NvError e{};
        const Result rn = channel->base.has_init ? nvGpuChannelGetErrorNotification(channel, &n) : Result(-1);
        const Result re = channel->base.has_init ? nvGpuChannelGetErrorInfo(channel, &e) : Result(-1);
        logf("GPU FAULT (%s, kickoff result 0x%X): notification (0x%X): type %u = %s, info16 0x%X, status 0x%X, at "
             "%" PRIu64 "; error info (0x%X): type %u, info %08X %08X %08X %08X %08X %08X %08X %08X; %u gpfifo "
             "entries not yet given to the GPU",
             where, rc, rn, n.info32, notificationName(n.info32), n.info16, n.status, n.timestamp, re, e.type,
             e.info[0], e.info[1], e.info[2], e.info[3], e.info[4], e.info[5], e.info[6], e.info[7],
             channel->num_entries);
        if (rc && !n.status)
            logf("  the kickoff failed with no GPU error reported (0x%X: module %u, description %u%s)", rc, R_MODULE(rc),
                 R_DESCRIPTION(rc), rc == MAKERESULT(Module_LibnxNvidia, LibnxNvidiaError_Timeout) ? " = Timeout: the "
                 "driver gave up waiting" : "");
        if (Deko3DDevice *device = g_faultDevice.load()) {
            size_t retired = 0, guarded = 0;
            {
                std::lock_guard<std::mutex> lock(device->retireMutex);
                retired = device->retired.size();
            }
            {
                std::lock_guard<std::mutex> lock(device->guardMutex);
                guarded = device->guarded.size();
            }
            logf("  %zu blocks waiting for their frame to be freed, %zu guarded; submissions %" PRIu64 " made, %" PRIu64
                 " known finished", retired, guarded, device->submitSerial.load(), device->completedSerial.load());
            // A fault's address, among the info words: is it in a buffer the device still has?
            for (int i = 0; i + 1 < 8; i++) {
                const DkGpuAddr address = (DkGpuAddr(e.info[i + 1]) << 32) | e.info[i];
                if (address < 0x100000ull || (address >> 40))
                    continue;
                DkGpuAddr base = 0;
                uint32_t size = 0;
                const uint8_t *cpu = nullptr;
                if (device->findBuffer(address, base, size, cpu))
                    logf("  info %d-%d: GPU address 0x%" PRIX64 " is inside a live buffer 0x%" PRIX64 " (%u bytes, +0x%"
                         PRIX64 ")", i, i + 1, address, base, size, address - base);
                else
                    logf("  info %d-%d: GPU address 0x%" PRIX64 " is in no live buffer (freed, an image, or not an "
                         "address)", i, i + 1, address);
            }
        }
    }

    // The queue's state (a memory read, no ioctl): the channel's report when it is in error.
    [[gnu::noinline]] static void checkQueue(Deko3DDevice *device, const char *where) {
        g_faultDevice.store(device, std::memory_order_relaxed);
        if (!device || !device->queue || !dkQueueIsInErrorState(device->queue))
            return;
        reportChannel(reinterpret_cast<NvGpuChannel *>(reinterpret_cast<uint8_t *>(device->queue) + 0x18), where, 0);
    }

    // The push constants' UBO binding in every stage, and the address window's storage binding (tools/deko3d_glsl.py).
    static constexpr uint32_t PushUboSlot = 5;
    static constexpr uint32_t TexSizeUboSlot = 3;  // banjo-nx (2026-10-19, txq)
    static constexpr uint32_t AddressWindowSlot = 15;
    static constexpr uint32_t CommandBlockSize = 1u << 20;
    static constexpr uint32_t CommandBlockSlack = 256;  // port 774 (Deko3DOptions::commandSlack); 60 bytes are needed
    static constexpr uint32_t TransientBlockSize = 256u << 10;
    static constexpr uint32_t SpareBlockSize = 256u << 10;  // port 2026
    static const DkStage GraphicsStages[3] = {DkStage_Vertex, DkStage_Geometry, DkStage_Fragment};
    // Debug builds: the first operations of each kind, logged (what the frame is made of).
    static std::atomic<uint32_t> g_traceClears{0}, g_traceCopies{0}, g_traceTargets{0};

    // ---- Port 1200 (fh1-nx, KazekiKitten and santiagax99, 2026-12-26): the control chunks of a cleared command buffer
    // (plume_deko3d_ctrl_chunks.h says what deko3d loses, and what the figures were).

    DkResult Deko3DAlloc(void *, size_t alignment, size_t size, void **out) {
        // deko3d's defaultAllocFunc, with its own rounding.
        void *memory = aligned_alloc(alignment, (size + alignment - 1) & ~(alignment - 1));
        *out = memory;
        if (!memory)
            return DkResult_OutOfMemory;
        Deko3DStats &st = GetDeko3DStats();
        st.dkHeapAllocs.fetch_add(1, std::memory_order_relaxed);
        st.dkHeapBlocks.fetch_add(1, std::memory_order_relaxed);
        st.dkHeapBytes.fetch_add(int64_t(malloc_usable_size(memory)), std::memory_order_relaxed);
        return DkResult_Success;
    }

    void Deko3DFree(void *, void *memory) {
        if (!memory)
            return;
        Deko3DStats &st = GetDeko3DStats();
        st.dkHeapBlocks.fetch_sub(1, std::memory_order_relaxed);
        st.dkHeapBytes.fetch_sub(int64_t(malloc_usable_size(memory)), std::memory_order_relaxed);
        free(memory);
    }

    static bool g_ctrlChunksProven = false;  // set once, before the first command buffer

    // The scratch buffer's chunks are the last blocks the allocator gave, newest first: so the two fields and a chunk's
    // 'next' are seen to be what the header says before anything is written through them. Then the rule itself: the same
    // commands recorded again after a clear ask the allocator for nothing, and the destroy gives every block back.
    void Deko3DProveCtrlChunks(DkDevice device) {
        if (!g_deko3dOptions.ctrlChunksKept) {
            logf("control chunks: kept across clears: off (renut_deko3d_ctrl_chunks_kept)");
            return;
        }
        Deko3DStats &st = GetDeko3DStats();
        const auto allocs = [&] { return st.dkHeapAllocs.load(std::memory_order_relaxed); };
        const int64_t blocksBefore = st.dkHeapBlocks.load(std::memory_order_relaxed);
        DkCmdBufMaker m;
        dkCmdBufMakerDefaults(&m, device);
        DkCmdBuf cmd = dkCmdBufCreate(&m);
        if (!cmd)
            return;
        // 16 bytes each in the control chunks, no command memory; the list is never submitted.
        DkFence fence{};
        const auto record = [&] {
            for (int i = 0; i < 200; i++)
                dkCmdBufWaitFence(cmd, &fence);
        };
        const uint64_t first = allocs();
        dkCmdBufWaitFence(cmd, &fence);
        void *const oldest = ctrl_chunks::loadPointer(cmd, ctrl_chunks::kCurrentAt);
        const bool oneChunk = allocs() == first + 1 && oldest && ctrl_chunks::plausible(oldest) &&
                              !ctrl_chunks::loadPointer(oldest, 0) && !ctrl_chunks::loadPointer(cmd, ctrl_chunks::kFreeAt);
        bool good = oneChunk;
        uint64_t chunks = 0, again = 0;
        int kept = 0;
        if (good) {
            record();
            chunks = allocs() - first;
            // The list from the newest chunk back must end at the first one, with as many steps as there were allocations.
            uint64_t steps = 0;
            void *last = nullptr;
            for (void *c = ctrl_chunks::loadPointer(cmd, ctrl_chunks::kCurrentAt); c && steps <= chunks;
                 c = ctrl_chunks::loadPointer(c, 0)) {
                if (!ctrl_chunks::plausible(c))
                    break;
                last = c;
                steps++;
            }
            good = chunks >= 3 && steps == chunks && last == oldest;
        }
        if (good) {
            kept = ctrl_chunks::keepOlder(cmd);
            dkCmdBufClear(cmd);
            const uint64_t before = allocs();
            record();
            again = allocs() - before;
            good = kept == int(chunks) - 1 && again == 0;
            if (ctrl_chunks::keepOlder(cmd) < 0)
                good = false;
        }
        dkCmdBufDestroy(cmd);
        const int64_t left = st.dkHeapBlocks.load(std::memory_order_relaxed) - blocksBefore;
        g_ctrlChunksProven = good && left == 0;
        logf("control chunks: kept across clears: %s (%" PRIu64 " chunks, %d kept, %" PRIu64 " more for the same list, %"
             PRId64 " left after the destroy)", g_ctrlChunksProven ? "on" : "OFF, deko3d's layout is not the expected one",
             chunks, kept, again, left);
    }

    // Port 1661 (host code round 2, 2026-12-27; plume_deko3d_words.h): each form written by deko3d's call and by the function that stands
    // for it, into a capture each (dkCmdBufBeginCaptureCmds), and the two compared, with the two fields that are read of the command buffer: at a
    // capture's start they are the array's two ends, and what a capture is told to hold at its end is where the second one was left.
    static bool g_ownWordsProven = false;  // set once, before the first command buffer
    static bool g_linesOf64 = false;       // (with it)
    [[gnu::cold]] void Deko3DProveOwnWords(DkDevice device) {
        if (!g_deko3dOptions.ownWords) {
            logf("own command words: off (renut_stage_own_words)");
            return;
        }
        DkCmdBufMaker m;
        dkCmdBufMakerDefaults(&m, device);
        DkCmdBuf cmd = dkCmdBufCreate(&m);
        if (!cmd)
            return;
        constexpr uint32_t kWords = 256;
        static uint32_t theirs[kWords], ours[kWords], data[64];
        for (uint32_t k = 0; k < 64; k++)
            data[k] = 0x3F800000u + k * 0x01010101u;
        uint32_t forms = 0, wrong = 0, first = 0, word = 0, want = 0, got = 0;  // (port 1558: the first wrong one and its first wrong word)
        const auto same = [&](auto &&call, auto &&write) {
            memset(theirs, 0xEE, sizeof(theirs));
            memset(ours, 0xEE, sizeof(ours));
            dkCmdBufBeginCaptureCmds(cmd, theirs, kWords);
            uint32_t *at, *end;
            memcpy(&at, reinterpret_cast<const char *>(cmd) + words::kPosAt, sizeof(at));
            memcpy(&end, reinterpret_cast<const char *>(cmd) + words::kEndAt, sizeof(end));
            const bool fields = at == theirs && end == theirs + kWords;
            call();
            const uint32_t count = dkCmdBufEndCaptureCmds(cmd);
            uint32_t mine = 0;
            if (fields) {
                dkCmdBufBeginCaptureCmds(cmd, ours, kWords);
                if (uint32_t *w = words::Room(cmd, kWords / 2))
                    words::Done(cmd, write(w));
                mine = dkCmdBufEndCaptureCmds(cmd);
            }
            forms++;
            // (The forms that copy four words at a time may write three more, which the next command lies over.)
            const bool bad = !fields || !count || count > kWords / 2 || count != mine || memcmp(theirs, ours, count * 4) ||
                             memcmp(theirs + count + 3, ours + count + 3, (kWords - count - 3) * 4);
            if (bad && !wrong++) {
                first = forms;
                while (word < kWords - 1 && theirs[word] == ours[word])
                    word++;
                want = theirs[word], got = ours[word];
            }
        };
        constexpr uint64_t kAddress = 0x512345600ull;
        for (const uint32_t n : {1u, 2u, 3u, 4u, 5u, 7u, 8u, 9u, 12u, 16u, 17u, 31u, 64u}) {
            same([&] { dkCmdBufPushConstants(cmd, kAddress, 4000 + n, n * 16, n * 4, data); },
                 [&](uint32_t *w) { return words::PushConstants(w, kAddress, 4000 + n, n * 16, data, n); });
            const uint32_t stage = n % 5, first = n % 7, count = std::min(n, 32u);
            same([&] { dkCmdBufBindTextures(cmd, DkStage(stage), first, data, count); },
                 [&](uint32_t *w) { return words::BindTextures(w, stage, first, data, count); });
        }
        for (uint32_t slot = 0; slot < 16; slot++) {
            const DkBufExtents range = {kAddress * (slot + 1) + 0xFFFFFF00u, slot == 5 ? 0u : slot * 0x01234567u + 4u};
            same([&] { dkCmdBufBindVtxBuffers(cmd, slot, &range, 1); },
                 [&](uint32_t *w) { return words::BindVtxBuffer(w, slot, range.addr, range.size); });
            const DkScissor s = {slot * 7, slot * 3, 1280 - slot, 720 + slot * 1000};
            same([&] { dkCmdBufSetScissors(cmd, slot, &s, 1); },
                 [&](uint32_t *w) { return words::SetScissor(w, slot, s.x, s.y, s.width, s.height); });
            const float o = float(int(slot) - 4) * 1.25f;
            const DkViewport v = {o, -o * 3.0f, 1280.0f - o, 719.5f + o, slot & 1 ? 1.0f : 0.0f, slot & 2 ? 0.0f : 0.75f};
            same([&] { dkCmdBufSetViewports(cmd, slot, &v, 1); },
                 [&](uint32_t *w) { return words::SetViewport(w, slot, v.x, v.y, v.width, v.height, v.near, v.far, false); });
        }
        for (uint32_t k = 0; k < 4; k++) {
            const uint32_t instance = (k & 1) * 3;
            const int32_t base = k & 2 ? -7 : 0;
            same([&] { dkCmdBufDraw(cmd, DkPrimitive(4 + k), 300 + k, 1 + k, 12, instance); },
                 [&](uint32_t *w) { return words::Draw(w, 4 + k, 300 + k, 1 + k, 12, instance); });
            same([&] { dkCmdBufDrawIndexed(cmd, DkPrimitive(4 + k), 300 + k, 1 + k, 12, base, instance); },
                 [&](uint32_t *w) { return words::DrawIndexed(w, 4 + k, 300 + k, 1 + k, 12, base, instance); });
        }
        // Port 1662: the vertex input's and what a stage without a shader gets.
        for (const uint32_t n : {0u, 1u, 5u, 16u, 32u})
            same([&] { dkCmdBufBindVtxAttribState(cmd, reinterpret_cast<const DkVtxAttribState *>(data), n); },
                 [&](uint32_t *w) { return words::VtxAttribs(w, data, 0, n, words::kAttribs); });
        for (const uint32_t n : {0u, 1u, 3u, 16u}) {
            uint32_t states[2 * words::kBuffers];
            for (uint32_t k = 0; k < words::kBuffers; k++) {
                states[2 * k] = 4 * k + 12;
                states[2 * k + 1] = k % 3;
            }
            same([&] { dkCmdBufBindVtxBufferState(cmd, reinterpret_cast<const DkVtxBufferState *>(states), n); },
                 [&](uint32_t *w) { return words::NoVtxBuffers(words::VtxBuffers(w, states, n), n, words::kBuffers); });
        }
        // Port 1665: barriers, constant and storage buffers, descriptor sets.
        for (uint32_t mode = 0; mode < 4; mode++) {
            for (const uint32_t flags : {0u, 1u, 2u, 6u, 7u, 8u, 31u}) {
                if (mode | flags)
                    same([&] { dkCmdBufBarrier(cmd, DkBarrier(mode), flags); }, [&](uint32_t *w) { return words::Barrier(w, mode, flags); });
            }
        }
        for (uint32_t stage = 0; stage < 5; stage++) {
            const uint32_t slot = 3 * stage + 1;
            for (const uint32_t size : {0u, 4u, 0x1234u}) {
                const DkBufExtents e = {0x123456700ull + 0x100 * stage, size};
                same([&] { dkCmdBufBindUniformBuffers(cmd, DkStage(stage), slot, &e, 1); },
                     [&](uint32_t *w) { return words::BindUniform(w, stage, slot, e.addr, e.size); });
                same([&] { dkCmdBufBindStorageBuffers(cmd, DkStage(stage), slot, &e, 1); },
                     [&](uint32_t *w) { return words::BindStorage(w, stage, slot, &e); });
            }
        }
        same([&] { dkCmdBufBindImageDescriptorSet(cmd, 0x1234567800ull, 4096); },
             [&](uint32_t *w) { return words::BindDescriptors(w, 0x55D, 0x1234567800ull, 4096); });
        same([&] { dkCmdBufBindSamplerDescriptorSet(cmd, 0x1234567800ull, 128); },
             [&](uint32_t *w) { return words::BindDescriptors(w, 0x557, 0x1234567800ull, 128); });
        // Port 1666: constants turned round on the way.
        for (const uint32_t n : {4u, 8u, 12u, 16u, 20u, 64u}) {
            for (const bool flush : {false, true}) {
                uint32_t raw[64], turned[64];
                for (uint32_t k = 0; k < n; k++) {
                    const uint32_t v = k % 5 == 3 ? 0x7F800000u | k << 20 : data[k];
                    raw[k] = __builtin_bswap32(v);
                    turned[k] = flush && (v & 0x7F800000u) == 0x7F800000u ? 0u : v;
                }
                same([&] { dkCmdBufPushConstants(cmd, kAddress, 4000, 64, n * 4, turned); },
                     [&](uint32_t *w) { return words::PushSwapped(w, kAddress, 4000, 64, raw, n, flush); });
            }
        }
        for (const uint32_t mask : {2u, 8u, 16u, 24u, 31u})
            same([&] { dkCmdBufBindShaders(cmd, mask, nullptr, 0); }, [&](uint32_t *w) { return words::NoShaders(w, mask); });
        for (uint32_t format = 0; format < 3; format++)
            same([&] { dkCmdBufBindIdxBuffer(cmd, DkIdxFormat(format), kAddress + format * 2); },
                 [&](uint32_t *w) { return words::BindIdxBuffer(w, format, kAddress + format * 2); });
        same([&] { dkCmdBufReportCounter(cmd, DkCounter_Timestamp, kAddress); }, [&](uint32_t *w) { return words::ReportTimestamp(w, kAddress); });
        same([&] { dkCmdBufReplayCmds(cmd, data, 40); }, [&](uint32_t *w) { return words::Copy(w, data, 40); });
        if (words::LinesOf64()) {  // port 1669: nothing beside the words is emptied
            for (uint32_t skip = 0; skip < 16; skip++)
                same([&] { dkCmdBufReplayCmds(cmd, data, skip + 1); dkCmdBufPushConstants(cmd, kAddress, 4000, 64, 240, data); },
                     [&](uint32_t *w) {
                         uint32_t *const to = words::Copy(w, data, skip + 1);
                         words::EmptyLines(to + 7, 60);
                         return words::PushConstants(to, kAddress, 4000, 64, data, 60);
                     });
        }
        Deko3DCmdBufDestroy(cmd);
        g_ownWordsProven = !wrong;
        g_linesOf64 = words::LinesOf64();
        logf("own command words: %s (%u forms, %u not deko3d's)", wrong ? "OFF" : "on", forms, wrong);
        if (wrong)
            logf("own command words: the first wrong form is number %u of Deko3DProveOwnWords: word %u is %08X in deko3d and %08X here", first, word, want, got);
    }

    // Port 1662 (host code round 2, 2026-12-27; Deko3DOptions::stateWords): the words of a pipeline's bind, kept when it is made. deko3d works
    // them out of the state's bit fields every time, in a call for each of eight groups, two for the vertex input and one for the shaders,
    // and they depend on nothing but that state (libdeko3d.a: those calls read nothing of the command buffer but its place). They are caught by
    // deko3d's own calls into a capture (as port 1458's target binds are).
    Deko3DStateLine *g_deko3dStateLines = nullptr;
    namespace {
        struct StateNumbers {
            std::mutex mutex;
            DkCmdBuf cmd = nullptr;
            std::unordered_map<uint64_t, uint32_t> numbers;  // a group's state (its hash and its group) -> its number
            uint32_t next = 1, linesUsed = 1;                // (line 0 is no state's: a number 0 is "none")
            uint32_t beyond = Deko3DStateLines;              // the numbers of states without a line
            uint32_t words[256];
            // What 'call' records, into 'words'; how many (0: nothing could be caught).
            template <class Call> uint32_t caught(DkDevice device, Call &&call) {
                if (!cmd) {
                    DkCmdBufMaker m;
                    dkCmdBufMakerDefaults(&m, device);
                    cmd = dkCmdBufCreate(&m);
                    if (!cmd)
                        return 0;
                }
                dkCmdBufBeginCaptureCmds(cmd, words, uint32_t(std::size(words)));
                call(cmd);
                return dkCmdBufEndCaptureCmds(cmd);
            }
            // A line, or as many as it takes, for 'count' words behind 'head'; its number.
            uint32_t keep(uint32_t head, const uint32_t *from, uint32_t count) {
                const uint32_t lines = (count + 1 + 15) / 16;
                if (!g_deko3dStateLines || linesUsed + lines >= Deko3DStateLines)  // (a copy reads up to a word behind a line)
                    return beyond++;
                uint32_t *const to = g_deko3dStateLines[linesUsed];
                to[0] = head;
                memcpy(to + 1, from, count * 4);
                const uint32_t number = linesUsed;
                linesUsed += lines;
                return number;
            }
        };
        StateNumbers &stateNumbers() {
            static StateNumbers *s = new StateNumbers;  // (for the program's life: the pipelines' numbers name its lines)
            return *s;
        }
    }  // namespace

    [[gnu::cold]] void Deko3DGiveShaderWords(DkDevice device, Deko3DShaderVariant &variant) {
        const DkStage stage = dkShaderGetStage(&variant.shader);
        if (stage == DkStage_Compute)
            return;
        StateNumbers &s = stateNumbers();
        std::lock_guard<std::mutex> lock(s.mutex);
        const DkShader *const one = &variant.shader;
        const uint32_t count = s.caught(device, [&](DkCmdBuf cmd) { dkCmdBufBindShaders(cmd, 1u << stage, &one, 1); });
        if (count == 0 || count > std::size(variant.bindWords) - 3)  // (they are copied four at a time)
            return;
        memcpy(variant.bindWords, s.words, count * 4);
        variant.bindCount = uint8_t(count);
    }

    [[gnu::cold]] void Deko3DGiveStateNumbers(DkDevice device, Deko3DGraphicsPipeline &p) {
        StateNumbers &s = stateNumbers();
        std::lock_guard<std::mutex> lock(s.mutex);
        if (!g_deko3dStateLines) {
            g_deko3dStateLines = static_cast<Deko3DStateLine *>(aligned_alloc(64, sizeof(Deko3DStateLine) * Deko3DStateLines));
            if (g_deko3dStateLines)
                memset(g_deko3dStateLines, 0, sizeof(Deko3DStateLine) * Deko3DStateLines);
        }
        const bool againNeeded = g_deko3dOptions.blendWordsNeeded;
        const auto record = [&](DkCmdBuf cmd, uint32_t group) {
            switch (group) {
            case 0: return dkCmdBufBindRasterizerState(cmd, &p.rasterizer);
            case 1: return dkCmdBufBindMultisampleState(cmd, &p.multisample);
            case 2: return dkCmdBufBindColorState(cmd, &p.color);
            case 3: return dkCmdBufBindColorWriteState(cmd, &p.colorWrite);
            case 4:
                dkCmdBufBindBlendStates(cmd, 0, p.blend, p.blendCount);
                for (uint32_t again = ((1u << p.blendCount) - 1) & (againNeeded ? p.blendWordsMask : ~0u); again; again &= again - 1)
                    dkCmdBufReplayCmds(cmd, p.blendWords[__builtin_ctz(again)], 7);
                return;
            case 5: return dkCmdBufBindDepthStencilState(cmd, &p.depthStencil);
            case 6: return dkCmdBufSetStencil(cmd, DkFace_FrontAndBack, p.stencilWriteMask, p.stencilReference, p.stencilReadMask);
            default: return dkCmdBufSetDepthBias(cmd, p.depthBias, p.depthBiasClamp, p.slopeScaledDepthBias);
            }
        };
        p.fetchedAttribs &= uint32_t((1ull << p.attribCount) - 1);  // (VtxAttribs's 'drop' has no others)
        uint32_t &state = s.numbers[p.stateHash ^ 0x5D5D5D5D9E3779B9ull];  // port 1667 (a number that is no line's)
        if (!state)
            state = s.beyond++;
        p.stateNumber = state;
        uint32_t room = 3 * 24 + 5;  // the shaders, the stages without one
        bool all = true;
        for (uint32_t g = 0; g < 9; g++) {
            // (The blend words depend on an option too: which registers are written again.)
            const uint64_t key = p.groupHash[g] ^ (uint64_t(g) + 1 + (g == 4 && againNeeded ? 16 : 0)) * 0x9E3779B97F4A7C15ull;
            uint32_t &number = s.numbers[key];
            if (!number) {
                if (g == 8) {
                    uint32_t *const to = s.words;
                    static_assert(sizeof(DkVtxAttribState) == 4 && sizeof(DkVtxBufferState) == 8 && offsetof(DkVtxBufferState, divisor) == 4);
                    memcpy(to, p.attribs, p.attribCount * 4);
                    uint32_t states[2 * words::kBuffers];
                    memcpy(states, p.vtxBuffers, sizeof(states));
                    const uint32_t bufferWords = uint32_t(words::VtxBuffers(to + p.attribCount, states, p.vtxBufferCount) - (to + p.attribCount));
                    number = s.keep(p.attribCount | p.vtxBufferCount << 8 | bufferWords << 16, to, p.attribCount + bufferWords);
                } else if (p.setGroups >> g & 1u) {
                    const uint32_t count = s.caught(device, [&](DkCmdBuf cmd) { record(cmd, g); });
                    number = count ? s.keep(count, s.words, count) : s.beyond++;
                } else {
                    s.numbers.erase(key);  // (never bound by this one: numbered when a pipeline sets it)
                    continue;
                }
            }
            (g == 8 ? p.vertexNumber : p.groupNumber[g]) = number;
            if (number >= Deko3DStateLines)
                all = false;
            else if (g < 8)
                room += g_deko3dStateLines[number][0];
        }
        if (p.markKind != Deko3DDepthMarks::kNone) {  // port 1976 (bound by deko3d's call: no line)
            uint32_t &marked = s.numbers[p.groupHash[5] ^ 0xA5A5A5A59E3779B9ull];
            if (!marked)
                marked = s.beyond++;
            p.markedNumber = marked;
        }
        room += 3 + 1 + words::kAttribs + 4 * words::kBuffers + words::kBuffers + 1;
        p.bindRoom = all && room < 0xFFFF ? uint16_t(room) : uint16_t(0);
    }

    // Room for 'count' words written in place, or null: the call then.
    [[gnu::always_inline]] static inline uint32_t *ownRoom(const Deko3DCommandList *list, uint32_t count) {
        return list->ownWords ? words::Room(list->cmd, count) : nullptr;
    }

    // Port 1661: the renderer's constants, the texture sizes and the push constants: the same small function for all of them. deko3d's saves eight
    // registers for its call of memcpy; this one needs none.
    [[gnu::noinline]] void Deko3DPushWords(Deko3DCommandList *list, uint64_t address, uint32_t uboSize, uint32_t offset, uint32_t size, const void *data) {
        if (uint32_t *const w = ownRoom(list, size / 4 + 7)) [[likely]] {
            if (size >= 128 && list->emptyLines)  // port 1669
                words::EmptyLines(w + 7, size / 4);
            return words::Done(list->cmd, words::PushConstants(w, address, uboSize, offset, data, size / 4));
        }
        dkCmdBufPushConstants(list->cmd, address, uboSize, offset, size, data);
    }

    // Port 1666: no room in this block, or another size: turned round in a buffer of its own, handed on by the plain function.
    [[gnu::noinline, gnu::cold]] static void pushUniformInPieces(RenderCommandList *commandList, uint64_t address, uint32_t uboSize, uint32_t offset,
                                                                 const void *data, uint32_t size, bool nanFlush) {
        // Port 1736: only the words that are pushed. It turned all 256 of them, and cleared them first, for a push of 16 bytes too: 0.64 ms a
        // frame of the stage in a level (Beautiful Katamari, console) while the own command words were off and every push came by here.
        uint32_t turned[256];
        for (uint32_t done = 0; done < size;) {
            const uint32_t n = std::min<uint32_t>(size - done, sizeof(turned)), count = (n + 3) / 4;
            turned[count - 1] = 0;  // (a size that is no whole word)
            memcpy(turned, static_cast<const uint8_t *>(data) + done, n);
            for (uint32_t i = 0; i < count; ++i) {
                uint32_t v = __builtin_bswap32(turned[i]);
                if (nanFlush && (v & 0x7F800000u) == 0x7F800000u)
                    v = 0;
                turned[i] = v;
            }
            if (!Deko3DPushUniform(commandList, address, uboSize, offset + done, turned, n))
                return;
            done += n;
        }
    }
    // Port 1666: see plume_deko3d.h.
    void Deko3DPushUniformSwapped(RenderCommandList *commandList, uint64_t address, uint32_t uboSize, uint32_t offset, const void *data, uint32_t size,
                                  bool nanFlush) {
        auto *const list = static_cast<Deko3DCommandList *>(commandList);
        if (size - 16u <= 1008u && !(size & 15u) && address && list && offset + size <= uboSize && !(g_deko3dAblate & 0x21u)) [[likely]] {
            if (uint32_t *const w = ownRoom(list, size / 4 + 7)) [[likely]] {
                if (size >= 128 && list->emptyLines)  // port 1669
                    words::EmptyLines(w + 7, size / 4);
                return words::Done(list->cmd, words::PushSwapped(w, address, uboSize, offset, data, size / 4, nanFlush));
            }
        }
        pushUniformInPieces(commandList, address, uboSize, offset, data, size, nanFlush);
    }

    // A few words of the registers' own (deko3d's dkCmdBufReplayCmds: a call of memcpy for one or two of them).
    [[gnu::always_inline]] static inline void ownReplay(Deko3DCommandList *list, const uint32_t *from, uint32_t count) {
        if (uint32_t *const w = ownRoom(list, count)) [[likely]]
            return words::Done(list->cmd, words::Copy(w, from, count));
        dkCmdBufReplayCmds(list->cmd, from, count);
    }
    // Port 1665: any barrier but a Full one, which ends deko3d's piece of commands.
    static void ownBarrier(Deko3DCommandList *list, DkBarrier mode, uint32_t flags) {
        if (mode != DkBarrier_Full) {
            if (uint32_t *const w = ownRoom(list, 12)) [[likely]]
                return words::Done(list->cmd, words::Barrier(w, mode, flags));
        }
        dkCmdBufBarrier(list->cmd, mode, flags);
    }
    // Port 1661: one scissor, the first. Port 1668: not when the GPU holds it already (a clear's own scissor and the draws' one behind it
    // are the same where the whole target is cleared, and two clears in a row have the same one).
    [[gnu::always_inline]] static inline void setScissor(Deko3DCommandList *list, const DkScissor &s) {
        const uint64_t set = uint32_t(s.x | (s.x + s.width) << 16) | uint64_t(uint32_t(s.y | (s.y + s.height) << 16)) << 32;
        if (set == list->scissorSet && list->ownWords)
            return;
        list->scissorSet = set;
        if (uint32_t *const w = ownRoom(list, 3)) [[likely]]
            return words::Done(list->cmd, words::SetScissor(w, 0, s.x, s.y, s.width, s.height));
        dkCmdBufSetScissors(list->cmd, 0, &s, 1);
    }

    static void ownRegister(Deko3DCommandList *list, uint32_t method, uint32_t value) {
        const uint32_t two[2] = {words::Each(method, 1), value};
        ownReplay(list, two, 2);
    }

    static void keepCtrlChunks(DkCmdBuf cmd) {
        if (!g_ctrlChunksProven || !cmd)
            return;
        const int kept = ctrl_chunks::keepOlder(cmd);
        if (kept > 0)
            GetDeko3DStats().ctrlChunksKept.fetch_add(uint64_t(kept), std::memory_order_relaxed);
    }

    void Deko3DCmdBufClear(DkCmdBuf cmd) {
        keepCtrlChunks(cmd);
        dkCmdBufClear(cmd);
    }

    void Deko3DCmdBufDestroy(DkCmdBuf cmd) {
        keepCtrlChunks(cmd);  // the destructor clears first, then frees the free list
        dkCmdBufDestroy(cmd);
    }

    // ---- Deko3DCommandList

    static void addMemoryCallback(void *user, DkCmdBuf, size_t minimum) {
        static_cast<Deko3DCommandList *>(user)->addMemory(minimum);
    }

    [[gnu::noinline]] Deko3DCommandList::Deko3DCommandList(Deko3DCommandQueue *queue) : device(queue->device), queue(queue) {
        DkCmdBufMaker m;
        dkCmdBufMakerDefaults(&m, device->dk);
        m.userData = this;
        m.cbAddMem = addMemoryCallback;
        cmd = dkCmdBufCreate(&m);
    }

    Deko3DCommandList::~Deko3DCommandList() {
        if (device->queue)
            dkQueueWaitIdle(device->queue);
        if (cmd)
            Deko3DCmdBufDestroy(cmd);  // port 1200
        if (captureCmd)  // port 1458
            Deko3DCmdBufDestroy(captureCmd);
        for (auto &m : memory)
            device->destroyBlock(m.first);
        for (auto &m : memoryCached)  // banjo-nx (2026-11-21)
            device->destroyBlock(m.first);
        for (auto &t : transient)
            device->destroyBlock(t.first);
        if (condBlock)  // port 1174
            device->destroyBlock(condBlock);
    }

    // banjo-nx (2026-11-21, cachedCommands): deko3d's write position in the fed block (dk::detail::CmdBuf's m_cmdPos at
    // +112, after m_cmdChunkStart at +96 and m_cmdStart at +104: libdeko3d's CmdBuf::addMemory stores the block's CPU
    // address into all three). Checked at every block fed (Deko3DCmdPos equals the block's address right after
    // dkCmdBufAddMemory); a mismatch turns the option off for the rest of the run.
    static inline uint8_t *Deko3DCmdPos(DkCmdBuf cmd) {
        uint8_t *p;
        memcpy(&p, reinterpret_cast<const uint8_t *>(cmd) + 112, sizeof(p));
        return p;
    }
    static bool g_cachedCommandsBad = false;

    uint32_t g_deko3dAblate = 0;
    uint64_t g_deko3dAblatePs = 0;
    // pgr3-nx (diagnostic): 8 MB of zeros, for the vertices and indices of g_deko3dAblate's bits 8-10.
    static DkGpuAddr ablateZeros(Deko3DDevice *device) {
        static DkMemBlock block = [device] {
            DkMemBlock b = device->makeBlock(8u << 20, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached, "diagnostic zeros");
            if (b)
                memset(dkMemBlockGetCpuAddr(b), 0, 8u << 20);
            return b;
        }();
        return block ? dkMemBlockGetGpuAddr(block) : device->zeroAddr;
    }
    struct DrawCensus {
        struct Row {
            const void *pipeline;
            uint32_t target, width, height, indices, kind, state;
            std::string name;
        };
        static constexpr uint32_t kMax = 16384;
        DkMemBlock block = nullptr;
        std::vector<Row> rows;
        int lists = 0, wait = 0;
        char path[256] = {};
    };
    static DrawCensus g_census;
    void Deko3DDrawCensus(int lists, const char *path) {
        snprintf(g_census.path, sizeof(g_census.path), "%s", path);
        g_census.lists = lists;
    }
    // Port 1536: the pixel and vertex shaders' runs as well, and the time at which the draw's last pixel was done (each report: the
    // counter's 64 bits, then the time's).
    static constexpr DkCounter kCensusCounters[] = {DkCounter_ClipperInputPrimitives, DkCounter_ClipperOutputPrimitives, DkCounter_VertexShaderInvocations,
                                                    DkCounter_FragmentShaderInvocations, DkCounter_SamplesPassed};
    static constexpr uint32_t kCensusReports = 5;
    static_assert(sizeof(kCensusCounters) == kCensusReports * sizeof(DkCounter));
    static void censusReport(DkCmdBuf cmd, uint32_t at) {
        for (uint32_t k = 0; k < kCensusReports; k++)
            dkCmdBufReportCounter(cmd, kCensusCounters[k], dkMemBlockGetGpuAddr(g_census.block) + (uint64_t(at) * kCensusReports + k) * 16);
    }
    [[gnu::noinline, gnu::cold]] static void censusDraw(Deko3DCommandList *cl, uint32_t indices, uint32_t kind) {
        DrawCensus &c = g_census;
        if (c.lists <= 0 || c.rows.size() + 2 >= DrawCensus::kMax)
            return;
        if (!c.block)
            c.block = cl->device->makeBlock(DrawCensus::kMax * kCensusReports * 16, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached, "draw census");
        if (!c.block)
            return;
        if (c.rows.empty())
            censusReport(cl->cmd, 0);
        const Deko3DTexture *t = nullptr;
        uint32_t w = 0, h = 0;
        if (cl->framebuffer) {
            w = cl->framebuffer->getWidth();
            h = cl->framebuffer->getHeight();
        }
        (void)t;
        // The depth test (bit 0), writes (1), comparison (4-7), stencil (2), blending (3), the first target's write mask (8-11).
        uint32_t state = 0;
        if (const Deko3DGraphicsPipeline *p = cl->graphicsPipeline)
            state = uint32_t(p->depthStencil.depthTestEnable) | uint32_t(p->depthStencil.depthWriteEnable) << 1 | uint32_t(p->stencilEnabled) << 2 |
                    (p->color.blendEnableMask & 1u) << 3 | uint32_t(p->depthStencil.depthCompareOp) << 4 | (p->colorWrite.masks & 15u) << 8;
        c.rows.push_back({cl->graphicsPipeline, 0, w, h, indices, kind, state, cl->graphicsPipeline ? cl->graphicsPipeline->name : std::string()});
    }
    static void censusAfter(Deko3DCommandList *cl) {
        if (g_census.lists > 0 && g_census.block && !g_census.rows.empty() && g_census.rows.size() + 2 < DrawCensus::kMax)
            censusReport(cl->cmd, uint32_t(g_census.rows.size()));
    }
    // Deko3DCheckedDraw: a ring of report pairs, each read when it comes round again (some ten frames later).
    static constexpr uint32_t kCheckedRing = 4096;
    static DkMemBlock g_checkedBlock = nullptr;
    static uint32_t g_checkedAt = 0;
    static std::atomic<uint64_t> g_checkedDraws{0}, g_checkedWrong{0};
    void Deko3DCheckedDraws(uint64_t &checked, uint64_t &wrong) {
        checked = g_checkedDraws.load(std::memory_order_relaxed);
        wrong = g_checkedWrong.load(std::memory_order_relaxed);
    }
    static uint32_t checkedBegin(Deko3DCommandList *cl) {
        if (!g_checkedBlock)
            g_checkedBlock = cl->device->makeBlock(kCheckedRing * 32, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached, "checked draws");
        if (!g_checkedBlock)
            return ~0u;
        const uint32_t at = g_checkedAt % kCheckedRing;
        if (g_checkedAt++ >= kCheckedRing) {
            const volatile uint64_t *v = static_cast<const volatile uint64_t *>(dkMemBlockGetCpuAddr(g_checkedBlock)) + at * 4;
            g_checkedDraws.fetch_add(1, std::memory_order_relaxed);
            if (v[2] != v[0])
                g_checkedWrong.fetch_add(1, std::memory_order_relaxed);
        }
        dkCmdBufReportCounter(cl->cmd, DkCounter_ClipperOutputPrimitives, dkMemBlockGetGpuAddr(g_checkedBlock) + at * 32);
        return at;
    }
    [[gnu::noinline, gnu::cold]] static void censusEndOfList() {
        DrawCensus &c = g_census;
        if (c.lists > 0 && !c.rows.empty() && --c.lists == 0) {
            c.wait = 24;
            return;
        }
        if (c.wait > 0 && --c.wait == 0) {
            if (FILE *f = fopen(c.path, "w")) {
                const volatile uint64_t *v = static_cast<const volatile uint64_t *>(dkMemBlockGetCpuAddr(c.block));
                // (us: from the end of the draw before to this one's end, clears and copies between them with it.)
                fprintf(f, "n,kind,width,height,indices,clip_in,clip_out,vs_runs,ps_runs,samples,us,state,pipeline\n");
                for (size_t i = 0; i < c.rows.size(); i++) {
                    const auto at = [&](size_t row, uint32_t k) { return (row * kCensusReports + k) * 2; };
                    const auto d = [&](uint32_t k) { return (unsigned long long)(v[at(i + 1, k)] - v[at(i, k)]); };
                    const uint64_t ticks = v[at(i + 1, kCensusReports - 1) + 1] - v[at(i, kCensusReports - 1) + 1];
                    fprintf(f, "%zu,%u,%u,%u,%u,%llu,%llu,%llu,%llu,%llu,%.1f,%x,%s\n", i, c.rows[i].kind, c.rows[i].width, c.rows[i].height,
                            c.rows[i].indices, d(0), d(1), d(2), d(3), d(4), double(dkTimestampToNs(ticks)) / 1000.0, c.rows[i].state,
                            c.rows[i].name.c_str());
                }
                fclose(f);
            }
            c.rows.clear();
        }
    }
    static std::atomic<int> g_dumpLists{0};
    static char g_dumpPath[256];
    void Deko3DDumpCommands(int lists, const char *path) {
        snprintf(g_dumpPath, sizeof(g_dumpPath), "%s", path);
        g_dumpLists.store(lists);
    }

    // Port 2026 (juiced2-nx, EN07Z, 2026-12-28; Deko3DOptions::commandSpares): a list's memory that cannot be made. By then makeBlock has
    // given back what it can and tried again; the null it returned went into the list, and the next command was written through it: the
    // game ended there, for want of a megabyte. (The peer logs it and goes on without one.) One block of each kind is made with the first
    // of its kind and kept for that moment; the next one made whole makes another. No block and no spare one either: as before the port.
    struct SpareBlock {
        std::atomic<DkMemBlock> block{nullptr};
        void keep(Deko3DDevice *device, uint32_t size, const char *what) {
            if (block.load(std::memory_order_acquire) || !Deko3DGetOptions().commandSpares)
                return;
            DkMemBlock made = device->makeBlock(size, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached, what), none = nullptr;
            if (made && !block.compare_exchange_strong(none, made, std::memory_order_acq_rel))
                device->destroyBlock(made);  // (another list's was first)
        }
        DkMemBlock take(const char *what) {
            DkMemBlock taken = block.exchange(nullptr, std::memory_order_acq_rel);
            static std::atomic<uint32_t> logged{0};
            if (logged.fetch_add(1, std::memory_order_relaxed) < 16)
                logf("%s: no memory for another block; %s (renut_deko3d_command_spares)", what, taken ? "the spare one taken" : "NOR A SPARE ONE");
            return taken;
        }
    };
    static SpareBlock g_spareCommands, g_spareTransient;

    // Port 1456 (host code round, 2026-12-27): what feeding a block does when it does more than take the next one of its list: a block
    // made, the cached kind (Deko3DOptions::cachedCommands), the dump.
    // (Port 2026: 'least' is what deko3d asked for. Null: not made; a cached block only, the uncached ones serve then.)
    [[gnu::noinline, gnu::cold]] DkMemBlock Deko3DCommandList::newCommandBlock(uint32_t want, uint32_t least, bool cached) {
        DkMemBlock block = cached ? device->makeBlock(want, DkMemBlockFlags_CpuCached | DkMemBlockFlags_GpuCached, "command memory (cached)")
                                  : device->makeBlock(want, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached, "command memory");
        if (block) {
            g_spareCommands.keep(device, SpareBlockSize, "command memory (spare)");
        } else if (Deko3DGetOptions().commandSpares) {  // port 2026
            if (cached)
                return nullptr;
            const uint32_t small = std::max(least, 64u << 10);
            if (small < want && (block = device->makeBlock(small, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached, "command memory (small)")))
                want = small;
            else if (least <= SpareBlockSize && (block = g_spareCommands.take("command memory")))
                want = SpareBlockSize;
        }
        // No line of it dirty from an earlier use of the memory (one written back later over the commands).
        if (cached && block)
            armDCacheFlush(dkMemBlockGetCpuAddr(block), want);
        (cached ? memoryCached : memory).push_back({block, want});
        if (!memoryCached.empty())
            firstCached = memoryCached[0].first;
        GetDeko3DStats().commandBytes += want;
        return block;
    }

    [[gnu::noinline]] void Deko3DCommandList::endCached() {
        if (cachedChunk)
            cachedWritten.push_back({cachedChunk, Deko3DCmdPos(cmd)});
        cleanCached();
    }

    // What the list wrote into cached blocks, to memory.
    void Deko3DCommandList::cleanCached() {
        for (const auto &[from, to] : cachedWritten) {
            if (to > from)
                armDCacheClean(from, size_t(to - from));
        }
        cachedWritten.clear();
        cachedChunk = nullptr;
    }

    // False: not the layout this reads; the block comes from the uncached ones, as from here on.
    [[gnu::noinline]] bool Deko3DCommandList::addCachedMemory(uint32_t want, uint32_t least, uint32_t slack) {
        if (cachedChunk)
            cachedWritten.push_back({cachedChunk, Deko3DCmdPos(cmd)});  // the block deko3d leaves, as written
        while (memoryCachedUsed < memoryCached.size() && memoryCached[memoryCachedUsed].second < want)
            memoryCachedUsed++;
        if (memoryCachedUsed == memoryCached.size() && !newCommandBlock(want, least, true) && memoryCachedUsed == memoryCached.size()) [[unlikely]] {
            // Port 2026: the rest of this list in uncached memory; what its cached blocks hold, to memory now.
            cleanCached();
            cachedList = false;
            emptyLines = false;
            return false;
        }
        DkMemBlock block = memoryCached[memoryCachedUsed].first;
        dkCmdBufAddMemory(cmd, block, 0, memoryCached[memoryCachedUsed].second - slack);
        memoryCachedUsed++;
        cachedChunk = static_cast<uint8_t *>(dkMemBlockGetCpuAddr(block));
        if (Deko3DCmdPos(cmd) == cachedChunk)
            return true;
        // Not the layout this reads: uncached from here on (nothing was written into the cached block; a block fed
        // with nothing pending in the one before replaces it).
        g_cachedCommandsBad = true;
        logf("cachedCommands: deko3d's command buffer layout is not the expected one; off");
        cleanCached();  // (what earlier blocks of this list hold, to memory now)
        cachedList = false;
        emptyLines = false;
        return false;
    }

    // pgr3-nx (diagnostic)
    [[gnu::noinline, gnu::cold]] void Deko3DCommandList::noteDumpBlock(DkMemBlock next) {
        if (dumpChunk)
            dumpWritten.push_back({dumpChunk, Deko3DCmdPos(cmd)});
        dumpChunk = next && g_dumpLists.load(std::memory_order_relaxed) > 0 ? static_cast<uint8_t *>(dkMemBlockGetCpuAddr(next)) : nullptr;
    }

    [[gnu::noinline]] void Deko3DCommandList::addMemory(size_t minimum) {
        // Port 774 (edge_of_time_nx, nfsmw-nx; Deko3DOptions::commandSlack): deko3d is told 256 bytes less than a block
        // holds, for the words its vertex buffer bind writes past what it reserved.
        const uint32_t slack = Deko3DGetOptions().commandSlack ? CommandBlockSlack : 0;
        const uint32_t least = alignUp(uint32_t(minimum + slack), DK_MEMBLOCK_ALIGNMENT), want = std::max(least, CommandBlockSize);
        if (cachedList && addCachedMemory(want, least, slack)) [[unlikely]]
            return;
        while (memoryUsed < memory.size() && memory[memoryUsed].second < least)  // (port 2026: a small one serves again)
            memoryUsed++;
        if (memoryUsed == memory.size()) [[unlikely]]
            newCommandBlock(want, least, false);
        const auto [block, size] = memory[memoryUsed++];
        if (dumpChunk || g_dumpLists.load(std::memory_order_relaxed) > 0) [[unlikely]]
            noteDumpBlock(block);
        dkCmdBufAddMemory(cmd, block, 0, size - slack);
    }

    // Port 1456: the block's two addresses kept while it is the one written (two calls and the list's entry at each dispatch).
    [[gnu::noinline, gnu::cold]] void Deko3DCommandList::nextTransientBlock() {
        if (transientCpu)
            transientBlock++;
        if (transientBlock == transient.size()) {
            DkMemBlock block = device->makeBlock(TransientBlockSize, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached, "transient data");
            if (block)
                g_spareTransient.keep(device, TransientBlockSize, "transient data (spare)");  // port 2026
            else if (Deko3DGetOptions().commandSpares)
                block = g_spareTransient.take("transient data");
            transient.push_back({block, TransientBlockSize});
        }
        transientCpu = static_cast<uint8_t *>(dkMemBlockGetCpuAddr(transient[transientBlock].first));
        transientGpu = dkMemBlockGetGpuAddr(transient[transientBlock].first);
        transientUsed = 0;
    }

    inline bool Deko3DCommandList::transientAlloc(uint32_t size, uint32_t alignment, void **cpu, DkGpuAddr *gpu) {
        if (size > TransientBlockSize)
            return false;
        if (!transientCpu || alignUp(transientUsed, alignment) + size > TransientBlockSize) [[unlikely]]
            nextTransientBlock();
        const uint32_t at = alignUp(transientUsed, alignment);
        *cpu = transientCpu + at;
        *gpu = transientGpu + at;
        transientUsed = at + size;
        return true;
    }

    static std::atomic<bool> g_sampleMaskUsed{false};  // a mask that leaves samples out was recorded once (Deko3DCommandList::sampleMaskFor)

    void Deko3DCommandList::begin() {
        // Port 1669 (host code round 2, 2026-12-27): a list comes round after a frame or two of others: its first lines, all written below, asked for
        // together while deko3d clears its buffer, and the object of its first block, which the vector named one miss later.
        for (uint32_t line = 0; line < 13; line++)
            __builtin_prefetch(reinterpret_cast<const char *>(this) + 64 * line, 1);
        if (firstCached) {
            __builtin_prefetch(reinterpret_cast<const char *>(firstCached) + 24);  // (its addresses and size: 24 to 63)
            __builtin_prefetch(reinterpret_cast<const char *>(firstCached) + 63);
        }
        // The application waited for this list's last submission (as Vulkan requires before a reset): its command and
        // transient memory is free again. dkCmdBufClear rewinds into the memory fed last, so the first block is fed
        // explicitly (SwitchWakerHD: deko3d 0.5.0's clear keeps the old position).
        Deko3DCmdBufClear(cmd);  // port 1200: with the control chunks deko3d would lose
        pendingBarrier = false;  // banjo-nx (2026-10-19): nothing held over from the list before
        pendingBarrierMode = DkBarrier_None;
        pendingBarrierInvalidate = 0;
        copyRunFenced = false;  // port 161
        sampleMaskSet = 0xFFFFFFFFu;  // port 166
        sampleMaskAsked = 0xFFFFu;
        srgbSet = 0xFFu;  // dmc_devil-nx (Deko3DOptions::srgbRegisterKept): unknown in a new list
        memoryUsed = 0;
        // banjo-nx (2026-11-21, cachedCommands): this list's kind of command memory, for all its blocks.
        memoryCachedUsed = 0;
        cachedList = Deko3DGetOptions().cachedCommands && !g_cachedCommandsBad;
        cachedChunk = nullptr;
        cachedWritten.clear();
        dumpWritten.clear();
        dumpChunk = nullptr;
        addMemory(0);
        ownWords = Deko3DGetOptions().ownWords && g_ownWordsProven;  // port 1661
        emptyLines = Deko3DGetOptions().emptyLines && ownWords && cachedList && g_linesOf64;  // port 1669
        // sasrt-nx (2026-11-08, Deko3DOptions::freshComputeConstants): InvalidateShaderCaches (0x369), Constant (bit 12).
        // sasrt-nx (2026-11-08): and the global-data cache (bit 4): the seeds read upload-ring addresses (CPU-written,
        // reused two frames on) with no barrier right before them (sasrt_gpu_seed_no_lead_wait).
        if (Deko3DGetOptions().freshComputeConstants) {
            const uint32_t word = (4u << 29) | (0x1010u << 16) | (0u << 13) | 0x369u;
            ownReplay(this, &word, 1);  // port 1665 (and below: a list's first words without calls)
        }
        transientBlock = 0;
        transientUsed = 0;
        transientCpu = nullptr;
        open = true;
        list = 0;

        graphicsPipeline = nullptr;
        computePipeline = nullptr;
        boundTargetsSerial = 0;  // sasrt-nx (2026-11-08, sameTargetsKept)
        workSinceFragmentWait = true;  // sasrt-nx (2026-11-08, leanBarrierSkip)
        nextDraw = kNextPlain;
        markOver = false;  // port 1998 (no pipeline is bound)
        condNext = nullptr;  // port 1174: the draws of the list before are settled (its GPU work is done)
        condDraws.listEnds();
        condUsed = 0;
        if (const uint8_t mode = Deko3DGetOptions().sampleMarkList; mode != g_sampleMarks.mode || g_sampleMarks.names) [[unlikely]]
            changeSampleMarks(mode);  // port 1660
        g_sampleMarks.textures = g_sampleMarks.mode != 1;
        dispatchSinceIdle = true;
        // Port 1662: not when a diagnostic changes what a pipeline binds, or the vertex state is held against what is bound (setPipelineByCalls).
        settleDraws = Deko3DGetOptions().settledDraws;  // port 1663
        clearKinds = !Deko3DGetOptions().sunkClears || g_deko3dAblate ? 0  // port 1664
                     : uint8_t(kClearMulti | (Deko3DGetOptions().sunkStencil ? kClearStencil : 0) | (Deko3DGetOptions().coveredClears ? kClearColour : 0));
        drawNews = kDrawNews;
        settledDraws = 0;
        stateWords = ownWords && Deko3DGetOptions().stateWords &&
                     !(uint32_t(Deko3DGetOptions().diagOpaqueBlendOff) | uint32_t(Deko3DGetOptions().vtxStateChecked) | (g_deko3dAblate & 0x2008u));
        boundState = 0;
        boundShaders[0] = boundShaders[1] = boundShaders[2] = kDeko3DShadersUnknown;  // banjo-nx (2026-10-28)
        std::fill(std::begin(boundGroups), std::end(boundGroups), 0);
        depthMark = 0;  // port 1976 (the first targets bound say it)
        boundVertex = 0;  // port 1662
        attribsSet = words::kAttribs;
        buffersSet = words::kBuffers;
        graphicsLayout = computeLayout = nullptr;
        boundImageSet = boundSamplerSet = 0;
        boundImageCount = boundSamplerCount = 0;
        graphicsUbo.valid = graphicsSsbo.valid = 0;  // port 1450 (Deko3DSlots)
        graphicsUbo.bound = graphicsSsbo.bound = 0;
        computeUbo.valid = computeSsbo.valid = 0;
        computeUboDirty = computeSsboDirty = true;
        computePushSize = 0;
        graphicsBuffersDirty = true;
        boundVtxValid = 0;  // banjo-nx (2026-10-26)
        if (Deko3DGetOptions().vtxStateChecked) {  // asura-nx
            boundVtxAttribCount = 0;
            boundVtxAttribValid = false;
            boundVtxBufStateCount = 0;
            boundVtxBufStateValid = false;
            drawVtxStrideMask = 0;
        }
        framebuffer = nullptr;
        sunkBound = sunkStencil = false;  // port 1289 (what is held stays with its texture)
        depthDirty = false;  // sasrt-nx (2026-10-21)
        viewportCount = scissorCount = 0;
        scissorSet = kScissorUnknown;  // port 1668
        indexAddress = 0;
        boundIndexFormat = DkIdxFormat_Uint16;
        boundRestart = 1;  // sasrt-nx (2026-10-30)
        boundTexCount[0] = boundTexCount[1] = boundTexCount[2] = 0;
        // Port 1130 (clos2-nx, jetstrike94's 5b8ebb1a6, 2026-12-26): Deko3DBindFragmentTextures' ids go with them. A list begun
        // again kept the ones of its last use (two frames old), and its first barrier's markBoundSampled wrote the epochs of
        // whatever texture those ids named: one freed meanwhile (targets made again at a new resolution), or a mark on a
        // texture this list never reads. Nothing is bound in a new list, so none is marked.
        extraFragTexCount = 0;
        texPipeline = nullptr;  // banjo-nx (2026-10-27)
        texLinesWritten = ~0u;
        sharedBase = 0;
        sharedSize = 0;
        sharedCpu = nullptr;
        sharedWords = nullptr;  // banjo-nx (2026-10-19)
        sharedWordsSize = 0;
        descriptorEpoch = 0;
        // NaN: the first setBlendConstant of the list always writes it.
        blendConstant[0] = blendConstant[1] = blendConstant[2] = blendConstant[3] = __builtin_nanf("");

        // The push constants' UBO, bound once for every graphics stage. The vertex fetch data's binding (15) is each
        // draw's own range (Deko3DBindFetchData).
        graphicsUbo.at[PushUboSlot] = {device->pushAddr, Deko3DDevice::PushSize};
        // banjo-nx (2026-10-19, GPU, txq): the texture size buffer, for the shaders whose usage has UBO bit 3.
        graphicsUbo.at[TexSizeUboSlot] = {device->texSizeAddr, Deko3DDevice::TexSizeSize};
        graphicsUbo.valid = 1u << PushUboSlot | 1u << TexSizeUboSlot;
        boundImageSetObj = nullptr;
        texSizeValid = 0;
        texSizeValidHi = 0;  // ssasr-nx (2026-12-01)
        // Whatever the GPU holds of descriptors and shader code from before is dropped.
        ownBarrier(this, DkBarrier_None, DkInvalidateFlags_Descriptors | DkInvalidateFlags_Shader);
        // sasrt-nx (2026-11-08, Deko3DOptions::tiledCache): on (or off again once it has been on: the A/B halves).
        {
            static bool everOn = false;
            const bool on = Deko3DGetOptions().tiledCache;
            if (on || everOn) {
                everOn = everOn || on;
                dkCmdBufTiledCacheOp(cmd, on ? DkTiledCacheOp_Enable : DkTiledCacheOp_Disable);
            }
        }
        if (relaxed(g_sampleMaskUsed)) [[unlikely]] {  // (the GPU keeps the last list's)
            sampleMaskSet = 0xFFFFu;
            dkCmdBufSetSampleMask(cmd, 0xFFFFu);
        }
        tilePass.StartList();  // port 1229
        if (const int clip = Deko3DGetOptions().userClipEnable; clip >= 0) {  // rr6-nx (2026-11-05): see Deko3DOptions
            ownRegister(this, 0x544u, uint32_t(clip));
            boundUserClip = clip;  // sasrt-nx (2026-11-08, sasrt_gpu_clip_spec)
        } else {
            boundUserClip = -1;
        }
        descriptorEpoch = currentEpoch();
        seenDescriptors = device->descriptorEpoch.load(std::memory_order_relaxed);  // banjo-nx (2026-10-28)
        seenCode = device->codeEpoch.load(std::memory_order_relaxed);
    }

    // Descriptors written and shader code loaded so far, as one number (flushDescriptorInvalidate).
    uint64_t Deko3DCommandList::currentEpoch() const {
        // banjo-nx (2026-10-27, render thread night): relaxed loads (two LDARs at every draw before). A code load bumps
        // codeEpoch before the variant is handed over under a lock, and descriptors are written before their texture is
        // published (or by this thread): the thread that draws with them has acquired that, so it reads the new epoch.
        return device->descriptorEpoch.load(std::memory_order_relaxed) ^ (device->codeEpoch.load(std::memory_order_relaxed) << 40);
    }

    [[gnu::noinline, gnu::cold]] void Deko3DCommandList::dumpList(uint8_t *dumpEnd) {
        if (g_dumpLists.load() <= 0)
            return;
        g_dumpLists.fetch_sub(1);
        dumpWritten.push_back({dumpChunk, dumpEnd});
        if (FILE *f = fopen(g_dumpPath, "ab")) {
            uint32_t words = 0;
            for (const auto &[from, to] : dumpWritten)
                words += uint32_t(to - from) / 4;
            fwrite(&words, 4, 1, f);
            for (const auto &[from, to] : dumpWritten) {
                std::vector<uint8_t> copy(from, to);
                fwrite(copy.data(), 1, copy.size(), f);
            }
            fclose(f);
        }
    }

    void Deko3DCommandList::end() {
        // Port 1174: the list may be submitted from here on: every draw that could still be left out stays.
        condNext = nullptr;
        condDraws.listEnds();
        // sasrt-nx (2026-10-21): the next list may read the depth target still bound here.
        // renut-ultimate (2026-11-08, depthResolveLazy): then it is decompressed there, when it moves to a read layout.
        if (Deko3DGetOptions().depthResolveLazy)
            deferBoundDepth();
        // sasrt-nx (2026-11-08, lazyDepthResolve): or its read does, in whichever list.
        if (depthDirty && framebuffer && lazyResolvable(framebuffer->depthTexture) && framebuffer->depthTexture->depthUnresolved)
            depthDirty = false;
        else
            resolveBoundDepth(false);
        flushBarriers();
        g_sampleMarks.Turn(nullptr);  // port 1660: the ids get their names while their set is there
        uint8_t *const dumpEnd = dumpChunk ? Deko3DCmdPos(cmd) : nullptr;
        list = dkCmdBufFinishList(cmd);
        if (g_census.lists > 0 || g_census.wait > 0) [[unlikely]]  // pgr3-nx (diagnostic)
            censusEndOfList();
        if (dumpChunk) [[unlikely]]  // pgr3-nx (diagnostic)
            dumpList(dumpEnd);
        // banjo-nx (2026-11-21, cachedCommands): every word the list wrote, to memory before any submission reads it.
        if (cachedList) [[unlikely]]
            endCached();
        open = false;
        if (Deko3DGetOptions().diagBarriers)
            bumpStat(GetDeko3DStats().diagListEnds);  // sasrt-nx (2026-11-08): the census
        if (g_deko3dTrace)
            Deko3DTraceToken("E");
        // banjo-nx (2026-10-19, render-thread proposal 13): this list's draws into the totals.
        Deko3DStats &st = GetDeko3DStats();
        countSettled();  // port 1663
        if (statDraws) {  // (port 1669: a list of copies has none of them)
            addStat(st.draws, statDraws);
            addStat(st.windowDraws, statWindowDraws);
            addStat(st.textureRuns, statTexRuns);
            addStat(st.textureSkips, statTexSkips);
            if (statStripRestarts)
                addStat(st.stripRestartDraws, statStripRestarts);
            statDraws = statWindowDraws = 0;
            statStripRestarts = 0;
            statTexRuns = statTexSkips = 0;
        }
    }

    inline bool Deko3DCommandList::descriptorsStand() const {
        return (relaxed(device->descriptorEpoch) ^ (relaxed(device->codeEpoch) << 40)) == descriptorEpoch;
    }
    // Port 1450: the test at every draw in line, its work a call.
    inline void Deko3DCommandList::flushDescriptorInvalidate() {
        // Descriptors the CPU wrote since this list last invalidated, or shader code loaded since: the GPU's caches of
        // them are dropped before the next draw or dispatch.
        // banjo-nx (2026-10-28, per-draw night): the two numbers read once (currentEpoch's form), and only the caches
        // whose contents changed dropped.
        const uint64_t d = relaxed(device->descriptorEpoch);
        const uint64_t c = relaxed(device->codeEpoch);
        if ((d ^ (c << 40)) != descriptorEpoch)
            dropDescriptorCaches(d, c);
    }
    void Deko3DFlushDescriptorInvalidate(Deko3DCommandList &list) { list.flushDescriptorInvalidate(); }

    [[gnu::noinline, gnu::cold]] static void noteDescriptorDrop(uint32_t flags) {
        if (Deko3DGetOptions().diagBarriers) {  // sasrt-nx (2026-11-08): the census
            if (flags & DkInvalidateFlags_Descriptors)
                Deko3DCommandList::bumpStat(GetDeko3DStats().diagDescInvalidates);
            if (flags & DkInvalidateFlags_Shader)
                Deko3DCommandList::bumpStat(GetDeko3DStats().diagCodeInvalidates);
        }
        if (g_deko3dTrace)
            Deko3DTraceToken("I");
    }

    [[gnu::noinline]] void Deko3DCommandList::dropDescriptorCaches(uint64_t d, uint64_t c) {
        uint32_t flags = (d != seenDescriptors ? uint32_t(DkInvalidateFlags_Descriptors) : 0u) |
                         (c != seenCode ? uint32_t(DkInvalidateFlags_Shader) : 0u);
        if (!flags)
            flags = DkInvalidateFlags_Descriptors | DkInvalidateFlags_Shader;
        descriptorEpoch = d ^ (c << 40);
        seenDescriptors = d;
        seenCode = c;
        flushBarriers();
        ownBarrier(this, DkBarrier_None, flags);
        if (uint32_t(Deko3DGetOptions().diagBarriers) | uint32_t(g_deko3dTrace)) [[unlikely]]
            noteDescriptorDrop(flags);
    }

    // Port 1451 (host code round, 2026-12-27): a barrier's layouts as one mask of bits: what the call asks for as a whole is read
    // from it, where five walks over the textures looked at each layout again.
    static constexpr uint32_t layoutBit(RenderTextureLayout l) { return 1u << uint32_t(l); }
    static constexpr uint32_t TargetLayouts = layoutBit(RenderTextureLayout::COLOR_WRITE) | layoutBit(RenderTextureLayout::DEPTH_WRITE);
    static constexpr uint32_t ShaderLayouts = layoutBit(RenderTextureLayout::SHADER_READ) | layoutBit(RenderTextureLayout::DEPTH_READ) |
                                              layoutBit(RenderTextureLayout::GENERAL);
    static constexpr uint32_t CopyLayouts = layoutBit(RenderTextureLayout::COPY_SOURCE) | layoutBit(RenderTextureLayout::COPY_DEST) |
                                            layoutBit(RenderTextureLayout::RESOLVE_SOURCE) | layoutBit(RenderTextureLayout::RESOLVE_DEST);
    static constexpr uint32_t ReadLayouts = ShaderLayouts | layoutBit(RenderTextureLayout::COPY_SOURCE) | layoutBit(RenderTextureLayout::RESOLVE_SOURCE);
    static constexpr uint32_t WriteLayouts = TargetLayouts | layoutBit(RenderTextureLayout::PRESENT);

    // sasrt-nx (2026-11-08, Deko3DOptions::diagBarriers): why, for the counts.
    [[gnu::noinline, gnu::cold]] static uint32_t barrierWhy(uint32_t layouts, RenderBarrierStages stages, uint32_t bufferBarriersCount) {
        uint32_t why = 0;
        if (layouts & ShaderLayouts)
            why |= Deko3DWhyRead;
        if (layouts & CopyLayouts)
            why |= Deko3DWhyCopy;
        if (layouts & layoutBit(RenderTextureLayout::COLOR_WRITE))
            why |= Deko3DWhyColor;
        if (layouts & layoutBit(RenderTextureLayout::DEPTH_WRITE))
            why |= Deko3DWhyDepth;
        if (layouts & ~(ShaderLayouts | CopyLayouts | TargetLayouts))
            why |= Deko3DWhyOther;
        if (bufferBarriersCount)
            why |= Deko3DWhyBuffer;
        if (stages & RenderBarrierStage::COMPUTE)
            why |= Deko3DWhyCompute;
        return why;
    }

    // Port 1451: the decompressions a barrier's moves ask for (Deko3DOptions::depthResolve), before it: called only when a
    // compressed image among its textures moves to be read, or a depth target to be written while a move alone marks it.
    [[gnu::noinline]] void Deko3DCommandList::resolveForBarriers(const RenderTextureBarrier *begin, const RenderTextureBarrier *end) {
        const Deko3DOptions &o = Deko3DGetOptions();
        // renut-ultimate (2026-11-08, depthResolveLazy): a target left for later is decompressed through its own view
        // when it moves to a read layout; the barrier recorded below orders the read after it.
        if (o.depthResolveLazy) {
            for (const RenderTextureBarrier *b = begin; b != end; ++b) {
                const Deko3DTexture *t = static_cast<const Deko3DTexture *>(b->texture);
                if (t && t->depthPending && (layoutBit(b->layout) & ReadLayouts))
                    resolvePendingDepth(t, true);
            }
        }
        if (framebuffer && framebuffer->hasDepth && framebuffer->depthCompressed) {
            for (const RenderTextureBarrier *b = begin; b != end; ++b) {
                const Deko3DTexture *t = static_cast<const Deko3DTexture *>(b->texture);
                if (!t || &t->image != framebuffer->depth.pImage)
                    continue;
                if (depthDirty && (layoutBit(b->layout) & ReadLayouts))
                    resolveBoundDepth(false);
                else if (b->layout == RenderTextureLayout::DEPTH_WRITE && !o.preciseDepthResolve)
                    depthDirty = true;  // sasrt-nx (2026-11-08): with preciseDepthResolve the draws that write mark it
            }
        }
        // sasrt-nx (2026-11-08, lazyDepthResolve): a written depth image not bound now, about to be read: decompressed
        // first (bound alone for it), before this barrier orders the read after it.
        if (o.lazyDepthResolve) {
            for (const RenderTextureBarrier *b = begin; b != end; ++b) {
                const Deko3DTexture *t = static_cast<const Deko3DTexture *>(b->texture);
                if (!t || !t->compressed || !t->depthUnresolved || !(t->desc.flags & RenderTextureFlag::DEPTH_TARGET) ||
                    !lazyResolvable(t))
                    continue;
                if (framebuffer && framebuffer->hasDepth && framebuffer->depthTexture == t)
                    continue;  // the bound one: the code above
                if (layoutBit(b->layout) & ReadLayouts)
                    resolveUnboundDepth(t);
            }
        }
    }

    // Port 1660: which textures were sampled (plume_deko3d_sample_marks.h). The barriers ask, after the texture's own epochs, which copies
    // and barriers write as before.
    [[gnu::noinline, gnu::cold]] static bool sampledCompared(const Deko3DTexture *t, bool sinceDrop, bool listed) {
        const SampleCheck &own = sampleCheck(t->markName());
        const bool marked = sinceDrop ? own.sampled == relaxed(g_deko3dTexDropEpoch) : own.used == relaxed(g_deko3dWaitEpoch);
        static uint32_t wrong = 0;
        if (marked != listed && !(sinceDrop ? g_sampleMarks.allRead : g_sampleMarks.allUsed) && wrong++ < 8)
            logf("renut_stage_sample_list 2: texture %u sampled since the last %s: %d on the list, %d by its mark", t->serial,
                 sinceDrop ? "drop" : "wait", int(listed), int(marked));
        return marked || listed;
    }
    [[gnu::noinline]] static bool sampledAnswer(const Deko3DTexture *t, bool sinceDrop) {
        const bool alias = t->aliasOf != nullptr;
        const uint32_t name = alias ? t->aliasOf->serial : t->serial;
        const bool listed = sinceDrop ? g_sampleMarks.Read(name, alias) : g_sampleMarks.Used(name, alias);
        return g_sampleMarks.mode == 2 ? sampledCompared(t, sinceDrop, listed) : listed;
    }
    static inline bool sampledSinceDrop(const Deko3DTexture *t) { return sampledAnswer(t, true); }
    static inline bool usedSinceWait(const Deko3DTexture *t) { return sampledAnswer(t, false); }

    static uint64_t g_marksUse = 0;  // port 1976: what sends a clear held back at the moment (Deko3DMarksLoss), where that is not a draw

    void Deko3DCommandList::barriers(RenderBarrierStages stages, const RenderBufferBarrier *bufferBarriers, uint32_t bufferBarriersCount, const RenderTextureBarrier *textureBarriers, uint32_t textureBarriersCount) {
        // Image layouts do not exist in deko3d: a barrier is an ordering of the GPU's work and an invalidation of its
        // caches. Rendering and compute before sampling: Fragments / Primitives with the texture cache dropped
        // (SwitchWakerHD's choices); the copy engine involved: Full (it waits for the copy engine too).
        // sasrt-nx (2026-10-21, Deko3DOptions::depthResolve): the bound depth target moving to a read layout is
        // decompressed first; the barrier recorded here then orders the read after it.
        // Moving back to DEPTH_WRITE (written again while still bound) makes it dirty again.
        // Port 1289: a target with clears not sent yet moving to anything but a target's layout: sent first; what follows here then
        // sees a depth written by them and orders the read after them.
        const Deko3DOptions &o = Deko3DGetOptions();
        uint32_t layouts = 0;
        bool compressed = false;
        for (uint32_t i = 0; i < textureBarriersCount; i++) {
            const uint32_t bit = layoutBit(textureBarriers[i].layout);
            layouts |= bit;
            const Deko3DTexture *t = static_cast<const Deko3DTexture *>(textureBarriers[i].texture);
            const bool held = t && t->hasSunkClears();
            if (bit & TargetLayouts) {
                if (held) [[unlikely]]
                    t->sunk->read = false;
                continue;
            }
            if (t) {
                // Port 1530: moved to be sampled and nothing else, the stencil's stay held if no view shows it.
                if (held) [[unlikely]] {
                    g_marksUse = Deko3DMarksLoss::Of(Deko3DMarksLoss::kBarrier, uint8_t(textureBarriers[i].layout));  // port 1976
                    sendSunkFor(t, bit == layoutBit(RenderTextureLayout::SHADER_READ) ? sunkKept(t) : 0u);
                    g_marksUse = 0;
                    t->sunk->read = true;
                }
                compressed |= t->compressed;
            }
        }
        // (Only a compressed depth image is ever dirty, pending or unresolved.)
        if (o.depthResolve && (compressed || ((layouts & layoutBit(RenderTextureLayout::DEPTH_WRITE)) && !o.preciseDepthResolve)))
            resolveForBarriers(textureBarriers, textureBarriers + textureBarriersCount);
        if (bufferBarriersCount)
            ++bufferWaits;  // sasrt-nx (2026-11-08, Deko3DBufferWaits)
        const uint64_t now = relaxed(g_deko3dWaitEpoch);
        uint32_t invalidate = 0;
        DkBarrier mode = DkBarrier_None;
        if (!(layouts & ~TargetLayouts)) {
            // Only moves into target layouts (or no texture at all).
            if (o.leanBarriers && bufferBarriersCount == 0 && textureBarriersCount > 0 &&
                !(stages & (RenderBarrierStage::COPY | RenderBarrierStage::COMPUTE))) {
                // sasrt-nx (2026-11-08, Deko3DOptions::trackedTargetWait; the third GPU round): none of their textures used since
                // the last fragment wait: nothing reads them while they are written. (Port 776: nor any image by a handle.)
                if (o.trackedTargetWait && relaxed(g_deko3dBindlessWaitEpoch) != now) {
                    uint32_t i = 0;
                    for (; i < textureBarriersCount; i++) {
                        const Deko3DTexture *t = static_cast<const Deko3DTexture *>(textureBarriers[i].texture);
                        if (!t || t->usedWaitEpoch == now || usedSinceWait(t))
                            break;
                    }
                    if (i == textureBarriersCount) {
                        bumpRound<43>();  // sasrt::gpu_round::kTargetWaitTracked
                        return;
                    }
                }
                // sasrt-nx (2026-11-08, Deko3DOptions::leanBarrierSkip): nothing to wait for.
                if (o.leanBarrierSkip && !workSinceFragmentWait) {
                    bumpRound<27>();
                    return;
                }
            }
        } else {
            const uint64_t dropped = relaxed(g_deko3dTexDropEpoch);
            // sasrt-nx (2026-11-08, Deko3DOptions::trackedImageInvalidate): only a texture sampled since the last drop can have
            // lines in the cache (port 776: any, when an image was sampled that could not be named).
            const bool dropAll = !o.trackedImageInvalidate || relaxed(g_deko3dBindlessDropEpoch) == dropped;
            for (uint32_t i = 0; i < textureBarriersCount; i++) {
                const uint32_t bit = layoutBit(textureBarriers[i].layout);
                if (bit & TargetLayouts)
                    continue;
                const Deko3DTexture *t = static_cast<const Deko3DTexture *>(textureBarriers[i].texture);
                // sasrt-nx (2026-11-08, Deko3DOptions::trackedTargetWait): copies, resolves and decompressions use their textures:
                // marked for the wait epoch (the next move into a target layout waits for them); kept whatever the options.
                if (t)
                    t->usedWaitEpoch = now;
                if (!(bit & ShaderLayouts))
                    continue;
                if (dropAll || !t || t->sampledEpoch == dropped || sampledSinceDrop(t)) {
                    invalidate = DkInvalidateFlags_Image;
                    mode = DkBarrier_Fragments;
                    continue;
                }
                bumpRound<42>();  // sasrt::gpu_round::kTexDropTracked: a read move without the drop
                // sasrt-nx (2026-11-08, Deko3DOptions::trackedReadWait): the wait only for a texture written since the last
                // wait, or with its drop due (which waits for the GPU's earlier work).
                if (!o.trackedReadWait || t->writtenWaitEpoch == now)
                    mode = DkBarrier_Fragments;
            }
        }
        if (layouts & ~(ShaderLayouts | CopyLayouts)) {
            mode = DkBarrier_Fragments;
            // banjo-nx (2026-10-19, Deko3DOptions::leanBarriers): written next, not read: no invalidation.
            if (!o.leanBarriers || (layouts & ~(ShaderLayouts | CopyLayouts | WriteLayouts)))
                invalidate = DkInvalidateFlags_Image;
        }
        if (bufferBarriersCount) {
            // sasrt-nx (2026-11-08, Deko3DOptions::dataOnlyInvalidate): the data caches, not the instruction cache.
            invalidate |= (o.dataOnlyInvalidate ? Deko3DDataInvalidate : uint32_t(DkInvalidateFlags_Shader)) | DkInvalidateFlags_Image;
            mode = DkBarrier_Primitives;
        }
        if (stages & RenderBarrierStage::COMPUTE)
            mode = DkBarrier_Primitives;
        const bool copyStage = (stages & RenderBarrierStage::COPY) != 0;
        if (copyStage || (layouts & CopyLayouts))
            mode = DkBarrier_Full;
        if (mode == DkBarrier_None) {
            if (textureBarriersCount) {
                // sasrt-nx (2026-11-08, Deko3DOptions::trackedReadWait): every move was a read move with nothing to wait for or
                // drop (any other move, a buffer barrier or a stage above gives a mode).
                bumpRound<44>();  // sasrt::gpu_round::kReadWaitTracked
                return;
            }
            mode = DkBarrier_Primitives;
        }
        uint32_t why = copyStage ? uint32_t(Deko3DWhyCopy) : 0u;
        if (o.diagBarriers) [[unlikely]]
            why |= barrierWhy(layouts, stages, bufferBarriersCount);
        if (o.mergeBarriers) {
            // banjo-nx (2026-10-19): held until the next command that does work (flushBarriers), merged with any
            // barrier recorded before then.
            holdBarrier(mode, invalidate, why);
            return;
        }
        pendingBarrierWhy = why;
        emitBarrier(mode, invalidate);
    }

    // Port 1451: a barrier into the pending one (Deko3DOptions::mergeBarriers). With none pending its mode is None and it
    // invalidates nothing (begin, emitBarrier).
    inline void Deko3DCommandList::holdBarrier(DkBarrier mode, uint32_t invalidate, uint32_t why) {
        pendingBarrierMode = std::max(pendingBarrierMode, mode);
        pendingBarrierInvalidate |= invalidate;
        pendingBarrierWhy = pendingBarrier ? (pendingBarrierWhy | why | Deko3DWhyMerged) : why;
        pendingBarrier = true;
    }

    // Port 1229 (plume_deko3d_tile_pass.h): a draw about to be recorded, any other command about to be.
    [[gnu::noinline]] void Deko3DCommandList::flushPending() {
        emitBarrier(pendingBarrierMode, pendingBarrierInvalidate);
    }
    [[gnu::noinline]] void Deko3DCommandList::flushTilesAndPending() {
        if (tilePass.on)
            endTiles();
        flushBarriersRaw();
    }

    void Deko3DCommandList::beginTiles() {
        if (!tilePass.Draw())
            return;
        if (tilePass.NewSize())
            dkCmdBufSetTileSize(cmd, tilePass.width, tilePass.height);
        dkCmdBufTiledCacheOp(cmd, DkTiledCacheOp_Enable);
        static std::atomic<bool> said{false};
        if (!said.exchange(true, std::memory_order_relaxed))
            logf("tiled caching: in passes with depth, from draw %u on (renut_deko3d_tiled_passes); the first: %ux%u, tiles of %ux%u",
                 Deko3DGetOptions().tiledPasses, framebuffer ? framebuffer->getWidth() : 0, framebuffer ? framebuffer->getHeight() : 0,
                 tilePass.width, tilePass.height);
    }

    void Deko3DCommandList::endTiles() {
        dkCmdBufTiledCacheOp(cmd, DkTiledCacheOp_Flush);
        dkCmdBufTiledCacheOp(cmd, DkTiledCacheOp_Disable);
        tilePass.on = false;
    }

    // Port 1451: a barrier's counts and its token in the trace, out of emitBarrier's way.
    [[gnu::noinline]] static void noteBarrier(DkBarrier mode, uint32_t invalidate, uint32_t why) {
        const uint32_t kind = mode == DkBarrier_Full ? 2 : mode == DkBarrier_Fragments ? 1 : 0;
        if (g_deko3dCounts) {  // banjo-nx (2026-11-20)
            // banjo-nx (2026-10-19): counted for the renderer's report (a load and a store: diagnostics).
            Deko3DStats &st = GetDeko3DStats();
            Deko3DCommandList::bumpStat(kind == 2 ? st.barriersFull : kind == 1 ? st.barriersFragments : st.barriersPrimitives);
            if (invalidate & DkInvalidateFlags_Image)
                Deko3DCommandList::bumpStat(st.barriersImageInvalidate);
            if (Deko3DGetOptions().diagBarriers)  // sasrt-nx (2026-11-08)
                Deko3DCommandList::bumpStat(st.barrierWhy[kind][why & 255]);
        }
        if (g_deko3dTrace) {
            static const char kWhy[] = "rcCdobkm";
            char t[16];
            uint32_t n = 0;
            t[n++] = 'B';
            t[n++] = mode == DkBarrier_Full ? 'X' : mode == DkBarrier_Fragments ? 'F' : mode == DkBarrier_Primitives ? 'P' : 'N';
            PLUME_FEW_TURNS
            for (uint32_t b = 0; b < 8; b++)
                if ((why >> b) & 1)
                    t[n++] = kWhy[b];
            if (invalidate & DkInvalidateFlags_Image)
                t[n++] = 'i';
            t[n] = 0;
            Deko3DTraceToken(t);
        }
    }

    [[gnu::noinline]] void Deko3DCommandList::emitBarrier(DkBarrier mode, uint32_t invalidate) {
        if (tilePass.on) [[unlikely]]  // port 1229
            endTiles();
        // sasrt-nx (2026-11-08, Deko3DOptions::tiledCache): the copy engine reads memory: the tiles flushed first.
        if (mode == DkBarrier_Full && Deko3DGetOptions().tiledCache) [[unlikely]]
            dkCmdBufTiledCacheOp(cmd, DkTiledCacheOp_Flush);
        if (uint32_t(g_deko3dCounts) | uint32_t(g_deko3dTrace))
            noteBarrier(mode, invalidate, pendingBarrierWhy);
        ownBarrier(this, mode, invalidate & ~(Deko3DDataInvalidate | Deko3DGlobalDataInvalidate));
        // sasrt-nx (2026-11-08, Deko3DOptions::trackedTargetWait): every wait for the fragments or more: a new wait epoch.
        // sasrt-nx (2026-11-08, Deko3DOptions::trackedImageInvalidate): a drop after the GPU's earlier work (a fragment
        // barrier's drop waits for idle, a primitives barrier waited): a new epoch; what is bound is sampled in it too.
        // sasrt-nx (2026-11-08): the epochs and marks are kept whatever the options (an A/B half switching one on
        // finds them current).
        if (mode >= DkBarrier_Fragments) {
            if (invalidate & DkInvalidateFlags_Image) {
                g_deko3dTexDropEpoch.store(relaxed(g_deko3dTexDropEpoch) + 1, std::memory_order_relaxed);
                g_sampleMarks.Dropped();  // port 1660
            } else {
                g_sampleMarks.Waited();
            }
            g_deko3dWaitEpoch.store(relaxed(g_deko3dWaitEpoch) + 1, std::memory_order_relaxed);
            markBoundSampled();
            // sasrt-nx (2026-11-08, Deko3DOptions::trackedReadWait): the bound targets are written in the new epoch too.
            markTargetsWritten();
        }
        // sasrt-nx (2026-11-08, Deko3DOptions::dataOnlyInvalidate): after the wait and deko3d's invalidations, the shaders'
        // data caches alone (an inline 3D method: InvalidateShaderCaches 0x369, GlobalData bit 4 | Constant bit 12);
        // nothing when the full shader invalidate is in the flags anyway.
        // sasrt-nx (2026-11-08, Deko3DBufferWait): the global-data cache alone when nothing above covers it.
        if ((invalidate & (Deko3DDataInvalidate | Deko3DGlobalDataInvalidate)) && !(invalidate & DkInvalidateFlags_Shader)) {
            const bool dataOnly = (invalidate & Deko3DDataInvalidate) != 0;
            if (dataOnly)
                bumpRound<8>();
            const uint32_t word = (4u << 29) | ((dataOnly ? 0x1010u : 0x0010u) << 16) | (0u << 13) | 0x369u;
            ownReplay(this, &word, 1);
        }
        pendingBarrier = false;
        pendingBarrierMode = DkBarrier_None;
        pendingBarrierInvalidate = 0;
        pendingBarrierWhy = 0;
        copyRunFenced = mode == DkBarrier_Full;  // port 161: see beforeBufferCopy
        // sasrt-nx (2026-11-08, leanBarrierSkip): a fragment barrier, a wait for idle or a full barrier: the fragments
        // recorded before it are done before anything after it.
        if (mode >= DkBarrier_Primitives)
            dispatchSinceIdle = false;
        if (mode >= DkBarrier_Fragments && !dispatchSinceIdle)
            workSinceFragmentWait = false;
    }

    void Deko3DCommandList::dispatch(uint32_t x, uint32_t y, uint32_t z) {
        if (!computePipeline || !computePipeline->valid)
            return;
        flushDescriptorInvalidate();
        // Compute jobs read their uniform data when they run, so the push constants go into fresh transient memory
        // per dispatch (not the graphics stages' pipelined UBO).
        if (computePushSize) {
            void *cpu;
            DkGpuAddr gpu;
            if (transientAlloc(DK_UNIFORM_BUF_ALIGNMENT, DK_UNIFORM_BUF_ALIGNMENT, &cpu, &gpu)) {
                // Port 1456: each byte once (it was cleared first; the memory is not cached: every store goes out).
                memcpy(cpu, computePush, computePushSize);
                memset(static_cast<uint8_t *>(cpu) + computePushSize, 0, DK_UNIFORM_BUF_ALIGNMENT - computePushSize);
                computeUbo.at[PushUboSlot] = {gpu, DK_UNIFORM_BUF_ALIGNMENT};
                computeUbo.valid |= 1u << PushUboSlot;
                computeUboDirty = true;
            }
        }
        // Port 1450: only the slots in the masks looked at, and each range given where it is.
        if (computeUboDirty) {
            for (uint32_t m = computePipeline->uboMask & computeUbo.valid; m; m &= m - 1) {
                const uint32_t s = uint32_t(__builtin_ctz(m));
                dkCmdBufBindUniformBuffers(cmd, DkStage_Compute, s, &computeUbo.at[s], 1);
            }
            computeUboDirty = false;
        }
        if (computeSsboDirty) {
            for (uint32_t m = computePipeline->ssboMask & computeSsbo.valid; m; m &= m - 1) {
                const uint32_t s = uint32_t(__builtin_ctz(m));
                dkCmdBufBindStorageBuffers(cmd, DkStage_Compute, s, &computeSsbo.at[s], 1);
            }
            computeSsboDirty = false;
        }
        flushBarriers();
        if (Deko3DGetOptions().diagBarriers)
            bumpStat(GetDeko3DStats().diagDispatches);  // sasrt-nx (2026-11-08): the census
        if (g_deko3dTrace)
            Deko3DTraceToken("X");
        dispatchSinceIdle = true;  // sasrt-nx (2026-11-08, leanBarrierSkip)
        workSinceFragmentWait = true;  // sasrt-nx (2026-11-08, leanBarrierSkip)
        if (computePipeline->textures) [[unlikely]]  // port 776 (port 1456: the words read where they are, not from a copy)
            noteBindless(reinterpret_cast<const uint32_t *>(computePush), computePushSize / 4, computePipeline->texturesUnknown);
        dkCmdBufDispatchCompute(cmd, x, y, z);
    }

    void Deko3DCommandList::traceRays(uint32_t, uint32_t, uint32_t, RenderBufferReference, const RenderShaderBindingGroupsInfo &) {}

    // The graphics stages' constant and storage buffers each shader reads, bound for the stages that read them when
    // they changed.
    inline void Deko3DCommandList::bindGraphicsBuffers() {
        statWindowDraws += (graphicsPipeline->ssboSlots & (Deko3DSlots::EachStage << AddressWindowSlot)) != 0;
        if (graphicsBuffersDirty)  // banjo-nx (2026-10-23, batch 6)
            bindChangedBuffers();
    }

    // Port 1450: what is left to bind is one mask of each kind (16 bits a stage), walked stage by stage in the order it was: the
    // uniform buffers of a stage, then its storage buffers.
    [[gnu::noinline]] void Deko3DCommandList::bindChangedBuffers() {
        const Deko3DGraphicsPipeline *const p = graphicsPipeline;
        graphicsBuffersDirty = false;
        uint64_t ubo = p->uboSlots & (graphicsUbo.valid * Deko3DSlots::EachStage) & ~graphicsUbo.bound;
        uint64_t ssbo = p->ssboSlots & (graphicsSsbo.valid * Deko3DSlots::EachStage) & ~graphicsSsbo.bound;
        graphicsUbo.bound |= ubo;
        graphicsSsbo.bound |= ssbo;
        for (const DkStage *stage = GraphicsStages; ubo | ssbo; ++stage, ubo >>= 16, ssbo >>= 16) {
            for (uint32_t m = uint32_t(ubo) & 0xFFFFu; m; m &= m - 1) {
                const uint32_t s = uint32_t(__builtin_ctz(m));
                if (uint32_t *const w = ownRoom(this, 5)) [[likely]]  // port 1665
                    words::Done(cmd, words::BindUniform(w, *stage, s, graphicsUbo.at[s].addr, graphicsUbo.at[s].size));
                else
                    dkCmdBufBindUniformBuffers(cmd, *stage, s, &graphicsUbo.at[s], 1);
            }
            for (uint32_t m = uint32_t(ssbo) & 0xFFFFu; m; m &= m - 1) {
                const uint32_t s = uint32_t(__builtin_ctz(m));
                if (uint32_t *const w = ownRoom(this, 6)) [[likely]]
                    words::Done(cmd, words::BindStorage(w, *stage, s, &graphicsSsbo.at[s]));
                else
                    dkCmdBufBindStorageBuffers(cmd, *stage, s, &graphicsSsbo.at[s], 1);
            }
        }
    }

    // Bound textures: each graphics stage's handles from the shared constants the draw has bound (UBO binding 2), read
    // where the CPU wrote them, bound when they differ from the last ones.
    static constexpr uint32_t SharedUboSlot = 2;

    static bool g_texSkip = true;  // banjo-nx (2026-10-27): Deko3DSetTextureSkip

    void Deko3DSetTextureSkip(bool on) {
        g_texSkip = on;
    }

    static bool g_markPrefetch = true;  // pgr4-nx (2026-12-10, A/B 602): Deko3DSetMarkPrefetch

    void Deko3DBlitScaled(RenderCommandList *cmd, const RenderTexture *dst, const RenderTexture *src, uint32_t srcW, uint32_t srcH,
                          uint32_t dstW, uint32_t dstH, bool linear) {
        static_cast<Deko3DCommandList *>(cmd)->blitScaled(dst, src, srcW, srcH, dstW, dstH, linear);
    }

    void Deko3DResolveLayer(RenderCommandList *cmd, const RenderTexture *dst, uint32_t layer, const RenderTexture *src) {
        static_cast<Deko3DCommandList *>(cmd)->resolveTextureLayer(dst, layer, src);
    }

    void Deko3DSetMarkPrefetch(bool on) {
        g_markPrefetch = on;
    }

    void Deko3DSharedLinesWritten(RenderCommandList *commandList, uint32_t lines) {
        if (commandList)
            static_cast<Deko3DCommandList *>(commandList)->texLinesWritten |= lines;
    }

    // sasrt-nx (2026-11-08, Deko3DOptions::trackedImageInvalidate): the texture-cache drops that waited for the GPU so far
    // (+ 1: epoch 0 is "never sampled"). Commands are recorded and submitted in one order on one queue.
    std::atomic<uint64_t> g_deko3dTexDropEpoch{1};
    // sasrt-nx (2026-11-08, Deko3DOptions::trackedTargetWait): the fragment waits (or stronger) recorded so far, + 1.
    std::atomic<uint64_t> g_deko3dWaitEpoch{1};
    std::atomic<uint64_t> g_deko3dBindlessWaitEpoch{0}, g_deko3dBindlessDropEpoch{0};  // port 776

    // Port 1174 (mf2_nx, MasaGratoR, 2026-12-26; plume_deko3d_cond.h).
    static bool g_condPoison = false;
    static uint32_t g_condNumbers = 0;  // the recording thread's (lists are recorded one after another)
    static std::atomic<uint64_t> g_condMade{0}, g_condLeftOut{0};
    static constexpr uint32_t CondEntries = DK_MEMBLOCK_ALIGNMENT / sizeof(DkDrawIndirectData);

    void Deko3DSetCondDrawPoison(bool on) { g_condPoison = on; }
    void Deko3DCondDrawStats(uint64_t &made, uint64_t &leftOut) {
        made = g_condMade.load(std::memory_order_relaxed);
        leftOut = g_condLeftOut.load(std::memory_order_relaxed);
    }

    void Deko3DCondDrawNext(RenderCommandList *commandList, const RenderTexture *image) {
        if (Deko3DCommandList *cl = static_cast<Deko3DCommandList *>(commandList)) {
            cl->condNext = static_cast<const Deko3DTexture *>(image);
            cl->drawNews = Deko3DCommandList::kDrawNews;  // port 1663
        }
    }

    void Deko3DCondDrawOverwritten(RenderCommandList *commandList, const RenderTexture *image) {
        if (Deko3DCommandList *cl = static_cast<Deko3DCommandList *>(commandList))
            cl->condOverwritten(static_cast<const Deko3DTexture *>(image));
    }

    int32_t Deko3DCommandList::condEntry(uint32_t vertexCount, uint32_t instanceCount, uint32_t startVertex, uint32_t startInstance) {
        const Deko3DTexture *t = std::exchange(condNext, nullptr);
        if (!t || !t->valid || t->aliasOf || t->rowAlias || !open || !framebuffer || condDraws.full() || condFailed)
            return -1;
        // Nothing but the image is written, and it is no texture this very draw (or a later one of its pass) has bound by hand.
        if (framebuffer->colorCount + (framebuffer->hasDepth ? 1u : 0u) != 1u ||
            (framebuffer->hasDepth ? framebuffer->depthTexture : framebuffer->colorTextures[0]) != t)
            return -1;
        PLUME_FEW_TURNS
        for (uint32_t k = 0; k < extraFragTexCount; k++) {
            if (!boundImageSetObj || extraFragTex[k] >= boundImageSetObj->imageTextures.size() ||
                boundImageSetObj->imageTextures[extraFragTex[k]] == t)
                return -1;
        }
        if (!condBlock) {
            condBlock = device->makeBlock(DK_MEMBLOCK_ALIGNMENT, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuUncached, "draw parameters");
            condFailed = !condBlock;
        }
        if (!condBlock || condUsed >= CondEntries)
            return -1;
        volatile DkDrawIndirectData *p = static_cast<DkDrawIndirectData *>(dkMemBlockGetCpuAddr(condBlock)) + condUsed;
        p->vertexCount = vertexCount;
        p->instanceCount = instanceCount;
        p->firstVertex = startVertex;
        p->firstInstance = startInstance;
        condNext = t;  // condMade's
        return int32_t(condUsed++);
    }

    void Deko3DCommandList::condMade(int32_t entry) {
        const Deko3DTexture *t = std::exchange(condNext, nullptr);
        condDraws.made(t->condDraw, uint32_t(entry), g_condNumbers);
        g_sampleMarks.textures = true;  // port 1660: every bind from here on asks whether it reads that image
        g_condMade.store(g_condMade.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
        // A handle bound before this draw is noted as read when it is bound, not at the draws after it: every one is bound,
        // and noted, again at the next draw that has any.
        boundTexCount[0] = boundTexCount[1] = boundTexCount[2] = 0;
        texPipeline = nullptr;
        drawNews = kDrawNews;  // port 1663
    }

    [[gnu::noinline]] void Deko3DCommandList::condOverwritten(const Deko3DTexture *t) {
        if (!t)
            return;
        const int32_t entry = condDraws.overwritten(t->condDraw);
        if (entry < 0 || !condBlock)
            return;
        if (g_condPoison) [[unlikely]] {  // a test: the draw stays, and its image is overwritten with what nobody draws
            const bool depth = (t->desc.flags & RenderTextureFlag::DEPTH_TARGET) != 0;
            const DkImageView view = t->defaultView();
            const DkImageView *colour = &view;
            flushBarriers();
            emitBarrier(DkBarrier_Full, DkInvalidateFlags_Image);
            dkCmdBufBindRenderTargets(cmd, depth ? nullptr : &colour, depth ? 0 : 1, depth ? &view : nullptr);
            boundTargetsSerial = 0;
            workSinceFragmentWait = true;
            setScissor(this, {0, 0, 16384, 16384});
            if (depth) {
                dkCmdBufClearDepthStencil(cmd, true, 0.0f, 0xFF, 0);
                if (t->compressed)
                    dkCmdBufResolveDepthValues(cmd);
            } else {
                dkCmdBufClearColorFloat(cmd, 0, DkColorMask_RGBA, 1.0f, 0.0f, 1.0f, 1.0f);
            }
            restoreScissors();
            emitBarrier(DkBarrier_Full, DkInvalidateFlags_Image);
            bindTargetsAgain();
        } else {
            volatile DkDrawIndirectData *p = static_cast<DkDrawIndirectData *>(dkMemBlockGetCpuAddr(condBlock)) + entry;
            p->instanceCount = 0;
        }
        g_condLeftOut.store(g_condLeftOut.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    }

    [[gnu::noinline]] void Deko3DCommandList::noteBindless(const uint32_t *words, uint32_t count, bool unknown) {
        const bool tracked = Deko3DGetOptions().bindlessTracked;
        if (unknown || !boundImageSetObj) {
            if (condDraws.count) [[unlikely]]  // port 1174: whatever the option says
                condDraws.readUnknown();
            if (tracked) {
                g_deko3dBindlessWaitEpoch.store(relaxed(g_deko3dWaitEpoch), std::memory_order_relaxed);
                g_deko3dBindlessDropEpoch.store(relaxed(g_deko3dTexDropEpoch), std::memory_order_relaxed);
            }
            return;
        }
        // A word that is something else (a small number) marks an image that nobody sampled: a wait or a drop too many.
        if (tracked || condDraws.count) {
            // Port 1660: the ones that can be an image's id, a list at a time.
            uint32_t ids[Deko3DSampleMarks::kAtOnce], n = 0;
            const uint32_t size = uint32_t(boundImageSetObj->imageTextures.size());
            PLUME_FEW_TURNS
            for (uint32_t i = 0; i < count; i++) {
                if (words[i] < size)
                    ids[n++] = words[i];
                if (n == Deko3DSampleMarks::kAtOnce || i + 1 == count)
                    markSampled(ids, std::exchange(n, 0u), ~0u);
            }
        }
    }


    // Port 1451: a whole list of ids by one call (each id was one, with the set, its table and the two epochs loaded again).
    // 'mask': the id's bits of a word (a handle has its sampler above them).
    // Port 1660: onto the list of what was sampled (plume_deko3d_sample_marks.h; at most kAtOnce ids); in the textures only when asked for.
    [[gnu::always_inline]] inline void Deko3DCommandList::markSampledHere(const uint32_t *ids, uint32_t count, uint32_t mask) {
        const Deko3DDescriptorSet *const set = boundImageSetObj;
        if (!set)
            return;
        if (g_sampleMarks.textures) [[unlikely]]
            markSampledTextures(set, ids, count, mask);
        if (g_sampleMarks.mode) [[likely]]
            g_sampleMarks.Note(set->imageNames, ids, count);
    }
    [[gnu::noinline]] void Deko3DCommandList::markSampled(const uint32_t *ids, uint32_t count, uint32_t mask) { markSampledHere(ids, count, mask); }

    [[gnu::noinline, gnu::cold]] void Deko3DCommandList::markSampledTextures(const Deko3DDescriptorSet *set, const uint32_t *ids, uint32_t count,
                                                                             uint32_t mask) {
        const Deko3DTexture *const *const table = set->imageTextures.data();
        const size_t size = set->imageTextures.size();
        const bool epochs = g_sampleMarks.mode == 0;  // (else only the draws that may be left out: port 1174)
        const uint64_t sampled = relaxed(g_deko3dTexDropEpoch);
        const uint64_t used = relaxed(g_deko3dWaitEpoch);
        // pgr4-nx (2026-12-10, core 3's host threads): each epoch written only when it is not that value already
        // (the line stays clean when the texture was marked in this epoch already). The same values.
        const auto mark = [sampled, used, epochs](const Deko3DTexture *t) {
            if (epochs && t->sampledEpoch != sampled)
                t->sampledEpoch = sampled;
            if (epochs && t->usedWaitEpoch != used)
                t->usedWaitEpoch = used;
            Deko3DCondDraws::read(t->condDraw);  // port 1174 (the same line)
        };
        for (const uint32_t *const end = ids + count; ids != end; ++ids) {
            const uint32_t id = *ids & mask;
            if (id >= size)
                continue;
            const Deko3DTexture *t = table[id];
            if (!t)
                continue;
            mark(t);
            if (t->aliasOf) [[unlikely]]  // ssasr-nx (2026-11-28, Deko3DRowAlias): its memory's own
                mark(t->aliasOf);
            if (g_sampleMarks.mode == 2) {
                sampleCheck(t->markName()) = {t->markName(), sampled, used};
                if (t->aliasOf)
                    sampleCheck(t->aliasOf->serial) = {t->aliasOf->serial, sampled, used};
            }
        }
    }

    void Deko3DCommandList::markTargetsWritten() {
        if (!framebuffer)
            return;
        const uint64_t now = relaxed(g_deko3dWaitEpoch);
        PLUME_FEW_TURNS
        for (uint32_t i = 0; i < framebuffer->colorCount; i++) {
            if (const Deko3DTexture *t = framebuffer->colorTextures[i])
                t->writtenWaitEpoch = now;
        }
        if (framebuffer->hasDepth && framebuffer->depthTexture)
            framebuffer->depthTexture->writtenWaitEpoch = now;
    }

    void Deko3DCommandList::markBoundSampled() {
        static_assert(sizeof(DkResHandle) == sizeof(uint32_t));
        for (int st = 0; st < 3; st++) {
            if (const uint32_t n = boundTexCount[st])  // (at most 32: bindTextures)
                markSampled(boundTex[st], n, 0xFFFFFu);
        }
        if (extraFragTexCount)
            markSampled(extraFragTex, extraFragTexCount, ~0u);
    }

    static uint32_t floatBits(float f) {
        uint32_t u;
        memcpy(&u, &f, sizeof(u));
        return u;
    }

    void Deko3DCommandList::bindTextures() {
        const Deko3DGraphicsPipeline *p = graphicsPipeline;
        if (!(graphicsUbo.valid & (1u << SharedUboSlot)))
            return;
        const DkGpuAddr addr = graphicsUbo.at[SharedUboSlot].addr;
        // banjo-nx (2026-10-27, render thread night): the words read from the renderer's copy, nothing they come from
        // changed since the last whole run (see texPipeline): the handles and sizes are those bound and pushed then.
        if (g_texSkip && sharedWords && p == texPipeline && !(texLinesWritten & p->texLines) &&
            texEpoch == descriptorEpoch && texImageSet == boundImageSetObj && texSharedAddr == addr) {
            ++statTexSkips;
            return;
        }
        bindTexturesNow(p, addr);
    }

    [[gnu::noinline, gnu::cold]] static void noSharedWords(DkGpuAddr addr) {
        static std::atomic<uint32_t> logged{0};
        if (logged.fetch_add(1) < 8)
            logf("bound textures: no buffer holds the shared constants at 0x%" PRIx64, addr);
    }

    // Port 1453 (host code round, 2026-12-27): bindings that name words past the end of the shared constants (they read 0 then): the
    // words there are, and bindings that find them, so that the loop over the usual ones tests no word's place.
    [[gnu::noinline, gnu::cold]] static void wordsWithin(const Deko3DShaderUsage::TexBinding *b, uint32_t n, const uint8_t *words, uint32_t limit,
                                                         Deko3DShaderUsage::TexBinding *to, uint32_t *values) {
        const auto value = [&](uint32_t word) {
            uint32_t v = 0;
            if (word + 4u <= limit)
                memcpy(&v, words + word, 4);
            return v;
        };
        for (uint32_t k = 0; k < n; k++) {
            const bool sampler = b[k].samplerWord != Deko3DShaderUsage::SamplerNone;
            values[2 * k] = value(b[k].textureWord);
            values[2 * k + 1] = sampler ? value(b[k].samplerWord) : 0u;
            to[k] = b[k];
            to[k].textureWord = uint16_t(8 * k);
            to[k].samplerWord = sampler ? uint16_t(8 * k + 4) : Deko3DShaderUsage::SamplerNone;
        }
    }

    // Port 1453: the entries of the texture size buffer that changed (bit k: entry base + k), out of the list's own copy of it, runs of
    // consecutive ones in one push (banjo-nx, 2026-10-28). They were gathered in an array of the stack first, by a piece of
    // code that stood in bindTextures seven times.
    [[gnu::noinline]] void Deko3DCommandList::pushTexSizes(uint32_t base, uint32_t changed) {
        while (changed) {
            const uint32_t first = uint32_t(__builtin_ctz(changed));
            const uint32_t count = uint32_t(__builtin_ctzll(~(uint64_t(changed) >> first)));
            Deko3DPushWords(this, device->texSizeAddr, Deko3DDevice::TexSizeSize, (base + first) * 16, count * 16, texSizeShadow[base + first]);
            changed &= changed + (1u << first);  // without that run
        }
    }

    // ssasr-nx (2026-12-01, the Sunshine Tour shader work; tools/deko3d_glsl_opt.py passes scaledsize and rcptab):
    // entry 64 + k for pixel binding k: its texel step's size at the draw's scale code (Deko3DTexelStepSize, from
    // the size the size buffer has and the binding's texture word; read only where render/draw.cpp found it
    // certain) and the GPU's reciprocals of it (Deko3DRcpTableBits), as floats; updated where they changed.
    [[gnu::noinline]] void Deko3DCommandList::pushTexelSteps(uint32_t mask, const Deko3DShaderUsage::TexBinding *bindings, const uint8_t *words,
                                                             uint32_t heights) {
        uint32_t changed = 0;
        for (; mask; mask &= mask - 1) {
            const uint32_t k = uint32_t(__builtin_ctz(mask));
            const uint32_t id = boundTex[2][k] & 0xFFFFFu;
            uint32_t dims[2] = {0, 0}, step[2], texture;
            if (boundImageSetObj && id < boundImageSetObj->imageSizes.size())
                memcpy(dims, boundImageSetObj->imageSizes[id].data(), sizeof(dims));
            memcpy(&texture, words + bindings[k].textureWord, 4);
            Deko3DTexelStepSize(dims[0], dims[1], (texture >> 26) & 7u, heights, step);
            const uint32_t entry[4] = {floatBits(float(step[0])), floatBits(float(step[1])), Deko3DRcpTableBits(step[0]), Deko3DRcpTableBits(step[1])};
            uint32_t(&shadow)[4] = texSizeShadow[64 + k];
            if (((texSizeValidHi >> k) & 1) && !memcmp(shadow, entry, sizeof(entry)))
                continue;
            memcpy(shadow, entry, sizeof(entry));
            changed |= 1u << k;
        }
        texSizeValidHi |= changed;
        pushTexSizes(64, changed);
    }

    [[gnu::noinline]] void Deko3DCommandList::bindTexturesNow(const Deko3DGraphicsPipeline *p, DkGpuAddr addr) {
        ++statTexRuns;
        // banjo-nx (2026-10-19, render-thread proposal 5): pushed shared constants: the renderer's copy.
        if (sharedWords) {
            sharedCpu = sharedWords;
            sharedBase = addr;
            sharedSize = sharedWordsSize;
        } else if (!sharedCpu || addr < sharedBase || addr >= sharedBase + sharedSize) {
            if (!device->findBuffer(addr, sharedBase, sharedSize, sharedCpu)) {
                sharedCpu = nullptr;
                noSharedWords(addr);
                return;
            }
        }
        const uint8_t *const words = sharedCpu + (addr - sharedBase);
        const uint32_t limit = uint32_t(sharedBase + sharedSize - addr);
        const Deko3DDescriptorSet *const set = boundImageSetObj;
        // pgr4-nx (2026-12-10, A/B 602): a handle that changes is marked sampled below (markSampled: its texture's
        // epochs, a line first touched there, one texture after another): its object asked for now, so those
        // misses overlap each other and the size work in between. A hint only.
        // (Port 1660: only when the textures are marked.)
        const uint32_t ahead = g_sampleMarks.textures && g_markPrefetch && set ? uint32_t(set->imageTextures.size()) : 0u;
        const Deko3DShaderUsage::TexBinding *next = p->texFirst;  // port 1667
        for (uint32_t st = 0; st < 3; st++) {
            const Deko3DShaderUsage::TexBinding *bindings = next;
            const uint32_t n = p->texCount[st];
            if (!n)
                continue;
            next += n;
            const uint8_t *from = words;
            uint32_t found[32 * sizeof(Deko3DShaderUsage::TexBinding) / 4], values[64];  // (written only when needed)
            if (p->texWordsEnd > limit) [[unlikely]] {
                Deko3DShaderUsage::TexBinding *const to = reinterpret_cast<Deko3DShaderUsage::TexBinding *>(found);
                wordsWithin(bindings, n, words, limit, to, values);
                bindings = to;
                from = reinterpret_cast<const uint8_t *>(values);
            }
            // The handles, straight into the list's record of them, and the first and the last that differ.
            DkResHandle *const bound = boundTex[st];
            uint32_t first = n, end = 0;
            for (uint32_t k = 0; k < n; k++) {
                const Deko3DShaderUsage::TexBinding &b = bindings[k];
                uint32_t texture, sampler = 0;
                memcpy(&texture, from + b.textureWord, 4);
                if (b.samplerWord != Deko3DShaderUsage::SamplerNone)
                    memcpy(&sampler, from + b.samplerWord, 4);
                const uint32_t id = texture & 0xFFFFFu;
                const DkResHandle handle = id | ((sampler & 0xFFF00000u) + b.samplerVariant);  // vivapinata-nx: the variant
                if (handle == bound[k])
                    continue;
                bound[k] = handle;
                first = std::min(first, k);
                end = k + 1;
                if (const uint32_t now = handle & 0xFFFFFu; now < ahead) {
                    if (const Deko3DTexture *t = set->imageTextures[now])
                        __builtin_prefetch(&t->sampledEpoch, 1);
                }
            }
            // banjo-nx (2026-10-19, GPU, txq): the sizes of the bindings the shader reads from the texture size
            // buffer (entry k for the pixel stage, 32 + k for the vertex stage), updated where they changed. Also when
            // the handles are the same: a descriptor slot may hold another texture now.
            const uint32_t within = 0xFFFFFFFFu >> (32 - n);
            if (uint32_t mask = p->txqMask[st] & within) {
                const uint32_t base = st == 2 ? 0u : 32u;
                const uint64_t valid = texSizeValid >> base;
                const std::array<uint32_t, 3> *const sizes = set ? set->imageSizes.data() : nullptr;
                const size_t sizeCount = set ? set->imageTextures.size() : 0;  // (as many: the set's constructor; its size is no division)
                uint32_t changed = 0;
                for (; mask; mask &= mask - 1) {
                    const uint32_t k = uint32_t(__builtin_ctz(mask));
                    const uint32_t id = bound[k] & 0xFFFFFu;
                    uint64_t size = 0, depth = 0, hadSize, hadDepth;
                    if (id < sizeCount) {
                        memcpy(&size, &sizes[id][0], 8);
                        depth = sizes[id][2];
                    }
                    uint32_t(&shadow)[4] = texSizeShadow[base + k];
                    memcpy(&hadSize, &shadow[0], 8);
                    memcpy(&hadDepth, &shadow[2], 8);
                    if (((valid >> k) & 1) && hadSize == size && hadDepth == depth)
                        continue;
                    memcpy(&shadow[0], &size, 8);
                    memcpy(&shadow[2], &depth, 8);
                    changed |= 1u << k;
                }
                if (changed) {
                    texSizeValid |= uint64_t(changed) << base;
                    pushTexSizes(base, changed);
                }
            }
            if (st == 2 && (p->tsxMask[2] & within)) {
                uint32_t heights = 0;
                if (1356u + 4u <= limit)
                    memcpy(&heights, words + 1356, 4);
                pushTexelSteps(p->tsxMask[2] & within, bindings, from, heights);
            }
            // banjo-nx (2026-10-28, per-draw night): with the stage's count as bound, only the handles from the first
            // to the last that differ (each bind is a selector, a no-op, a header and the handles into the driver
            // constant buffer; a draw changing one or two textures rewrote all of them). The buffer ends the same.
            if (n != boundTexCount[st]) {
                boundTexCount[st] = n;
                first = 0;
                end = n;
            }
            if (first >= end)
                continue;
            if (!(g_deko3dAblate & 2u)) [[likely]] {
                if (uint32_t *const w = ownRoom(this, end - first + 3)) [[likely]]  // port 1661
                    words::Done(cmd, words::BindTextures(w, GraphicsStages[st], first, bound + first, end - first));
                else
                    dkCmdBufBindTextures(cmd, GraphicsStages[st], first, bound + first, end - first);
            }
            // sasrt-nx (2026-11-08, Deko3DOptions::trackedImageInvalidate): the ones bound now are sampled in this epoch
            // (those bound before were marked at their bind or at the last drop). Kept whatever the options (an A/B half
            // switching one on finds the marks current).
            markSampledHere(bound + first, end - first, 0xFFFFFu);
            if (st == 2)
                extraFragTexCount = 0;  // the fragment stage bound whole: Deko3DBindFragmentTextures' ids replaced
        }
        // banjo-nx (2026-10-27): what this run read (only from the renderer's copy: a ring upload's words are elsewhere).
        if (sharedWords) {
            texPipeline = p;
            texEpoch = descriptorEpoch;
            texImageSet = set;
            texSharedAddr = addr;
            texLinesWritten = 0;
        } else {
            texPipeline = nullptr;
        }
    }

    inline void Deko3DCommandList::noteUserClip() {
        if (boundUserClip < 0)
            return;
        const int want = graphicsPipeline->noUserClip ? 0 : Deko3DGetOptions().userClipEnable;
        if (want == boundUserClip || want < 0) [[likely]]
            return;
        writeUserClip(want);
    }
    [[gnu::noinline]] void Deko3DCommandList::writeUserClip(int want) {
        ownRegister(this, 0x544u, uint32_t(want));
        boundUserClip = want;
    }

    // Port 1450 (host code round, 2026-12-27): the two draws. What only a diagnostic or a request for this one draw asks for (the
    // trace, the census, g_deko3dAblate, a checked or a discarded draw, one that may be left out later) was tested one by one at
    // every draw, among the draw's own code; now one test finds that there is any, and a function of its own records the draw
    // then, its words in the order they were.
    inline DkPrimitive Deko3DCommandList::takePrimitive() {
        // sasrt-nx (2026-11-08, sasrt_gpu_export_list_topology): Deko3DSetNextPrimitive's, once
        if (const uint32_t next = nextPrimitive) [[unlikely]] {
            nextPrimitive = 0;
            return DkPrimitive(next - 1);
        }
        return graphicsPipeline->primitive;
    }

    inline uint32_t Deko3DCommandList::noteDraw(const Deko3DGraphicsPipeline *p) {
        noteDepthWrite();  // sasrt-nx (2026-11-08, preciseDepthResolve)
        noteUserClip();  // sasrt-nx (2026-11-08, sasrt_gpu_clip_spec)
        workSinceFragmentWait = true;  // sasrt-nx (2026-11-08, leanBarrierSkip)
        if (p->textures) [[unlikely]]  // port 776
            noteBindless(pushWords, 64, p->texturesUnknown);
        ++statDraws;
        const uint32_t next = nextDraw;  // sasrt-nx (2026-11-08, sasrt_gpu_export_raster_discard); port 1538
        nextDraw = kNextPlain;
        return next;
    }

    // The rasterizer off or on again (sasrt_gpu_export_raster_discard).
    static void writeRasterizer(DkCmdBuf cmd, bool on) {
        const uint32_t word = (4u << 29) | (uint32_t(on) << 16) | (0u << 13) | 0x0DFu;
        dkCmdBufReplayCmds(cmd, &word, 1);
    }

    // Port 1538 (Deko3DNextDrawBehind): the depth test alone, and the pipeline's state again after the draw.
    [[gnu::noinline, gnu::cold]] static void writeDepthTest(Deko3DCommandList *cl, bool behind) {
        DkDepthStencilState test;
        dkDepthStencilStateDefaults(&test);  // (depth test on, stencil test off)
        test.depthWriteEnable = false;
        test.depthCompareOp = DkCompareOp_Less;
        if (!behind && cl->depthMark) {  // port 1976
            cl->boundGroups[5] = 0;
            return cl->bindMark();
        }
        dkCmdBufBindDepthStencilState(cl->cmd, behind ? &test : &cl->graphicsPipeline->depthStencil);
    }

    // Port 1978 (renut_taa_marks_shadows; Deko3DMarkCounts): the bound pipeline's draw with this stencil test instead of its own, with its colours or none.
    [[gnu::noinline, gnu::cold]] static void writeStencilTest(Deko3DCommandList *cl, const Deko3DStencilTest &t, bool colours) {
        const Deko3DGraphicsPipeline *const p = cl->graphicsPipeline;
        DkDepthStencilState s = p->depthStencil;
        s.stencilTestEnable = true;
        s.stencilFrontFailOp = s.stencilBackFailOp = DkStencilOp(t.fail);
        s.stencilFrontPassOp = s.stencilBackPassOp = DkStencilOp(t.pass);
        s.stencilFrontDepthFailOp = s.stencilBackDepthFailOp = DkStencilOp(t.depthFail);
        s.stencilFrontCompareOp = s.stencilBackCompareOp = DkCompareOp(t.compare);
        s.depthWriteEnable = t.depthWrite;  // (port 1998; the game's counting draws write none)
        dkCmdBufBindDepthStencilState(cl->cmd, &s);
        dkCmdBufSetStencil(cl->cmd, DkFace_FrontAndBack, t.writeMask, t.reference, t.readMask);
        const DkColorWriteState none{};
        if (p->colorWrite.masks)
            dkCmdBufBindColorWriteState(cl->cmd, colours ? &p->colorWrite : &none);
    }

    static bool Deko3DWithoutSeconds();
    template <class Draw> bool Deko3DCommandList::drawCounting(Draw &&draw, uint32_t count, uint32_t kind) {
        Deko3DMarkCounts::Plan plan;
        const Deko3DTexture *const t = countsTaken(plan);
        if (!t)
            return false;
        censusDraw(this, count, kind);  // (one row for both)
        const Deko3DGraphicsPipeline *const p = graphicsPipeline;
        const bool up = plan.kind == Deko3DMarkCounts::Plan::kUp, down = plan.kind == Deko3DMarkCounts::Plan::kDown;
        if ((up || (down && p->colorWrite.masks)) && !Deko3DWithoutSeconds()) {
            writeStencilTest(this, plan.first, down);
            draw();
        }
        writeStencilTest(this, plan.then, !down);
        draw();
        dkCmdBufBindDepthStencilState(cmd, &p->depthStencil);  // (as boundGroups still says)
        dkCmdBufSetStencil(cmd, DkFace_FrontAndBack, p->stencilWriteMask, p->stencilReference, p->stencilReadMask);
        if (down && p->colorWrite.masks)
            dkCmdBufBindColorWriteState(cmd, &p->colorWrite);
        t->counts.Drawn(plan, nextCounts & Deko3DMarkCounts::kTriangles,  // (everywhere in the colour target: is that all of the depth?)
                        (nextCounts & Deko3DMarkCounts::kEverywhere) && (sampleMaskSet & 1u) && framebuffer->reachWidth >= t->desc.width &&
                            framebuffer->reachHeight >= t->desc.height, (nextCounts & Deko3DMarkCounts::kEverywhere) != 0);
        censusAfter(this);
        return true;
    }

    // Port 1998 (renut_taa_marks_over; Deko3DMarkCounts::Over): a draw that writes depth where the game's counts may be. false: it goes as any other,
    // because it writes no depth, or because it cannot be made more than once and the marks are given up for it.
    template <class Draw> bool Deko3DCommandList::drawOver(Draw &&draw, uint32_t count, uint32_t kind, uint32_t next) {
        if (next == kNextDiscarded || next == kNextBehind)
            return false;
        const Deko3DGraphicsPipeline *const p = graphicsPipeline;
        const Deko3DTexture *const t = framebuffer->depthTexture;
        const uint32_t number = depthMark - 1u;
        const uint32_t why = next == kNextIndirect || condNext || g_deko3dAblate                  ? 1
                             : markAlone                                                          ? 2
                             : number && Deko3DGetOptions().marksOver < 2                         ? 3
                             : t->counts.overs >= Deko3DMarkCounts::kMostOvers                    ? 4
                                                                                                  : 0;
        if (why) {
            loseOver(t, why);
            return false;
        }
        ++t->counts.overs;
        censusDraw(this, count, kind);  // (one row for all)
        for (uint32_t part = 0; part < Deko3DMarkCounts::OverParts(number); part++) {
            writeStencilTest(this, Deko3DMarkCounts::Over(part, uint8_t(number), p->depthStencil.depthTestEnable), false);
            draw();
        }
        dkCmdBufBindDepthStencilState(cmd, &p->depthStencil);  // (as boundGroups still says)
        boundGroups[6] = 0;
        boundState = 0;
        if (p->colorWrite.masks)
            dkCmdBufBindColorWriteState(cmd, &p->colorWrite);
        draw();
        censusAfter(this);
        return true;
    }

    [[gnu::noinline]] static void drawOther(Deko3DCommandList *cl, DkPrimitive prim, uint32_t next, uint32_t vertexCount, uint32_t instanceCount,
                                            uint32_t startVertex, uint32_t startInstance) {
        const DkCmdBuf cmd = cl->cmd;
        if (next == Deko3DCommandList::kNextCounts &&  // port 1978
            cl->drawCounting([&] { dkCmdBufDraw(cmd, prim, vertexCount, instanceCount, startVertex, startInstance); }, vertexCount, 0))
            return;
        if (cl->markOver) {  // port 1998
            cl->nextDraw = Deko3DCommandList::kNextOver;  // (the one after this as well, until another pipeline or target is bound)
            if (cl->drawOver([&] { dkCmdBufDraw(cmd, prim, vertexCount, instanceCount, startVertex, startInstance); }, vertexCount, 0, next))
                return;
        }
        const bool discard = next == Deko3DCommandList::kNextDiscarded, behind = next == Deko3DCommandList::kNextBehind;
        if (behind)
            writeDepthTest(cl, true);
        if (g_deko3dTrace)
            Deko3DTraceToken("D");
        if (discard)
            writeRasterizer(cmd, false);
        censusDraw(cl, vertexCount, 0);  // pgr3-nx (diagnostic)
        // Port 1174 (mf2_nx): a draw that may be left out later (Deko3DCondDrawNext).
        if (const int32_t entry = cl->condNext && !discard && next != Deko3DCommandList::kNextIndirect ? cl->condEntry(vertexCount, instanceCount, startVertex, startInstance) : -1; entry >= 0) {
            dkCmdBufDrawIndirect(cmd, prim, dkMemBlockGetGpuAddr(cl->condBlock) + uint32_t(entry) * sizeof(DkDrawIndirectData));
            cl->condMade(entry);
        } else if (next == Deko3DCommandList::kNextIndirect) {  // port 2060
            dkCmdBufDrawIndirect(cmd, prim, cl->nextIndirect);
        } else {
            dkCmdBufDraw(cmd, prim, vertexCount, instanceCount, startVertex, startInstance);
        }
        censusAfter(cl);
        if (discard)
            writeRasterizer(cmd, true);
        if (behind)
            writeDepthTest(cl, false);
    }

    [[gnu::noinline, gnu::cold]] static void drawIndexedOther(Deko3DCommandList *cl, DkPrimitive prim, uint32_t next, uint32_t indexCount,
                                                              uint32_t instanceCount, uint32_t startIndex, int32_t baseVertex, uint32_t startInstance) {
        const DkCmdBuf cmd = cl->cmd;
        const uint32_t ablate = g_deko3dAblate;
        if (next == Deko3DCommandList::kNextCounts &&  // port 1978
            cl->drawCounting([&] {
                dkCmdBufDrawIndexed(cmd, prim, indexCount, instanceCount, startIndex, baseVertex, startInstance == Deko3DCheckedDraw ? 0u : startInstance);
            }, indexCount, 1))
            return;
        if (cl->markOver) {  // port 1998
            cl->nextDraw = Deko3DCommandList::kNextOver;
            if (cl->drawOver([&] {
                    dkCmdBufDrawIndexed(cmd, prim, indexCount, instanceCount, startIndex, baseVertex, startInstance == Deko3DCheckedDraw ? 0u : startInstance);
                }, indexCount, 1, next))
                return;
        }
        const bool discard = next == Deko3DCommandList::kNextDiscarded || (ablate & 0x1000u), behind = next == Deko3DCommandList::kNextBehind;
        if (behind)
            writeDepthTest(cl, true);
        if (g_deko3dTrace)
            Deko3DTraceToken("D");
        if (discard)
            writeRasterizer(cmd, false);
        if (ablate & 0x10000u)  // pgr3-nx (diagnostic): one triangle a draw, whichever path recorded it
            indexCount = std::min(indexCount, 3u);
        uint32_t checked = ~0u;
        if (startInstance == Deko3DCheckedDraw) {  // pgr3-nx (pgr3_diag_view_cull)
            startInstance = 0;
            checked = checkedBegin(cl);
        }
        censusDraw(cl, indexCount, 1);  // pgr3-nx (diagnostic)
        if (!(ablate & 16u))
            dkCmdBufDrawIndexed(cmd, prim, indexCount, instanceCount, (ablate & 0x300u) ? 0u : startIndex, baseVertex, startInstance);
        censusAfter(cl);
        if (checked != ~0u)
            dkCmdBufReportCounter(cmd, DkCounter_ClipperOutputPrimitives, dkMemBlockGetGpuAddr(g_checkedBlock) + checked * 32 + 16);
        if (ablate & 0x8000u)
            dkCmdBufDrawIndexed(cmd, prim, indexCount, instanceCount, startIndex, baseVertex, startInstance);
        if (discard)
            writeRasterizer(cmd, true);
        if (behind)
            writeDepthTest(cl, false);
    }

    // Port 1663 (host code round 2, 2026-12-27; Deko3DOptions::settledDraws): most draws follow one with the same pipeline, targets,
    // descriptors and buffer slots: only their vertices, indices and pushed constants are others. Each asked the same fifteen
    // questions of the list, the pipeline and the targets again (is a barrier held, is a clear held, which restart index, does it
    // write depth, which clip planes, a diagnostic ...). Now a draw that was prepared notes that nothing is left to ask (settleDraw), and
    // whatever changes one of the answers takes that back (drawNews, or a flag next to it): the next draw reads the eight flags as one
    // number. What still is asked: descriptors written since, the lines of the constants its texture handles come from.
    static constexpr uint8_t kSettledWindow = 1, kSettledTextures = 2, kSettledStrip = 4;

    inline uint32_t Deko3DCommandList::wantedRestart(DkPrimitive prim) const {
        // sasrt-nx (2026-10-30, Deko3DOptions::stripRestart): a strip cut at the all-ones index, as on Vulkan.
        static_assert(DkIdxFormat_Uint8 == 0 && DkIdxFormat_Uint16 == 1 && DkIdxFormat_Uint32 == 2);
        return (prim == DkPrimitive_TriangleStrip || prim == DkPrimitive_LineStrip) && Deko3DGetOptions().stripRestart
                   ? 0xFFFFFFFFu >> (32u - (8u << boundIndexFormat)) : 0u;
    }

    // The settled draws since the last one that was prepared, into the list's counts: as each would have counted itself.
    void Deko3DCommandList::countSettled() {
        const uint32_t n = settledDraws;
        if (!n)
            return;
        settledDraws = 0;
        statDraws += n;
        if (settledCounts & kSettledWindow)
            statWindowDraws += n;
        if (settledCounts & kSettledTextures)
            statTexSkips += n;  // (less those that ran: settledTextures)
        if (settledCounts & kSettledStrip)
            statStripRestarts += n;
        addStat(GetDeko3DStats().settledDraws, n);
    }

    // After a draw's preparation: whether the next one needs none.
    inline void Deko3DCommandList::settleDraw(const Deko3DGraphicsPipeline *p) {
        if (!settleDraws)
            return;
        const uint32_t restart = wantedRestart(p->primitive);
        // (g_deko3dAblate's bits that change a draw or its textures; sunkBound: a clear that stays held at each draw is counted by it.)
        if (uint32_t(restart != boundRestart) | tilePass.left | uint32_t(p->textures) | uint32_t(condNext != nullptr) | nextPrimitive |
            uint32_t(g_deko3dTrace) | (g_deko3dAblate & 0x19312u) | uint32_t(g_census.lists > 0) | uint32_t(!ownWords)) [[unlikely]]
            return;
        uint32_t lines = 0;
        uint8_t counts = (p->ssboSlots & (Deko3DSlots::EachStage << AddressWindowSlot)) != 0 ? kSettledWindow : 0;
        if (p->boundTextures) {
            // (bindTextures' own test, of what it has just run or skipped with.)
            if (!g_texSkip || !sharedWords || texPipeline != p || texEpoch != descriptorEpoch || texImageSet != boundImageSetObj)
                return;
            lines = p->texLines;
            counts |= kSettledTextures;
        }
        if (restart)
            counts |= kSettledStrip;
        settledTexLines = lines;
        settledPrim = p->primitive;
        settledCounts = counts;
        drawNews = settleDraws == 2 ? kDrawChecked : kDrawSettled;
    }

    // Deko3DOptions::settledDraws 2: a draw that would not have been prepared: is there anything its preparation would do?
    [[gnu::noinline, gnu::cold]] void Deko3DCommandList::checkSettled(const Deko3DGraphicsPipeline *p) {
        drawNews = kDrawSettled;
        if (!settled() || !descriptorsStand())
            return;  // (something else says so)
        const bool depth = framebuffer && framebuffer->depthCompressed && p->writesDepthStencil;
        const int clip = p->noUserClip ? 0 : Deko3DGetOptions().userClipEnable;
        const bool textures = p->boundTextures && !(texLinesWritten & p->texLines) &&
                              !(sharedWords && p == texPipeline && texEpoch == descriptorEpoch && texImageSet == boundImageSetObj &&
                                (graphicsUbo.valid & (1u << SharedUboSlot)) && texSharedAddr == graphicsUbo.at[SharedUboSlot].addr);
        const uint32_t wrong = uint32_t(!p->valid) | uint32_t(settledPrim != p->primitive) << 1 | uint32_t(settledTexLines != (p->boundTextures ? p->texLines : 0)) << 2 |
                               uint32_t(depth && !depthDirty) << 3 |
                               uint32_t(depth && framebuffer->depthTexture && !framebuffer->depthTexture->depthUnresolved) << 4 |
                               uint32_t(boundUserClip >= 0 && clip >= 0 && clip != boundUserClip) << 5 |
                               uint32_t(wantedRestart(p->primitive) != boundRestart) << 6 | uint32_t(textures) << 7 |
                               uint32_t(nextPrimitive | tilePass.left | uint32_t(condNext != nullptr)) << 8;
        addStat(GetDeko3DStats().settledDraws);
        if (!wrong)
            return;
        addStat(GetDeko3DStats().settledWrong);
        static std::atomic<uint32_t> logged{0};
        if (logged.fetch_add(1) < 16)
            logf("settled draws: a draw taken as settled is not (0x%x, pipeline %s)", wrong, p->name.c_str());
    }

    // The constants a settled draw's texture handles come from were written: they are made again.
    [[gnu::noinline]] void Deko3DCommandList::settledTextures() {
        --statTexSkips;
        bindTexturesNow(graphicsPipeline, texSharedAddr);
    }

    void Deko3DCommandList::drawInstanced(uint32_t vertexCount, uint32_t instanceCount, uint32_t startVertex, uint32_t startInstance) {
        if (settled() && descriptorsStand()) [[likely]] {
            if (texLinesWritten & settledTexLines)
                settledTextures();
            if (uint32_t *const w = words::Room(cmd, 7)) [[likely]] {
                ++settledDraws;
                if (settledCounts & kSettledStrip) [[unlikely]]
                    --statStripRestarts;  // (countSettled adds it: only a draw with indices is one)
                return words::Done(cmd, words::Draw(w, settledPrim, vertexCount, instanceCount, startVertex, startInstance));
            }
        }
        drawPrepared(vertexCount, instanceCount, startVertex, startInstance);
    }

    [[gnu::noinline]] void Deko3DCommandList::drawPrepared(uint32_t vertexCount, uint32_t instanceCount, uint32_t startVertex, uint32_t startInstance) {
        const Deko3DGraphicsPipeline *const p = graphicsPipeline;
        if (!p || !p->valid) [[unlikely]] {
            if (nextDraw == kNextIndirect)  // port 2060: a draw left out takes its numbers' address with it (the next one is not theirs)
                nextDraw = kNextPlain;
            return;
        }
        countSettled();
        if (drawNews == kDrawChecked) [[unlikely]]
            checkSettled(p);
        drawNews = kDrawNews;  // (until settleDraw)
        flushDescriptorInvalidate();
        bindGraphicsBuffers();
        if (p->boundTextures)
            bindTextures();
        flushBarriersForDraw();  // port 1229
        const uint32_t next = noteDraw(p);
        const DkPrimitive prim = takePrimitive();
        if (next | uint32_t(g_deko3dTrace) | uint32_t(g_census.lists > 0) | uint32_t(condNext != nullptr)) [[unlikely]]
            return drawOther(this, prim, next, vertexCount, instanceCount, startVertex, startInstance);
        settleDraw(p);
        if (uint32_t *const w = ownRoom(this, 7)) [[likely]]  // port 1661
            return words::Done(cmd, words::Draw(w, prim, vertexCount, instanceCount, startVertex, startInstance));
        dkCmdBufDraw(cmd, prim, vertexCount, instanceCount, startVertex, startInstance);
    }

    void Deko3DCommandList::drawIndexedInstanced(uint32_t indexCount, uint32_t instanceCount, uint32_t startIndex, int32_t baseVertex, uint32_t startInstance) {
        if (settled() && descriptorsStand() && indexAddress && startInstance != Deko3DCheckedDraw) [[likely]] {
            if (texLinesWritten & settledTexLines)
                settledTextures();
            if (uint32_t *const w = words::Room(cmd, 8)) [[likely]] {
                ++settledDraws;
                return words::Done(cmd, words::DrawIndexed(w, settledPrim, indexCount, instanceCount, startIndex, baseVertex, startInstance));
            }
        }
        drawIndexedPrepared(indexCount, instanceCount, startIndex, baseVertex, startInstance);
    }

    [[gnu::noinline]] void Deko3DCommandList::drawIndexedPrepared(uint32_t indexCount, uint32_t instanceCount, uint32_t startIndex, int32_t baseVertex,
                                                                  uint32_t startInstance) {
        const Deko3DGraphicsPipeline *const p = graphicsPipeline;
        if (!p || !p->valid || !indexAddress)
            return;
        countSettled();
        if (drawNews == kDrawChecked) [[unlikely]]
            checkSettled(p);
        drawNews = kDrawNews;  // (until settleDraw)
        flushDescriptorInvalidate();
        bindGraphicsBuffers();
        if (p->boundTextures)
            bindTextures();
        flushBarriersForDraw();  // port 1229
        const DkPrimitive prim = takePrimitive();
        const uint32_t restart = wantedRestart(prim);
        statStripRestarts += restart != 0;
        if (restart != boundRestart) {
            boundRestart = restart;
            dkCmdBufSetPrimitiveRestart(cmd, restart != 0, restart);
        }
        const uint32_t next = noteDraw(p);
        // (g_deko3dAblate's bits that change an indexed draw.)
        if (next | uint32_t(g_deko3dTrace) | (g_deko3dAblate & 0x19310u) | uint32_t(g_census.lists > 0) |
            uint32_t(startInstance == Deko3DCheckedDraw)) [[unlikely]]
            return drawIndexedOther(this, prim, next, indexCount, instanceCount, startIndex, baseVertex, startInstance);
        settleDraw(p);
        if (uint32_t *const w = ownRoom(this, 8)) [[likely]]  // port 1661
            return words::Done(cmd, words::DrawIndexed(w, prim, indexCount, instanceCount, startIndex, baseVertex, startInstance));
        dkCmdBufDrawIndexed(cmd, prim, indexCount, instanceCount, startIndex, baseVertex, startInstance);
    }

    // Asked for before they are read.
    static inline void fetchLines(const void *from, size_t bytes) {
        const char *c = static_cast<const char *>(from);
        for (size_t at = 0; at < bytes; at += 64)
            __builtin_prefetch(c + at);
        __builtin_prefetch(c + bytes - 1);
    }

    // Port 1452 (host code round, 2026-12-27): what the diagnostics of g_deko3dAblate change of a pipeline's bind, out of its way.
    // Bit 0x4000 (pgr3-nx): the vertex shader before kept where neither it nor this one reads memory by address (the one bound
    // is then the one of the pipeline before, which is asked itself; a variable kept it, written at every bind of every game).
    // Bit 0x40: the pixel shader before kept.
    [[gnu::noinline, gnu::cold]] void Deko3DCommandList::ablateShaders(const Deko3DGraphicsPipeline *p, const Deko3DGraphicsPipeline *before,
                                                                       const DkShader *(&want)[3]) {
        const auto noMemory = [](const Deko3DGraphicsPipeline *q) { return !(q->ssboSlots & 0xFFFFu) && !q->stageShaders[1] && q->attribCount; };
        const bool known = boundShaders[0] != kDeko3DShadersUnknown;
        if ((g_deko3dAblate & 0x4000u) && known && boundShaders[0] && before && noMemory(before) && noMemory(p))
            want[0] = boundShaders[0];
        if ((g_deko3dAblate & 0x40u) && known && boundShaders[2] && want[2])
            want[2] = boundShaders[2];
    }

    // pgr3-nx (diagnostic, g_deko3dAblate's 0x2000): the first two attributes fetched, the others constants.
    [[gnu::noinline, gnu::cold]] static uint32_t firstTwo(uint32_t attribs) {
        const uint32_t rest = attribs & (attribs - 1);
        return attribs & ~(rest & (rest - 1));
    }

    void Deko3DCommandList::setPipeline(const RenderPipeline *pipeline) {
        const Deko3DPipeline *base = static_cast<const Deko3DPipeline *>(pipeline);
        if (base == nullptr)
            return;
        if (base->type == Deko3DPipeline::Type::Compute) {
            const Deko3DComputePipeline *p = static_cast<const Deko3DComputePipeline *>(base);
            if (p != computePipeline && p->valid) {
                dkCmdBufBindShaders(cmd, DkStageFlag_Compute, &p->shader, 1);
                computeUboDirty = computeSsboDirty = true;
            }
            computePipeline = p;
            return;
        }
        const Deko3DGraphicsPipeline *const p = static_cast<const Deko3DGraphicsPipeline *>(base);
        if (depthMark) [[unlikely]]
            return setPipelineMarked(p);  // port 1976
        const Deko3DGraphicsPipeline *const before = graphicsPipeline;
        const DkShader *want[3] = {p->stageShaders[0], p->stageShaders[1], p->stageShaders[2]};
        // banjo-nx (2026-10-21, asyncVariants): the same pipeline again binds its shaders when a stage changed since
        // (Deko3DRefreshPipeline: its own variant done).
        if (p == before && (!p->valid || (want[0] == boundShaders[0] && want[1] == boundShaders[1] && want[2] == boundShaders[2])))
            return;
        graphicsPipeline = p;
        drawNews = kDrawNews;  // port 1663
        graphicsBuffersDirty = true;  // banjo-nx (2026-10-23, batch 6): its masks
        if (sunkStencil & p->stencilEnabled) [[unlikely]]  // port 1530
            sunkBound = true;
        if (!p->valid) [[unlikely]] {
            if (before && before->valid)
                shadersPipeline = before;
            return;
        }
        // banjo-nx (2026-10-27, deko3d recording): the texture bindings bindTextures reads at the draw, while the shaders and the state
        // groups are bound. (Port 1667: in the pipeline itself.)
        __builtin_prefetch(p->texFirst);
        const bool state = p->stateNumber != boundState;
        if (g_deko3dCounts) [[unlikely]] {  // banjo-nx (2026-11-20)
            bumpStat(GetDeko3DStats().pipelineBinds);
            if (state)
                bumpStat(GetDeko3DStats().stateBinds);
        }
        if (g_deko3dAblate & 0x4040u) [[unlikely]]
            ablateShaders(p, before && before->valid ? before : shadersPipeline, want);
        // sasrt-nx (2026-11-08, Deko3DOptions::vsInputMask): the attributes the variant bound does not read, dropped: the same
        // pipeline can be bound with another variant of its vertex shader, which reads other ones. The vertex input's number with
        // them (none dropped: the pipeline's own).
        const Deko3DOptions &o = Deko3DGetOptions();
        uint32_t drop = 0;
        if (o.vsInputMask) {
            uint32_t used = want[0] ? Deko3DShaderVariant::of(want[0])->vsInputs : ~0u;
            if (g_deko3dAblate & 0x2000u) [[unlikely]]
                used = firstTwo(p->fetchedAttribs & used);
            drop = p->fetchedAttribs & ~used;
        }
        const uint64_t vertex = p->vertexNumber | uint64_t(drop) << 32;
        const bool vertexInput = boundVertex != vertex && (o.vsInputMask || state);
        if (vertexInput)
            boundVertex = vertex;
        // banjo-nx (2026-10-19, CPU proposal 13): only the groups whose state differs from what is bound (a group
        // the GPU already holds is a redundant command). The stencil values and the depth bias are left as they
        // are by a pipeline that does not set them (no stencil, a dynamic bias), as before; the dynamic setters
        // make their groups unknown, so the next pipeline that sets them does.
        // Port 1452: one mask of them, looked at once. Port 1662: of eight numbers at once.
        uint32_t differ = 0;
        if (state) {
            boundState = p->stateNumber;
            differ = words::Differ(boundGroups, p->groupNumber) & p->setGroups;
        }
        // Port 1662: the words kept for each. Port 1665: also for a list's first bind (some eight lists a frame): every group differs then, and
        // the stages no pipeline here has go without a shader too, as deko3d's whole graphics mask says it.
        const bool kept = stateWords && p->bindRoom;
        uint32_t *w = kept ? words::Room(cmd, p->bindRoom) : nullptr;
        if (!w) [[unlikely]] {
            if (state)
                differ |= uint32_t(o.diagOpaqueBlendOff && p->blendsOpaque()) << 2 & p->setGroups;  // port 1532 (a measurement)
            return setPipelineByCalls(p, want, differ, drop, vertexInput);
        }
        // Shaders: only the stages that differ (banjo-nx, 2026-10-28; see setPipelineByCalls).
        static constexpr uint8_t kStage[3] = {DkStage_Vertex, DkStage_Geometry, DkStage_Fragment};
        uint32_t none = boundShaders[0] == kDeko3DShadersUnknown ? DkStageFlag_TessCtrl | DkStageFlag_TessEval : 0u;
        PLUME_FEW_TURNS
        for (int st = 0; st < 3; st++) {
            const DkShader *const s = want[st];
            if (s == boundShaders[st])
                continue;
            if (!s) {
                none |= 1u << kStage[st];
            } else {
                const Deko3DShaderVariant *const v = Deko3DShaderVariant::of(s);
                if (!v->bindCount) [[unlikely]] {  // (none were caught: this one and what is left by calls, in the same order)
                    words::Done(cmd, words::NoShaders(w, none));
                    return setPipelineByCalls(p, want, differ, drop, vertexInput);
                }
                w = words::Pieces(w, v->bindWords, v->bindCount);
            }
            boundShaders[st] = s;
        }
        if (none) [[unlikely]]
            w = words::NoShaders(w, none);
        for (; differ; differ &= differ - 1) {
            const uint32_t g = uint32_t(__builtin_ctz(differ)), number = p->groupNumber[g];
            const uint32_t *const line = g_deko3dStateLines[number], count = line[0];
            boundGroups[g] = number;
            w = words::Pieces(w, line + 1, count);
        }
        if (vertexInput) {
            const uint32_t *const line = g_deko3dStateLines[p->vertexNumber];
            const uint32_t counts = line[0], attribs = counts & 0xFFu, buffers = counts >> 8 & 0xFFu;
            w = words::VtxAttribs(w, line + 1, drop, attribs, std::max<uint32_t>(attribs, attribsSet));
            w = words::Pieces(w, line + 1 + attribs, counts >> 16);
            w = words::NoVtxBuffers(w, buffers, buffersSet);
            attribsSet = uint8_t(attribs);
            buffersSet = uint8_t(buffers);
            if (drop)
                bumpRound<32>();  // sasrt::gpu_round::kVsInputMask: binds with attributes left unfetched
        }
        words::Done(cmd, w);
    }

    // The same with deko3d's calls: a list's first bind, the end of a block of command memory, the diagnostics; and all of them with
    // Deko3DOptions::stateWords off.
    [[gnu::noinline]] void Deko3DCommandList::setPipelineByCalls(const Deko3DGraphicsPipeline *p, const DkShader *(&want)[3], uint32_t differ,
                                                                 uint32_t drop, bool vertexInput) {
        const Deko3DOptions &o = Deko3DGetOptions();
        bumpStat(GetDeko3DStats().pipelineBindsByCalls);  // port 1662
        // Shaders: rebound when any stage differs (absent stages are disabled by the bind).
        // banjo-nx (2026-10-28, per-draw night): only the stages that differ (deko3d binds each stage on its own: its
        // program, its compiler constant buffer, the fragment stage's state; a stage in the mask without a shader is
        // disabled). The list's first bind binds them all with the whole graphics mask, as every bind did before.
        // A new program in a stage reads its constant buffers from the stage's bindings, which stay; nothing to rebind.
        {
            static constexpr uint32_t kStageFlags[3] = {DkStageFlag_Vertex, DkStageFlag_Geometry, DkStageFlag_Fragment};
            const bool first = boundShaders[0] == kDeko3DShadersUnknown;
            const DkShader *list[3];
            uint32_t count = 0, mask = 0;
            for (int st = 0; st < 3; st++) {
                const DkShader *const w = want[st];
                if (w == boundShaders[st])
                    continue;
                boundShaders[st] = w;
                mask |= kStageFlags[st];
                list[count] = w;
                count += w != nullptr;
            }
            if (first) [[unlikely]] {
                dkCmdBufBindShaders(cmd, DkStageFlag_GraphicsMask, p->shaders, p->shaderCount);
            } else if (mask) {
                dkCmdBufBindShaders(cmd, mask, list, count);
                if (g_deko3dAblate & 8u) [[unlikely]]
                    dkCmdBufBindShaders(cmd, mask, list, count);
            }
        }
        if (vertexInput) {
            fetchLines(&p->attribs[0], sizeof(p->attribs) + sizeof(p->attribCount));
            fetchLines(&p->vtxBuffers[0], sizeof(p->vtxBuffers) + sizeof(p->vtxBufferCount));
        }
        if (differ) {
            const bool unblended = o.diagOpaqueBlendOff && p->blendsOpaque();  // port 1532 (a measurement)
            // banjo-nx (2026-10-28, ARM audit): the lines of the groups that differ asked for together first (the
            // binds below read them one after the other, past the pipeline's hot block: a miss each; the c4 console
            // profile's hottest setPipeline loads were the vertex input counts and the blend words).
            if (differ & 0xFu)
                fetchLines(&p->rasterizer, sizeof(p->rasterizer) + sizeof(p->multisample) + sizeof(p->color) + sizeof(p->colorWrite));
            if (differ & 0x10u) {
                __builtin_prefetch(&p->blend[0]);
                for (uint32_t i = 0; i < p->blendCount; i += 2)
                    __builtin_prefetch(&p->blendWords[i][6]);
            }
            if (differ & 0xE0u)
                fetchLines(&p->depthStencil, size_t(reinterpret_cast<const char *>(&p->attribs[0]) -
                                                    reinterpret_cast<const char *>(&p->depthStencil)));
            const auto take = [&](uint32_t g) {
                if (!(differ & (1u << g)))
                    return false;
                boundGroups[g] = p->groupNumber[g];
                return true;
            };
            if (take(0))
                dkCmdBufBindRasterizerState(cmd, &p->rasterizer);
            if (take(1))
                dkCmdBufBindMultisampleState(cmd, &p->multisample);
            if (take(2)) {
                if (unblended) [[unlikely]] {
                    DkColorState c = p->color;
                    c.blendEnableMask &= ~1u;
                    dkCmdBufBindColorState(cmd, &c);
                    boundGroups[2] = 0;  // (no pipeline's: the next one binds its own)
                } else {
                    dkCmdBufBindColorState(cmd, &p->color);
                }
            }
            if (take(3))
                dkCmdBufBindColorWriteState(cmd, &p->colorWrite);
            if (take(4)) {
                dkCmdBufBindBlendStates(cmd, 0, p->blend, p->blendCount);
                // deko3d 0.5.0's FuncAlphaDst (see blendWords): the six registers of each target again.
                // dmc_devil-nx (Deko3DOptions::blendWordsNeeded): only the targets whose FuncAlphaDst deko3d got wrong.
                for (uint32_t again = ((1u << p->blendCount) - 1) & (o.blendWordsNeeded ? p->blendWordsMask : ~0u); again; again &= again - 1)
                    dkCmdBufReplayCmds(cmd, p->blendWords[__builtin_ctz(again)], 7);
            }
            if (take(5))
                dkCmdBufBindDepthStencilState(cmd, &p->depthStencil);
            if (take(6))
                dkCmdBufSetStencil(cmd, DkFace_FrontAndBack, p->stencilWriteMask, p->stencilReference, p->stencilReadMask);
            if (take(7))
                dkCmdBufSetDepthBias(cmd, p->depthBias, p->depthBiasClamp, p->slopeScaledDepthBias);
        }
        // Always, also with none: deko3d makes the attributes after the last one given constants and disables the
        // buffers after the last one, so a pipeline without vertex input leaves no earlier attribute fetching from
        // a buffer that may be gone. (banjo-nx: with the same attributes and buffers as bound, nothing to do.)
        if (o.vtxStateChecked) [[unlikely]]  // asura-nx: also with nothing changed here: the strides given may have
            return bindVertexInputChecked(p, drop, vertexInput);
        if (vertexInput)
            bindVertexInput(p, drop);
    }

    // The attributes of a pipeline with the ones in 'drop' as constants.
    static const DkVtxAttribState *droppedAttribs(const Deko3DGraphicsPipeline *p, uint32_t drop, DkVtxAttribState (&to)[32]) {
        if (!drop)
            return p->attribs;
        DkVtxAttribState constant{};  // a constant (zero), as an attribute no element feeds
        constant.isFixed = 1;
        constant.size = DkVtxAttribSize_1x32;
        constant.type = DkVtxAttribType_Float;
        memcpy(to, p->attribs, sizeof(to));
        for (; drop; drop &= drop - 1)
            to[__builtin_ctz(drop)] = constant;
        Deko3DCommandList::bumpRound<32>();  // sasrt::gpu_round::kVsInputMask: binds with attributes left unfetched
        return to;
    }

    [[gnu::noinline]] void Deko3DCommandList::bindVertexInput(const Deko3DGraphicsPipeline *p, uint32_t drop) {
        DkVtxAttribState a[32];
        dkCmdBufBindVtxAttribState(cmd, droppedAttribs(p, drop, a), p->attribCount);
        dkCmdBufBindVtxBufferState(cmd, p->vtxBuffers, p->vtxBufferCount);
        attribsSet = uint8_t(p->attribCount);  // port 1662: (the ones behind are constants now, the buffers behind off)
        buffersSet = uint8_t(p->vtxBufferCount);
    }

    // asura-nx (Deko3DOptions::vtxStateChecked): the same, each skipped when it is the state bound.
    [[gnu::noinline, gnu::cold]] void Deko3DCommandList::bindVertexInputChecked(const Deko3DGraphicsPipeline *p, uint32_t drop, bool changed) {
        if (changed) {
            DkVtxAttribState a[32];
            bindVtxAttribStateChecked(droppedAttribs(p, drop, a), p->attribCount);
        }
        if (changed || Deko3DGetOptions().vsInputMask || drawVtxStrideMask)
            bindVtxBufferStateChecked(p->vtxBuffers, p->vtxBufferCount);
    }

    void Deko3DCommandList::bindVtxAttribStateChecked(const DkVtxAttribState *states, uint32_t count) {
        if (boundVtxAttribValid && count == boundVtxAttribCount &&
            (count == 0 || memcmp(boundVtxAttrib, states, count * sizeof(DkVtxAttribState)) == 0))
            return;
        dkCmdBufBindVtxAttribState(cmd, states, count);
        attribsSet = uint8_t(std::min<uint32_t>(count, 32));  // port 1662
        if (count)
            memcpy(boundVtxAttrib, states, count * sizeof(DkVtxAttribState));
        boundVtxAttribCount = count;
        boundVtxAttribValid = true;
    }

    void Deko3DCommandList::bindVtxBufferStateChecked(const DkVtxBufferState *base, uint32_t count) {
        DkVtxBufferState eff[16]{};
        const uint32_t n = std::min<uint32_t>(count, 16);
        PLUME_FEW_TURNS
        for (uint32_t i = 0; i < n; i++) {
            eff[i] = base[i];
            if ((drawVtxStrideMask >> i) & 1u)
                eff[i].stride = drawVtxStride[i];
        }
        if (boundVtxBufStateValid && n == boundVtxBufStateCount &&
            (n == 0 || memcmp(boundVtxBufState, eff, n * sizeof(DkVtxBufferState)) == 0))
            return;
        dkCmdBufBindVtxBufferState(cmd, eff, n);
        buffersSet = uint8_t(n);  // port 1662
        if (n)
            memcpy(boundVtxBufState, eff, n * sizeof(DkVtxBufferState));
        boundVtxBufStateCount = n;
        boundVtxBufStateValid = true;
    }

    // ssasr-nx (2026-12-01, the compute scan-out): plume_deko3d.h.
    void Deko3DBindComputeImage(RenderCommandList *commandList, uint32_t binding, const RenderDescriptorSet *descriptorSet,
                                uint32_t descriptorIndex) {
        auto *cl = static_cast<Deko3DCommandList *>(commandList);
        const auto *set = static_cast<const Deko3DDescriptorSet *>(descriptorSet);
        if (!cl || !set || descriptorIndex < set->imageFirst)
            return;
        if (descriptorIndex - set->imageFirst < set->imageTextures.size()) {  // port 1174
            if (const Deko3DTexture *t = set->imageTextures[descriptorIndex - set->imageFirst])
                Deko3DCondDraws::read(t->condDraw);
        }
        dkCmdBufBindImage(cl->cmd, DkStage_Compute, binding, dkMakeImageHandle(descriptorIndex - set->imageFirst));
    }

    void Deko3DCommandList::setComputePipelineLayout(const RenderPipelineLayout *pipelineLayout) {
        computeLayout = static_cast<const Deko3DPipelineLayout *>(pipelineLayout);
    }

    void Deko3DCommandList::setComputePushConstants(uint32_t rangeIndex, const void *data, uint32_t offset, uint32_t size) {
        if (!computeLayout || rangeIndex >= computeLayout->pushRanges.size())
            return;
        const RenderPushConstantRange &r = computeLayout->pushRanges[rangeIndex];
        if (size == 0)
            size = r.size;
        const uint32_t at = r.offset + offset;
        if (at + size > sizeof(computePush))
            return;
        memcpy(computePush + at, data, size);
        computePushSize = std::max(computePushSize, at + size);
    }

    // A descriptor set's tables and buffers into the bindings: the image and sampler tables are deko3d's descriptor
    // sets (one of each is bound at a time, for every stage), the buffers go to UBO / SSBO slots by the layout.
    static void bindSetTables(Deko3DCommandList &cl, const Deko3DDescriptorSet *set) {
        if (const DkGpuAddr addr = set->imageAddr) {  // port 1450: the address kept in the set
            if (addr != cl.boundImageSet || set->imageCount != cl.boundImageCount) {
                if (uint32_t *const w = ownRoom(&cl, 8)) [[likely]]  // port 1665
                    words::Done(cl.cmd, words::BindDescriptors(w, 0x55D, addr, set->imageCount));
                else
                    dkCmdBufBindImageDescriptorSet(cl.cmd, addr, set->imageCount);
                cl.boundImageSet = addr;
                cl.boundImageCount = set->imageCount;
            }
            if (cl.boundImageSetObj != set)
                cl.drawNews = Deko3DCommandList::kDrawNews;  // port 1663
            cl.boundImageSetObj = set;  // banjo-nx (2026-10-19, txq): its sizes
        }
        if (const DkGpuAddr addr = set->samplerAddr) {
            if (addr != cl.boundSamplerSet || set->samplerCount != cl.boundSamplerCount) {
                if (uint32_t *const w = ownRoom(&cl, 8)) [[likely]]
                    words::Done(cl.cmd, words::BindDescriptors(w, 0x557, addr, set->samplerCount));
                else
                    dkCmdBufBindSamplerDescriptorSet(cl.cmd, addr, set->samplerCount);
                cl.boundSamplerSet = addr;
                cl.boundSamplerCount = set->samplerCount;
            }
        }
    }

    static bool isConstantRange(RenderDescriptorRangeType t) {
        return t == RenderDescriptorRangeType::CONSTANT_BUFFER || t == RenderDescriptorRangeType::CONSTANT_BUFFER_DYNAMIC;
    }

    static bool isStorageRange(RenderDescriptorRangeType t) {
        switch (t) {
        case RenderDescriptorRangeType::STRUCTURED_BUFFER:
        case RenderDescriptorRangeType::READ_WRITE_STRUCTURED_BUFFER:
        case RenderDescriptorRangeType::BYTE_ADDRESS_BUFFER:
        case RenderDescriptorRangeType::READ_WRITE_BYTE_ADDRESS_BUFFER:
        case RenderDescriptorRangeType::FORMATTED_BUFFER:
        case RenderDescriptorRangeType::READ_WRITE_FORMATTED_BUFFER:
            return true;
        default:
            return false;
        }
    }

    // Port 1450: tells whether a uniform (bit 0) or a storage (bit 1) slot got another range. createPipelineLayout numbers the
    // slots of a layout one after the other, so no slot is written twice here, and "one was written" is "the slots differ".
    static uint32_t bindSetBuffers(const Deko3DPipelineLayout *layout, uint32_t setIndex, const Deko3DDescriptorSet *set,
                                   const uint32_t *dynamicOffsets, uint32_t dynamicOffsetsCount, Deko3DSlots &ubo, Deko3DSlots &ssbo) {
        uint32_t changed = 0;
        const size_t count = set->buffers.size();
        if (count == 0 || !layout)
            return changed;
        const Deko3DPipelineLayout::Set *const s = layout->sets.data() + setIndex;
        if (s >= layout->sets.data() + layout->sets.size())
            return changed;
        const uint32_t *const dynamicEnd = dynamicOffsets + dynamicOffsetsCount;
        for (const Deko3DPipelineLayout::SetBuffer &b : s->buffers) {
            if (b.descriptor >= count)
                continue;
            DkBufExtents e = set->buffers[b.descriptor];
            if (b.dynamic && dynamicOffsets != dynamicEnd)
                e.addr += *dynamicOffsets++;
            if ((b.constant ? ubo : ssbo).set(b.slot, e.addr, e.size))
                changed |= b.constant ? 1u : 2u;
        }
        return changed;
    }

    void Deko3DPipelineLayout::Set::listBuffers() {
        buffers.clear();
        for (const Range &r : ranges) {
            const bool constant = isConstantRange(r.type);
            if (!constant && !isStorageRange(r.type))
                continue;
            for (uint32_t i = 0; i < r.count && r.slot + i < 16; i++)
                buffers.push_back({r.descriptorIndex + i, uint8_t(r.slot + i), constant, r.type == RenderDescriptorRangeType::CONSTANT_BUFFER_DYNAMIC});
        }
    }

    void Deko3DCommandList::setComputeDescriptorSet(RenderDescriptorSet *descriptorSet, uint32_t setIndex) {
        const Deko3DDescriptorSet *set = static_cast<const Deko3DDescriptorSet *>(descriptorSet);
        if (!set)
            return;
        bindSetTables(*this, set);
        // Port 1450: told by the call itself (both tables were copied before it and compared after it: 512 bytes twice).
        const uint32_t changed = bindSetBuffers(computeLayout, setIndex, set, nullptr, 0, computeUbo, computeSsbo);
        computeUboDirty |= (changed & 1u) != 0;
        computeSsboDirty |= (changed & 2u) != 0;
    }

    void Deko3DCommandList::setGraphicsPipelineLayout(const RenderPipelineLayout *pipelineLayout) {
        graphicsLayout = static_cast<const Deko3DPipelineLayout *>(pipelineLayout);
    }

    void Deko3DCommandList::setGraphicsPushConstants(uint32_t rangeIndex, const void *data, uint32_t offset, uint32_t size) {
        if (!graphicsLayout || rangeIndex >= graphicsLayout->pushRanges.size())
            return;
        const RenderPushConstantRange &r = graphicsLayout->pushRanges[rangeIndex];
        if (size == 0)
            size = r.size;
        const uint32_t at = r.offset + offset;
        if (at + size > Deko3DDevice::PushSize)
            return;
        if ((at & 3u) == 0)  // port 776: what the renderer's own passes take their images from
            memcpy(reinterpret_cast<uint8_t *>(pushWords) + at, data, size);
        // Pipelined: draws before this one keep the old values (deko3d's push constants).
        Deko3DPushWords(this, device->pushAddr, Deko3DDevice::PushSize, at, alignUp(size, 4), data);
    }

    void Deko3DCommandList::setGraphicsDescriptorSet(RenderDescriptorSet *descriptorSet, uint32_t setIndex) {
        const Deko3DDescriptorSet *set = static_cast<const Deko3DDescriptorSet *>(descriptorSet);
        if (!set)
            return;
        bindSetTables(*this, set);
        // Port 1450: only a slot that got another range has something to bind (every set given made the next draw look again).
        if (bindSetBuffers(graphicsLayout, setIndex, set, nullptr, 0, graphicsUbo, graphicsSsbo))
            graphicsBuffersDirty = true;  // banjo-nx (2026-10-23, batch 6)
    }

    void Deko3DCommandList::setGraphicsDescriptorSetDynamic(RenderDescriptorSet *descriptorSet, uint32_t setIndex, const uint32_t *dynamicOffsets, uint32_t dynamicOffsetsCount) {
        const Deko3DDescriptorSet *set = static_cast<const Deko3DDescriptorSet *>(descriptorSet);
        if (!set)
            return;
        bindSetTables(*this, set);
        if (bindSetBuffers(graphicsLayout, setIndex, set, dynamicOffsets, dynamicOffsetsCount, graphicsUbo, graphicsSsbo))
            graphicsBuffersDirty = true;  // banjo-nx (2026-10-23, batch 6)
    }

    void Deko3DCommandList::setGraphicsRootDescriptor(RenderBufferReference, uint32_t) {}
    void Deko3DCommandList::setRaytracingPipelineLayout(const RenderPipelineLayout *) {}
    void Deko3DCommandList::setRaytracingPushConstants(uint32_t, const void *, uint32_t, uint32_t) {}
    void Deko3DCommandList::setRaytracingDescriptorSet(RenderDescriptorSet *, uint32_t) {}

    void Deko3DCommandList::setIndexBuffer(const RenderIndexBufferView *view) {
        if (!view || !view->buffer.ref) {
            indexAddress = 0;
            return;
        }
        const Deko3DBuffer *b = static_cast<const Deko3DBuffer *>(view->buffer.ref);
        indexFormat = view->format == RenderFormat::R32_UINT ? DkIdxFormat_Uint32 : view->format == RenderFormat::R8_UINT ? DkIdxFormat_Uint8 : DkIdxFormat_Uint16;
        const DkGpuAddr addr = b->gpu + view->buffer.offset;
        if (addr != indexAddress || indexFormat != boundIndexFormat) {
            if (!(g_deko3dAblate & 0x304u)) [[likely]] {
                if (uint32_t *const w = ownRoom(this, 4)) [[likely]]  // port 1661
                    words::Done(cmd, words::BindIdxBuffer(w, indexFormat, addr));
                else
                    dkCmdBufBindIdxBuffer(cmd, indexFormat, addr);
            } else if (!(g_deko3dAblate & 4u))
                dkCmdBufBindIdxBuffer(cmd, indexFormat, ablateZeros(device));
            indexAddress = addr;
            if (boundIndexFormat != indexFormat) [[unlikely]] {
                boundIndexFormat = indexFormat;
                drawNews = kDrawNews;  // port 1663: the strips' restart index
            }
        }
    }

    static inline DkBufExtents vertexRange(const Deko3DDevice *device, const RenderVertexBufferView &v) {
        const Deko3DBuffer *b = static_cast<const Deko3DBuffer *>(v.buffer.ref);
        return (b && b->block) ? DkBufExtents{b->gpu + v.buffer.offset, std::max<uint32_t>(v.size, 4)}
                               : DkBufExtents{device->zeroAddr, Deko3DDevice::ZeroSize};
    }

    void Deko3DCommandList::setVertexBuffers(uint32_t startSlot, const RenderVertexBufferView *views, uint32_t viewCount, const RenderInputSlot *inputSlots) {
        // The strides are the pipeline's (as the Vulkan back end, which ignores inputSlots); a missing buffer reads the
        // device's zero buffer, as Vulkan's null buffer. asura-nx (Deko3DOptions::vtxStateChecked): inputSlots' strides.
        // Port 1452 (host code round, 2026-12-27): that option, no g_vtxDedupe and the diagnostics have a function of their own.
        if (uint32_t(Deko3DGetOptions().vtxStateChecked) | uint32_t(!g_vtxDedupe) | (g_deko3dAblate & 0x504u)) [[unlikely]]
            return setVertexBuffersOther(startSlot, views, viewCount, inputSlots);
        // banjo-nx (2026-10-26, Unleashed-style step 2): only the slots whose range differs from the one this list bound
        // there last (runs of consecutive ones in one call, from the list's own table).
        // Port 1661: a range that differs is written as it is found (deko3d's words, six a stream: a run is no more than its streams).
        uint32_t *w = ownRoom(this, 16 * 6);
        const bool own = w != nullptr;
        uint32_t changed = 0;
        for (uint32_t slot = startSlot; viewCount && slot < 16; ++slot, ++views, --viewCount) {
            const DkBufExtents e = vertexRange(device, *views);
            DkBufExtents &b = boundVtx[slot];
            if (((boundVtxValid >> slot) & 1) && b.addr == e.addr && b.size == e.size)
                continue;
            b = e;
            changed |= 1u << slot;
            if (own) [[likely]]
                w = words::BindVtxBuffer(w, slot, e.addr, e.size);
        }
        boundVtxValid |= changed;
        if (own) [[likely]]
            return words::Done(cmd, w);
        while (changed) {
            const uint32_t first = uint32_t(__builtin_ctz(changed));
            dkCmdBufBindVtxBuffers(cmd, first, &boundVtx[first], uint32_t(__builtin_ctz(~(changed >> first))));
            changed &= changed + (1u << first);  // without that run
        }
    }

    // Port 1656: the same for a draw's own streams (Deko3DVertexRange): the ones that differ, each as it is found.
    void Deko3DCommandList::bindVertexRanges(const Deko3DVertexRange *ranges, uint32_t count) {
        if (uint32_t(!g_vtxDedupe) | (g_deko3dAblate & 0x504u)) [[unlikely]]
            return bindVertexRangesOther(ranges, count);
        uint32_t *w = ownRoom(this, 16 * 6);
        const bool own = w != nullptr;
        uint32_t valid = boundVtxValid;
        for (const Deko3DVertexRange *r = ranges, *const end = ranges + count; r != end; ++r) {
            const uint32_t slot = r->slot;
            const DkBufExtents e = r->size ? DkBufExtents{r->address, r->size} : DkBufExtents{device->zeroAddr, Deko3DDevice::ZeroSize};
            DkBufExtents &b = boundVtx[slot];
            if (((valid >> slot) & 1) && b.addr == e.addr && b.size == e.size)
                continue;
            b = e;
            valid |= 1u << slot;
            if (own) [[likely]]
                w = words::BindVtxBuffer(w, slot, e.addr, e.size);
            else
                dkCmdBufBindVtxBuffers(cmd, slot, &e, 1);
        }
        boundVtxValid = valid;
        if (own) [[likely]]
            words::Done(cmd, w);
    }
    [[gnu::noinline, gnu::cold]] void Deko3DCommandList::bindVertexRangesOther(const Deko3DVertexRange *ranges, uint32_t count) {  // (as setVertexBuffersOther)
        for (; count; ++ranges, --count) {
            const uint32_t slot = ranges->slot;
            DkBufExtents e = ranges->size ? DkBufExtents{ranges->address, ranges->size} : DkBufExtents{device->zeroAddr, Deko3DDevice::ZeroSize};
            if (g_vtxDedupe) {
                if (((boundVtxValid >> slot) & 1) && boundVtx[slot].addr == e.addr && boundVtx[slot].size == e.size)
                    continue;
                boundVtx[slot] = e;
                boundVtxValid |= 1u << slot;
                if (g_deko3dAblate & 0x500u)
                    e = DkBufExtents{ablateZeros(device), 65536};
                if (g_deko3dAblate & 4u)
                    continue;
            }
            dkCmdBufBindVtxBuffers(cmd, slot, &e, 1);
        }
    }
    [[gnu::noinline, gnu::cold]] void Deko3DCommandList::setVertexBuffersOther(uint32_t startSlot, const RenderVertexBufferView *views, uint32_t viewCount, const RenderInputSlot *inputSlots) {
        const bool checked = Deko3DGetOptions().vtxStateChecked;
        DkBufExtents extents[16];
        const uint32_t count = std::min<uint32_t>(viewCount, 16 - std::min<uint32_t>(startSlot, 16));
        for (uint32_t i = 0; i < count; i++) {
            if (checked) {
                const uint32_t slot = startSlot + i;
                if (inputSlots != nullptr) {
                    drawVtxStride[slot] = inputSlots[i].stride;
                    drawVtxStrideMask |= (1u << slot);
                } else {
                    drawVtxStrideMask &= ~(1u << slot);
                }
            }
            extents[i] = vertexRange(device, views[i]);
        }
        // banjo-nx (2026-10-26, Unleashed-style step 2): only the slots whose range differs from the one this list bound
        // there last (runs of consecutive ones in one call).
        if (!g_vtxDedupe) {
            if (count)
                dkCmdBufBindVtxBuffers(cmd, startSlot, extents, count);
            if (checked && graphicsPipeline && graphicsPipeline->vtxBufferCount)  // asura-nx
                bindVtxBufferStateChecked(graphicsPipeline->vtxBuffers, graphicsPipeline->vtxBufferCount);
            return;
        }
        for (uint32_t i = 0; i < count;) {
            const uint32_t slot = startSlot + i;
            if (((boundVtxValid >> slot) & 1) && boundVtx[slot].addr == extents[i].addr && boundVtx[slot].size == extents[i].size) {
                ++i;
                continue;
            }
            uint32_t n = 0;
            while (i + n < count) {
                const uint32_t s = startSlot + i + n;
                if (((boundVtxValid >> s) & 1) && boundVtx[s].addr == extents[i + n].addr && boundVtx[s].size == extents[i + n].size)
                    break;
                boundVtx[s] = extents[i + n];
                boundVtxValid |= 1u << s;
                ++n;
            }
            if (g_deko3dAblate & 0x500u) [[unlikely]] {  // pgr3-nx (diagnostic): every stream from one small buffer of zeros
                for (uint32_t k = 0; k < n; k++)
                    extents[i + k] = DkBufExtents{ablateZeros(device), 65536};
            }
            if (!(g_deko3dAblate & 4u)) [[likely]]
                dkCmdBufBindVtxBuffers(cmd, slot, extents + i, n);
            i += n;
        }
        if (checked && graphicsPipeline && graphicsPipeline->vtxBufferCount)  // asura-nx
            bindVtxBufferStateChecked(graphicsPipeline->vtxBuffers, graphicsPipeline->vtxBufferCount);
    }

    // A negative height is a flipped viewport (D3D's and Vulkan's); deko3d derives its clip rectangle from the
    // height, so it gets the positive one and the transform's y is written after (flipViewport).
    static inline bool toViewport(DkViewport &d, const RenderViewport &v) {
        d.x = v.x;
        d.width = v.width;
        d.y = v.height < 0.0f ? v.y + v.height : v.y;
        d.height = std::fabs(v.height);
        d.near = v.minDepth;
        d.far = v.maxDepth;
        return v.height < 0.0f;
    }

    // deko3d's transform with the upper-left origin: scaleY = -h/2, translateY = y + h/2 (y and h of the
    // positive viewport). The flipped one mirrors it: +h/2 around the same centre.
    // ViewportTransform registers (method 0x280 + 8 * viewport): ScaleY at +1, TranslateY at +4.
    static void flipViewport(DkCmdBuf cmd, uint32_t i, const DkViewport &d) {
        const uint32_t words[2] = {(1u << 29) | (1u << 16) | (0x281u + 8u * i), floatBits(0.5f * d.height)};
        dkCmdBufReplayCmds(cmd, words, 2);
    }

    // Port 1452 (host code round, 2026-12-27): several at once, or none: out of the way of the one.
    [[gnu::noinline, gnu::cold]] static uint16_t setSomeViewports(DkCmdBuf cmd, DkViewport *to, const RenderViewport *vps, uint32_t count) {
        uint32_t flipped = 0;
        for (uint32_t i = 0; i < count; i++)
            flipped |= uint32_t(toViewport(to[i], vps[i])) << i;
        dkCmdBufSetViewports(cmd, 0, to, count);
        for (uint32_t left = flipped; left; left &= left - 1)
            flipViewport(cmd, uint32_t(__builtin_ctz(left)), to[__builtin_ctz(left)]);
        return uint16_t(flipped);
    }

    void Deko3DCommandList::setViewports(const RenderViewport *vps, uint32_t count) {
        viewportCount = count = std::min<uint32_t>(count, 16);
        if (count != 1) [[unlikely]] {
            viewportsFlipped = setSomeViewports(cmd, viewports, vps, count);
            return;
        }
        const bool flipped = toViewport(viewports[0], vps[0]);
        viewportsFlipped = flipped;  // port 1978 (takeMarksOut)
        if (uint32_t *const w = ownRoom(this, 12)) [[likely]] {  // port 1661
            const DkViewport &v = viewports[0];
            return words::Done(cmd, words::SetViewport(w, 0, v.x, v.y, v.width, v.height, v.near, v.far, flipped));
        }
        dkCmdBufSetViewports(cmd, 0, viewports, 1);
        if (flipped)
            flipViewport(cmd, 0, viewports[0]);
    }

    static inline void toScissor(DkScissor &s, const RenderRect &r) {
        const int32_t left = std::max(r.left, 0), top = std::max(r.top, 0);
        s.x = uint32_t(left);
        s.y = uint32_t(top);
        s.width = uint32_t(std::max(r.right - left, 0));
        s.height = uint32_t(std::max(r.bottom - top, 0));
    }

    [[gnu::noinline, gnu::cold]] static void toSomeScissors(DkScissor *to, const RenderRect *rects, uint32_t count) {
        for (uint32_t i = 0; i < count; i++)
            toScissor(to[i], rects[i]);
    }

    void Deko3DCommandList::setScissors(const RenderRect *rects, uint32_t count) {
        scissorCount = count = std::min<uint32_t>(count, 16);
        if (count == 1) [[likely]] {
            toScissor(scissors[0], rects[0]);
            return setScissor(this, scissors[0]);
        }
        toSomeScissors(scissors, rects, count);
        setSomeScissors();
    }

    [[gnu::noinline, gnu::cold]] void Deko3DCommandList::setSomeScissors() {
        scissorSet = kScissorUnknown;
        dkCmdBufSetScissors(cmd, 0, scissors, scissorCount);
    }

    void Deko3DCommandList::restoreScissors() {
        if (scissorCount > 1) [[unlikely]]
            return setSomeScissors();
        const DkScissor all = {0, 0, 16384, 16384};
        setScissor(this, scissorCount ? scissors[0] : all);
    }

    // The framebuffer sRGB register (Maxwell 0x56E) deko3d 0.5.0 never writes (SwitchWakerHD).
    static void writeFramebufferSrgb(Deko3DCommandList *list, bool srgb) {
        ownRegister(list, 0x56Eu, srgb ? 1u : 0u);
    }

    void Deko3DFramebuffer::measure() {
        reachWidth = reachHeight = ~0u;
        tileBytes = 0;
        multisampled = false;
        const auto target = [this](const Deko3DTexture *t, const DkImageView &view) {
            multisampled |= uint32_t(t->desc.multisampling.sampleCount) > 1;
            reachWidth = std::min(reachWidth, std::max<uint32_t>(t->desc.width >> view.mipLevelOffset, 1));
            reachHeight = std::min(reachHeight, std::max<uint32_t>(t->desc.height >> view.mipLevelOffset, 1));
        };
        PLUME_FEW_TURNS
        for (uint32_t i = 0; i < colorCount; i++) {
            if (const Deko3DTexture *t = colorTextures[i]) {
                target(t, colors[i]);
                tileBytes += RenderFormatSize(t->desc.format) * std::max<uint32_t>(uint32_t(t->desc.multisampling.sampleCount), 1);
            }
        }
        if (depthTexture) {
            if (hasDepth)
                target(depthTexture, depth);
            tileBytes += 4 * std::max<uint32_t>(uint32_t(depthTexture->desc.multisampling.sampleCount), 1);
        }
    }

    // Port 1454 (host code round, 2026-12-27): the framebuffer's targets bound; and bound again after something had others (five
    // copies of it), or none when the list has none.
    // Port 1458 (host code round, 2026-12-27): deko3d works a bind's words out of the views and their images every time (each image's
    // tiling, the depth target's zcull region with its divisions: 450 instructions and more for a colour and a depth target), always the
    // same ones: a framebuffer's views and a texture's image are set when they are made, and dkCmdBufBindRenderTargets reads nothing of
    // the command buffer but its place (libdeko3d.a). So they are caught once (dkCmdBufBeginCaptureCmds: deko3d's own way) and copied from
    // then on. Should a framebuffer outlive a texture whose address another one took, the sum of the serials is another one: the long way.
    [[gnu::noinline]] void Deko3DCommandList::bindTargets(const Deko3DFramebuffer *f) {
        boundTargetsSerial = f->serial;
        uint32_t serials = 0;
        if (const Deko3DTexture *t = f->depthTexture)
            serials = t->serial;
        PLUME_FEW_TURNS
        for (uint32_t i = 0; i < f->colorCount; i++) {
            if (const Deko3DTexture *t = f->colorTextures[i])
                serials += t->serial;
        }
        const uint32_t count = f->bindWordCount.load(std::memory_order_acquire);
        if (count && f->bindWordsOf == serials) [[likely]]
            ownReplay(this, f->bindWords, count);  // port 1661
        else
            bindTargetsFirst(f, serials);
    }
    [[gnu::noinline, gnu::cold]] void Deko3DCommandList::bindTargetsFirst(const Deko3DFramebuffer *f, uint32_t serials) {
        const DkImageView *colors[8];
        PLUME_FEW_TURNS
        for (uint32_t i = 0; i < f->colorCount; i++)
            colors[i] = &f->colors[i];
        const DkImageView *depth = f->hasDepth ? &f->depth : nullptr;
        dkCmdBufBindRenderTargets(cmd, colors, f->colorCount, depth);
        if (f->bindWordsTaken.exchange(true, std::memory_order_relaxed))
            return;  // (another list has them, or is at it)
        if (!captureCmd) {  // a command buffer of its own: a capture clears the one it is made with
            DkCmdBufMaker m;
            dkCmdBufMakerDefaults(&m, device->dk);
            captureCmd = dkCmdBufCreate(&m);
        }
        if (!captureCmd)
            return;
        uint32_t words[128];  // (deko3d asks for room for 104, whatever it writes then)
        dkCmdBufBeginCaptureCmds(captureCmd, words, uint32_t(std::size(words)));
        dkCmdBufBindRenderTargets(captureCmd, colors, f->colorCount, depth);
        const uint32_t count = dkCmdBufEndCaptureCmds(captureCmd);
        if (count > std::size(f->bindWords))
            return;
        memcpy(f->bindWords, words, count * sizeof(uint32_t));
        f->bindWordsOf = serials;
        f->bindWordCount.store(count, std::memory_order_release);
    }
    [[gnu::noinline, gnu::cold]] void Deko3DCommandList::bindTargetsAgain() {
        if (framebuffer)
            bindTargets(framebuffer);
        else
            dkCmdBufBindRenderTargets(cmd, nullptr, 0, nullptr);
    }

    // sasrt-nx (2026-10-21, Deko3DOptions::depthResolve): a compressed depth target leaving the bind point is
    // decompressed while it is still bound (its read's barrier may already be recorded: one follows).
    [[gnu::noinline]] void Deko3DCommandList::leaveDepth(const Deko3DFramebuffer *f) {
        const DkImageView *was = framebuffer && framebuffer->hasDepth ? &framebuffer->depth : nullptr;
        const DkImageView *next = f && f->hasDepth ? &f->depth : nullptr;
        if (was && next && was->pImage == next->pImage && was->layerOffset == next->layerOffset && was->mipLevelOffset == next->mipLevelOffset)
            return;
        // renut-ultimate (2026-11-08, depthResolveLazy): left for the read that needs it, unless the same image
        // is bound next through another view (one pending view an image).
        if (Deko3DGetOptions().depthResolveLazy && was && framebuffer->depthTexture && !(next && was->pImage == next->pImage))
            deferBoundDepth();
        // sasrt-nx (2026-11-08, lazyDepthResolve): its texture keeps depthUnresolved; its read decompresses it.
        else if (framebuffer && lazyResolvable(framebuffer->depthTexture) && framebuffer->depthTexture->depthUnresolved)
            depthDirty = false;
        else
            resolveBoundDepth(true);
    }

    // renut-ultimate (2026-11-08, depthResolveLazy): a target left for later and bound again: through the view it was
    // written through, the bound target's tracking takes it over; through another, it is decompressed first.
    [[gnu::noinline]] void Deko3DCommandList::takePendingDepth(const Deko3DFramebuffer *f) {
        const DkImageView &pv = f->depthTexture->depthPendingView;
        if (pv.layerOffset != f->depth.layerOffset || pv.mipLevelOffset != f->depth.mipLevelOffset) {
            resolvePendingDepth(f->depthTexture, false);
            waitForDecompression();
        } else {
            f->depthTexture->depthPending = false;
            depthDirty = true;
        }
    }

    [[gnu::noinline, gnu::cold]] static void noteFramebuffer(const Deko3DFramebuffer *before, const Deko3DFramebuffer *f) {
        if (Deko3DGetOptions().diagBarriers) {  // sasrt-nx (2026-11-08): the census
            Deko3DCommandList::bumpStat(GetDeko3DStats().diagFramebufferBinds);
            const DkImage *was = before && before->hasDepth ? before->depth.pImage : nullptr;
            const DkImage *next = f && f->hasDepth ? f->depth.pImage : nullptr;
            if (next && was != next)
                Deko3DCommandList::bumpStat(GetDeko3DStats().diagDepthChanges);
        }
        if (g_deko3dTrace) {
            char t[32];
            snprintf(t, sizeof(t), "T%u:%u", f && f->colorCount ? traceImage(f->colors[0].pImage) : 0u,
                     f && f->hasDepth ? traceImage(f->depth.pImage) : 0u);
            Deko3DTraceToken(t);
        }
    }

    // The mask of the draws into 'f': the application's where a pixel has several samples, else all (with bit 0 clear nothing at all would be
    // written: 8x MSAA's drawn resolve, the composite's passes and whatever else the renderer draws behind a game's masked draw).
    [[gnu::noinline, gnu::cold]] void Deko3DCommandList::sampleMaskFor(const Deko3DFramebuffer *f) {
        const uint32_t mask = f && !f->multisampled ? 0xFFFFu : uint32_t(sampleMaskAsked);
        if (sampleMaskSet == mask)
            return;
        if (mask != 0xFFFFu)
            g_sampleMaskUsed.store(true, std::memory_order_relaxed);
        sampleMaskSet = mask;
        dkCmdBufSetSampleMask(cmd, mask);
    }

    // Port 1454: one walk over the new targets (there were three), and what seldom runs in functions of its own.
    void Deko3DCommandList::setFramebuffer(const RenderFramebuffer *fb) {
        // Bound every time: an application can free a framebuffer and make another at the same address.
        const Deko3DFramebuffer *f = static_cast<const Deko3DFramebuffer *>(fb);
        const Deko3DOptions &o = Deko3DGetOptions();
        if (depthDirty)
            leaveDepth(f);
        const Deko3DTexture *const depth = f && f->hasDepth ? f->depthTexture : nullptr;
        if (depth && depth->depthPending)
            takePendingDepth(f);
        if (uint32_t(o.diagBarriers) | uint32_t(g_deko3dTrace)) [[unlikely]]
            noteFramebuffer(framebuffer, f);
        framebuffer = f;
        drawNews = kDrawNews;  // port 1663
        sunkBound = sunkStencil = false;  // port 1289: its first draw sends what is held for them (flushBarriersForDraw)
        if (!f) {
            tilePass.Refuse();  // port 1229
            return;
        }
        uint32_t held = 0;
        const uint64_t now = relaxed(g_deko3dWaitEpoch);
        const bool reads = condDraws.count != 0;  // port 1174: a target's draws may blend with it or test it: a read
        const auto target = [&held, now, reads](const Deko3DTexture *t) {
            t->writtenWaitEpoch = now;  // sasrt-nx (2026-11-08, trackedReadWait): written from now (always kept)
            held |= t->sunkHeld;
            if (reads) [[unlikely]]
                Deko3DCondDraws::read(t->condDraw);
        };
        const uint32_t count = f->colorCount;
        PLUME_FEW_TURNS
        for (uint32_t i = 0; i < count; i++) {
            if (const Deko3DTexture *t = f->colorTextures[i])
                target(t);
        }
        if (depth)
            target(depth);
        sunkBound = held != 0;
        if (uint32_t(depthMark) | (depth ? depth->markedIn : 0u)) [[unlikely]]
            markTargets(depth);  // port 1976
        if (sampleMaskAsked != 0xFFFFu) [[unlikely]]
            sampleMaskFor(f);
        // sasrt-nx (2026-11-08, preciseDepthResolve): an image known decompressed since its last write is not dirty.
        if (!depthDirty && f->hasDepth && f->depthCompressed && o.depthResolve) {
            if (!o.preciseDepthResolve || !depth || depth->depthUnresolved)
                depthDirty = true;
            else
                bumpRound<1>();
        }
#if defined(PLUME_DEKO3D_GUARDS)
        if (g_traceTargets.fetch_add(1) < 40)
            logf("trace targets: %u colour (%ux%u, format %d%s), depth %s", f->colorCount, f->width, f->height,
                 f->colorCount ? int(f->colors[0].format ? f->colors[0].format : f->colors[0].pImage ? 0 : -1) : -1,
                 f->colorCount && f->srgb[0] ? ", sRGB" : "", f->hasDepth ? "yes" : "no");
#endif
        // sasrt-nx (2026-11-08, Deko3DOptions::sameTargetsKept): the GPU has these targets bound already.
        if (o.sameTargetsKept && f->serial == boundTargetsSerial) {
            bumpRound<20>();
            return;
        }
        flushBarriers();
        bindTargets(f);
        if (const uint32_t tiled = o.tiledCache ? 0 : o.tiledPasses) [[unlikely]]
            tilePass.StartPass(tiled, f->width, f->height, f->hasDepth, f->tileBytes);  // port 1229
        else
            tilePass.Refuse();
        const bool srgb = count && f->srgb[0];
        if (!o.srgbRegisterKept) {
            writeFramebufferSrgb(this, srgb);
        } else if (srgbSet != uint8_t(srgb)) {  // dmc_devil-nx: written when it changes in this list
            writeFramebufferSrgb(this, srgb);
            srgbSet = srgb;
        }
    }

    void Deko3DCommandList::setDepthBias(float depthBias, float depthBiasClamp, float slopeScaledDepthBias) {
        dkCmdBufSetDepthBias(cmd, depthBias, depthBiasClamp, slopeScaledDepthBias);
        boundGroups[7] = 0;  // banjo-nx (2026-10-19): unknown for the next pipeline that sets a bias
        boundState = 0;  // port 458 (the cache-key audit): or setPipeline's equal stateHash skips the groups
    }

    void Deko3DCommandList::setStencilReference(uint32_t reference) {
        const Deko3DGraphicsPipeline *p = graphicsPipeline;
        dkCmdBufSetStencil(cmd, DkFace_FrontAndBack, p ? p->stencilWriteMask : 0xFF, uint8_t(reference), p ? p->stencilReadMask : 0xFF);
        boundGroups[6] = 0;  // banjo-nx (2026-10-19): unknown for the next pipeline that sets the stencil values
        referenceSet = uint8_t(reference);  // port 1978 (takeMarksOut)
        boundState = 0;  // port 458: as setDepthBias
        if (depthMark) [[unlikely]]
            bindMark();  // port 1976
    }

    // ---- Port 1976 (renut_taa_marks; plume_deko3d_depth_marks.h): a draw's number in the stencil of the pixels whose depth it writes.
    static Deko3DDepthMarks g_depthMarks;
    static bool Deko3DWithoutSeconds() { return g_depthMarks.from == Deko3DDepthMarks::kNoSeconds; }
    std::atomic<uint64_t> g_deko3dMarks[8] = {};
    std::atomic<uint64_t> g_deko3dMarksWhy[8] = {};

    // Port 1998: whether the bound pipeline's draws go through drawOver. What the renderer said of the next draw stays said.
    [[gnu::cold]] void Deko3DCommandList::overIs(bool over) {
        markOver = over;
        if (nextDraw == (over ? kNextPlain : kNextOver))
            nextDraw = over ? kNextOver : kNextPlain;
    }
    [[gnu::noinline, gnu::cold]] void Deko3DCommandList::loseOver(const Deko3DTexture *t, uint32_t why) {
        loseMarks(t, Deko3DMarksLoss::Of(Deko3DMarksLoss::kDrawnOver, t->counts.ups | uint64_t(t->counts.made) << 16 | uint64_t(why) << 48));
    }

    // The bound pipeline's depth and stencil state with the mark, or without, and the mark's values, where they are not bound.
    [[gnu::noinline, gnu::cold]] void Deko3DCommandList::bindMark() {
        const Deko3DGraphicsPipeline *const p = graphicsPipeline;
        if (!p || !p->valid) {
            boundState = 0;  // (what is bound is of the pipeline before: the next one looks at each group)
            overIs(false);
            return;
        }
        const bool marks = Deko3DDepthMarks::Marks(p->markKind, depthMark) &&
                           !g_depthMarks.Needless(depthMark, framebuffer && framebuffer->depthTexture && framebuffer->depthTexture->counts.state != Deko3DMarkCounts::kNone);
        // Port 1978: a count may be under it. Port 1998: then it has its own state, and each draw is made beside the counts (drawOver), or the marks are lost.
        const bool over = marks && framebuffer && framebuffer->depthTexture && framebuffer->depthTexture->counts.state == Deko3DMarkCounts::kCounts;
        if (over && (p->markKind != Deko3DDepthMarks::kWrites || !Deko3DGetOptions().marksOver))
            return loseOver(framebuffer->depthTexture, p->markKind != Deko3DDepthMarks::kWrites ? 5 : 0);
        overIs(over);
        const uint32_t number = marks && !over ? p->markedNumber : p->groupNumber[5];
        if (boundGroups[5] != number) {
            boundGroups[5] = number;
            DkDepthStencilState s = p->depthStencil;
            if (marks && !over) {
                s.stencilTestEnable = true;
                s.stencilFrontFailOp = s.stencilBackFailOp = s.stencilFrontDepthFailOp = s.stencilBackDepthFailOp = DkStencilOp_Keep;
                s.stencilFrontPassOp = s.stencilBackPassOp = DkStencilOp_Replace;
                s.stencilFrontCompareOp = s.stencilBackCompareOp = DkCompareOp_Always;
            }
            dkCmdBufBindDepthStencilState(cmd, &s);
        }
        if (!marks || over)
            return;
        if (boundGroups[6] != Deko3DDepthMarks::Values(depthMark)) {
            boundGroups[6] = Deko3DDepthMarks::Values(depthMark);
            dkCmdBufSetStencil(cmd, DkFace_FrontAndBack, g_depthMarks.from == Deko3DDepthMarks::kNoWrites ? 0 : 0xFF, uint8_t(depthMark - 1), 0xFF);
        }
        if (p->markKind == Deko3DDepthMarks::kEquals && framebuffer && framebuffer->depthTexture) {  // (no depth write: the draw does not note it)
            depthDirty |= framebuffer->depthCompressed && Deko3DGetOptions().depthResolve;
            framebuffer->depthTexture->depthUnresolved = true;
        }
    }

    // setPipeline as ever, but for the depth and stencil state: that is bindMark's, which knows what is bound.
    [[gnu::noinline, gnu::cold]] void Deko3DCommandList::setPipelineMarked(const Deko3DGraphicsPipeline *p) {
        const uint16_t mark = std::exchange(depthMark, uint16_t(0));
        const uint32_t bound = std::exchange(boundGroups[5], p->groupNumber[5]);
        Deko3DCommandList::setPipeline(p);
        boundGroups[5] = bound;
        depthMark = mark;
        bindMark();
    }

    // Targets were bound, or the marks begin or end: draws into the marked image have the number 0 until they are given one.
    [[gnu::noinline, gnu::cold]] void Deko3DCommandList::markTargets(const Deko3DTexture *depth) {
        const uint16_t mark = depth && g_depthMarks.On(depth->markedIn);
        if (depth && !mark)
            depth->markedIn = 0;
        if (depthMark == mark)
            return;
        depthMark = mark;
        bindMark();
    }

    static Deko3DStencilTest stencilTestOf(const Deko3DGraphicsPipeline *p) {
        const DkDepthStencilState &s = p->depthStencil;
        const bool same = s.stencilFrontCompareOp == s.stencilBackCompareOp && s.stencilFrontFailOp == s.stencilBackFailOp &&
                          s.stencilFrontPassOp == s.stencilBackPassOp && s.stencilFrontDepthFailOp == s.stencilBackDepthFailOp;
        return {uint8_t(s.stencilFrontCompareOp), uint8_t(s.stencilFrontFailOp), uint8_t(s.stencilFrontPassOp), uint8_t(s.stencilFrontDepthFailOp),
                p->stencilReference, p->stencilReadMask, p->stencilWriteMask, !same, bool(s.depthTestEnable), bool(s.depthWriteEnable)};
    }

    // The stencil is the game's from here on: its clear was sent, or one was made at once ('why').
    [[gnu::noinline, gnu::cold]] void Deko3DCommandList::loseMarks(const Deko3DTexture *t, uint64_t why) {
        if (!why)  // (a clear held back was sent, and none of those that say so did it: a draw)
            why = g_marksUse ? g_marksUse : graphicsPipeline ? Deko3DMarksLoss::Test(stencilTestOf(graphicsPipeline)) : 0;
        g_depthMarks.Lost(std::exchange(t->markedIn, 0u), why);
        markTargets(framebuffer && framebuffer->hasDepth ? framebuffer->depthTexture : nullptr);
    }

    // ---- Port 1978 (renut_taa_marks_shadows; Deko3DMarkCounts): the game's counts beside the marks.
    static const Deko3DGraphicsPipeline *g_takesMarksOut[2] = {};
    void Deko3DTakesMarksOut(const RenderPipeline *low, const RenderPipeline *high) {
        const auto *a = static_cast<const Deko3DGraphicsPipeline *>(low), *b = static_cast<const Deko3DGraphicsPipeline *>(high);
        g_takesMarksOut[0] = b ? a : nullptr;
        g_takesMarksOut[1] = a ? b : nullptr;
    }

    // Before the first marked draw: the clear held back is made after all, or what a stencil before left there would be taken for marks and counts;
    // and held all the same: it is what everybody else sees as long as no count is there.
    [[gnu::noinline, gnu::cold]] void Deko3DCommandList::shareStencil(const Deko3DTexture *t) {
        Deko3DSunkClears &held = t->sunk->held;
        const Deko3DFramebuffer *const f = framebuffer;
        if (f && f->hasDepth && f->depthTexture == t && boundTargetsSerial == f->serial && held.Within(f->reachWidth, f->reachHeight) &&
            t->sunk->view.format == f->depth.format && t->sunk->view.type == f->depth.type && !f->depth.mipLevelOffset && !f->depth.layerOffset) {
            for (uint32_t i = 0; i < t->sunkHeld; i++) {  // (what is held for the colours stays: the draw may cover it)
                const Deko3DSunkClears::Clear &c = held.clears[i];
                const RenderRect r(c.rect.left, c.rect.top, c.rect.right, c.rect.bottom);
                float depth;
                memcpy(&depth, &c.value[0], sizeof(depth));
                clearDepthStencilNow((c.planes & Deko3DSunkClears::kDepth) != 0, (c.planes & Deko3DSunkClears::kStencil) != 0, depth, c.value[1], &r, 1);
            }
            addStat(GetDeko3DStats().clearsSent, t->sunkHeld);
            addStat(GetDeko3DStats().clearsStencilSent, 1);
            workSinceFragmentWait = true;
            t->writtenWaitEpoch = g_deko3dWaitEpoch.load(std::memory_order_relaxed);
        } else {
            sendSunkAlone(t, 0);
        }
        held.count = 0;
        uint32_t dropped = 0;
        const uint32_t zero[4] = {};
        held.Hold({0, 0, int32_t(t->desc.width), int32_t(t->desc.height)}, Deko3DSunkClears::kStencil, zero, dropped);
        t->sunkHeld = held.count;
        t->counts = {Deko3DMarkCounts::kNoCounts, 0};
        if (f && f->hasDepth && f->depthTexture == t)
            sunkBound = true;  // (the next draw looks at them, as after any clear)
    }

    // The bound depth target, if the next draw can be made beside its marks, and how.
    [[gnu::noinline, gnu::cold]] const Deko3DTexture *Deko3DCommandList::countsTaken(Deko3DMarkCounts::Plan &plan) const {
        const Deko3DGraphicsPipeline *const p = graphicsPipeline;
        const Deko3DTexture *const t = framebuffer && framebuffer->hasDepth ? framebuffer->depthTexture : nullptr;
        if (!t || !p || !p->valid || !p->stencilEnabled || !depthMark || !g_depthMarks.On(t->markedIn) || condNext || g_deko3dAblate ||
            boundGroups[6] != p->groupNumber[6])  // (a stencil reference set on its own)
            return nullptr;
        plan = Deko3DMarkCounts::Of(stencilTestOf(p));
        return t->counts.Takes(plan, nextCounts & Deko3DMarkCounts::kTriangles) ? t : nullptr;
    }

    // Somebody else looks at the stencil of 't', which is bound alone, or a draw does that cannot be made beside the marks: it gets the game's.
    [[gnu::noinline, gnu::cold]] void Deko3DCommandList::takeMarksOut(const Deko3DTexture *t) {
        const Deko3DGraphicsPipeline *const before = graphicsPipeline;
        const bool reference = before && before->valid && before->stencilEnabled && boundGroups[6] != before->groupNumber[6];  // (set on its own)
        const uint32_t mask = sampleMaskSet;
        if (!(mask & 1u))
            dkCmdBufSetSampleMask(cmd, 0xFFFFu);
        const DkViewport all = {0.0f, 0.0f, float(t->desc.width), float(t->desc.height), 0.0f, 1.0f};
        const DkScissor whole = {0, 0, t->desc.width, t->desc.height};
        dkCmdBufSetViewports(cmd, 0, &all, 1);
        setScissor(this, whole);
        for (const Deko3DGraphicsPipeline *p : g_takesMarksOut) {
            Deko3DCommandList::setPipeline(p);
            flushDescriptorInvalidate();
            noteUserClip();
            dkCmdBufDraw(cmd, p->primitive, 3, 1, 0, 0);
        }
        if (before)
            Deko3DCommandList::setPipeline(before);
        if (reference)
            setStencilReference(referenceSet);
        if (viewportCount) {
            dkCmdBufSetViewports(cmd, 0, viewports, viewportCount);
            for (uint32_t i = 0; i < viewportCount; i++)
                if (viewportsFlipped >> i & 1u)
                    flipViewport(cmd, i, viewports[i]);
        }
        if (!(mask & 1u))
            dkCmdBufSetSampleMask(cmd, mask & 0xFFFFu);
        drawNews = kDrawNews;
    }

    void Deko3DNextDrawCounts(RenderCommandList *commandList, uint32_t about) {
        Deko3DCommandList *cl = static_cast<Deko3DCommandList *>(commandList);
        if (!cl->depthMark)
            return;
        cl->nextDraw = Deko3DCommandList::kNextCounts;
        cl->nextCounts = about;
    }
    // ---- (port 1978)

    void Deko3DDepthMarksBegin(RenderCommandList *commandList, const RenderTexture *image, bool shared) {
        Deko3DCommandList *cl = static_cast<Deko3DCommandList *>(commandList);
        const Deko3DTexture *t = static_cast<const Deko3DTexture *>(image);
        const uint32_t cannot = (t->type != DkImageType_2D || t->aliasOf || t->rowAliased ? 1u : 0u) |
                               (Deko3DCommandList::sunkKept(t) ? 0u : Deko3DGetOptions().sunkStencil ? 2u : 4u);
        uint64_t loss = cannot ? Deko3DMarksLoss::Of(Deko3DMarksLoss::kImage, cannot) : 0;
        if (!loss && !(t->hasSunkClears() && t->sunk->held.Whole(Deko3DSunkClears::kStencil, t->desc.width, t->desc.height))) {
            loss = Deko3DMarksLoss::Of(Deko3DMarksLoss::kNoClear, t->sunkHeld | (t->hasSunkClears() ? t->sunk->held.Planes() << 8 : 0u));
            uint32_t clears = 0;
            for (uint32_t i = t->sunkHeld; i-- > 0;)
                if (const Deko3DSunkClears::Clear &c = t->sunk->held.clears[i]; c.planes & Deko3DSunkClears::kStencil)
                    loss = Deko3DMarksLoss::Part(++clears, c.rect.left, c.rect.top, c.rect.right, c.rect.bottom);
        }
        if (!loss && t->counts.state == Deko3DMarkCounts::kCounts)
            loss = Deko3DMarksLoss::Of(Deko3DMarksLoss::kCounts);
        if (!loss)
            t->counts = {};
        t->markedIn = 0;
        bool zeros = shared && !loss && g_takesMarksOut[0] && g_takesMarksOut[0]->valid && g_takesMarksOut[1]->valid;
        for (uint32_t i = 0; zeros && i < t->sunkHeld; i++)
            zeros = !(t->sunk->held.clears[i].planes & Deko3DSunkClears::kStencil) || !uint8_t(t->sunk->held.clears[i].value[1]);
        if (zeros)  // (a game that clears it to another number has its marks as long as it does not ask)
            cl->shareStencil(t);
        g_depthMarks.from = Deko3DGetOptions().marksFromFirst;  // port 1995
        t->markedIn = g_depthMarks.Begin(loss);
        cl->markTargets(cl->framebuffer && cl->framebuffer->hasDepth ? cl->framebuffer->depthTexture : nullptr);
    }

    void Deko3DDepthMark(RenderCommandList *commandList, uint32_t number) {
        Deko3DCommandList *cl = static_cast<Deko3DCommandList *>(commandList);
        if (!cl->depthMark)
            return;
        cl->markAlone = (number & Deko3DDepthMarks::kAlone) != 0;  // port 1998
        number &= ~Deko3DDepthMarks::kAlone;
        if (number > Deko3DMarkCounts::kMostMarks && cl->framebuffer->depthTexture->counts.state != Deko3DMarkCounts::kNone) [[unlikely]]
            number = 0;  // port 1978 (the renderer gives no such number then)
        g_depthMarks.numbered |= number != 0;  // port 1995
        cl->depthMark = uint16_t(number + 1);  // (the same as before: bindMark all the same, whose note on the depth's tiles is of each draw)
        cl->bindMark();
    }

    void Deko3DDepthMarksEnd(RenderCommandList *commandList, uint64_t address, uint32_t size, uint32_t count, uint32_t who) {
        Deko3DCommandList *cl = static_cast<Deko3DCommandList *>(commandList);
        const bool kept = g_depthMarks.End();
        cl->markTargets(cl->framebuffer && cl->framebuffer->hasDepth ? cl->framebuffer->depthTexture : nullptr);
        if (!address)
            return;
        const uint32_t words[4] = {kept ? count : 0u, 0u, 0u, 0u};
        Deko3DPushUniform(commandList, address, size, 0, words, sizeof(words));
        if (!kept)  // (before the count that says so)
            g_deko3dMarksWhy[who % std::size(g_deko3dMarksWhy)].store(g_depthMarks.why, std::memory_order_relaxed);
        g_deko3dMarks[who % std::size(g_deko3dMarks)].fetch_add(kept ? uint64_t(1) : uint64_t(1) << 32, std::memory_order_release);
    }
    // ---- (port 1976)

    // ---- Port 1289 (Deko3DOptions::sunkClears; plume_deko3d_sunk_clear.h): clears held until their target is used.

    // A clear of 't', bound through 'view': held (true), or to be made now (false; what is held and still counts was sent before it).
    // Multisampled 2D targets of one level and one layer, which nothing else lies over: a single-sampled one's clear costs a tenth
    // (Katamari's console: 0.03 ms against 0.29 at 1280x720).
    // Port 1545 (Deko3DOptions::coveredClears): that tenth as well, for the renderer's own colour targets (holdsColour): a pass that starts
    // with a clear and then draws over all of it (Katamari: four or five a frame) needs no clear (dropCovered).
    // Port 1530 (Deko3DOptions::sunkStencil): most of a depth target's whole clear is its stencil (the same console, 4x: the depth alone
    // 0.063 ms, a zero-bandwidth clear; with the stencil 0.276), and most passes never look at it. The stencil half stays held when the
    // depth is sent, until a draw's pipeline tests the stencil (stencilEnabled: also one that only writes it), a copy, or a read of a
    // target whose stencil has a view; the next whole clear covers it otherwise. Single-sampled depth targets as well, from a clear
    // with a stencil on.
    // Port 1454: what a clear reaches is the framebuffer's (Deko3DFramebuffer::measure).
    static Deko3DSunkClears::Rect cutClear(const RenderRect *r, uint32_t w, uint32_t h) {  // as the clears below make a scissor of a rect
        Deko3DSunkClears::Rect to;
        if (r) {
            to.left = std::max(r->left, 0);
            to.top = std::max(r->top, 0);
            to.right = int32_t(std::min<int64_t>(int64_t(to.left) + std::max(r->right - r->left, 0), w));
            to.bottom = int32_t(std::min<int64_t>(int64_t(to.top) + std::max(r->bottom - r->top, 0), h));
        } else {
            to.right = int32_t(w);
            to.bottom = int32_t(h);
        }
        return to;
    }

    [[gnu::noinline, gnu::cold]] static Deko3DTexture::SunkClears *newSunk(const Deko3DTexture *t) {
        t->sunk = std::make_unique<Deko3DTexture::SunkClears>();
        return t->sunk.get();
    }
    [[gnu::noinline]] static uint32_t coverSunk(const Deko3DTexture *t, uint32_t planes, const RenderRect *r, uint32_t w, uint32_t h) {
        const uint32_t dropped = t->sunk->held.Cover(cutClear(r, w, h), planes);
        t->sunkHeld = t->sunk->held.count;
        return dropped;
    }

    // Port 1664: Deko3DTexture::clearKind (only the thread that plays the commands asks). Not kept for one that has no image.
    [[gnu::noinline]] static uint32_t clearKindOf(const Deko3DTexture *t) {
        const bool depth = (t->desc.flags & RenderTextureFlag::DEPTH_TARGET) != 0;
        uint32_t kind = kClearKnown | (depth ? kClearDepthTarget : 0u);
        if (!t->valid)
            return kind;
        if (t->desc.mipLevels <= 1 && !t->aliasOf)
            kind |= t->type == DkImageType_2DMS ? kClearMulti : t->type != DkImageType_2D ? 0u : depth ? kClearStencil : kClearColour;
        t->clearKind = uint8_t(kind);
        return kind;
    }

    // What is held goes before another clear.
    [[gnu::noinline]] void Deko3DCommandList::sendSunkClear(const Deko3DTexture *t) {
        g_marksUse = Deko3DMarksLoss::Of(Deko3DMarksLoss::kOtherClear);  // port 1976
        sendSunkFor(t, 0);
        g_marksUse = 0;
    }

    // Port 1978: another clear of the stencil of 't' while it is shared. All of it: that is the game's stencil from here on. A part: what was there counts too.
    [[gnu::noinline, gnu::cold]] void Deko3DCommandList::leaveCounts(const Deko3DTexture *t, const RenderRect *rects, uint32_t rectsCount) {
        const Deko3DSunkClears::Rect all{0, 0, int32_t(t->desc.width), int32_t(t->desc.height)};
        if (t->counts.state == Deko3DMarkCounts::kCounts && !(rectsCount <= 1 && cutClear(rectsCount ? rects : nullptr, framebuffer->reachWidth, framebuffer->reachHeight).Holds(all)))
            sendSunkClear(t);
        t->counts = {};
    }

    bool Deko3DCommandList::holdClear(const Deko3DTexture *t, const DkImageView &view, uint32_t planes, const uint32_t (&value)[4],
                                      const RenderRect *rects, uint32_t rectsCount) {
        if (!t)
            return false;
        // (A 2DMS image has more than one sample and one layer: Deko3DTexture's constructor.)
        // Port 1664 (host code round 2, 2026-12-27): asked of one line of it (clearKind) and of the list (clearKinds), not of four and the options.
        const uint32_t about = t->clearKind ? t->clearKind : clearKindOf(t);
        uint32_t kind = about & clearKinds;
        if ((kind & kClearStencil) && !(planes & Deko3DSunkClears::kStencil) && !t->sunkHeld)  // port 1530
            kind = 0;
        const bool colour = (kind & kClearColour) && t->holdsColour;  // port 1545
        const bool holds = ((kind & (kClearMulti | kClearStencil)) || colour) && !t->rowAliased && !view.mipLevelOffset && !view.layerOffset;
        if (!holds && !t->sunkHeld)
            return false;
        const uint32_t w = framebuffer->reachWidth, h = framebuffer->reachHeight;
        const bool srgb = !(about & kClearDepthTarget) && framebuffer->colorCount && framebuffer->srgb[0];
        uint32_t dropped = 0;
        if (t->sunkHeld) {
            if (t->counts.state != Deko3DMarkCounts::kNone && (planes & Deko3DSunkClears::kStencil)) [[unlikely]]
                leaveCounts(t, rects, rectsCount);  // port 1978
            // Another view of the image or another sRGB state (the clear's colour is converted by it): the held ones go first, but
            // those this one covers.
            const DkImageView &v = t->sunk->view;
            if (!holds || v.format != view.format || v.type != view.type || t->sunk->srgb != srgb) {
                if (rectsCount <= 1)
                    dropped = coverSunk(t, planes, rectsCount ? rects : nullptr, w, h);
                if (t->sunkHeld)
                    sendSunkClear(t);
            }
        }
        if (holds) {
            Deko3DTexture::SunkClears *to = t->sunk.get();
            if (!to) [[unlikely]]
                to = newSunk(t);
            if (!t->sunkHeld) {
                to->view = view;
                to->srgb = srgb;
                to->read = false;
            }
            sunkBound = true;
            uint32_t i = 0;
            do {
                const Deko3DSunkClears::Rect r = cutClear(rectsCount ? rects + i : nullptr, w, h);
                while (!to->held.Hold(r, planes, value, dropped)) {  // no room: with none held there is
                    t->sunkHeld = to->held.count;
                    sendSunkClear(t);
                    sunkBound = true;
                }
            } while (++i < rectsCount);
            t->sunkHeld = to->held.count;
            addStat(GetDeko3DStats().clearsHeld, i);
            if (colour)
                addStat(GetDeko3DStats().clearsColourHeld, i);
        }
        if (dropped)
            addStat(GetDeko3DStats().clearsDropped, dropped);
        return holds;
    }

    // Port 1530: the stencil, when no view of it was ever made. (A colour target's clears have no such plane.)
    uint32_t Deko3DCommandList::sunkKept(const Deko3DTexture *t) {
        return Deko3DGetOptions().sunkStencil && !t->stencilViewed.load(std::memory_order_relaxed) ? Deko3DSunkClears::kStencil : 0u;
    }
    uint32_t Deko3DCommandList::sunkKeptByDraw() const {
        const Deko3DGraphicsPipeline *p = graphicsPipeline;
        const Deko3DTexture *t = framebuffer && framebuffer->hasDepth ? framebuffer->depthTexture : nullptr;
        if (nextDraw == kNextCounts && p && p->stencilEnabled) [[unlikely]] {  // port 1978
            Deko3DMarkCounts::Plan plan;
            return countsTaken(plan) ? sunkKept(t) : 0u;
        }
        return t && p && !p->stencilEnabled ? sunkKept(t) : 0u;
    }

    // A copy or a resolve is about to use a texture that still has clears held.
    // Port 1530: its stencil's, left when it moved to be sampled. One read layout after another is no move for the renderer
    // (MoveLayoutLocked), so no barrier came: this is it. It sends them, decompresses a depth and orders the copy after both.
    [[gnu::noinline, gnu::cold]] void Deko3DCommandList::settleSunk(const Deko3DTexture *t, RenderTextureLayout layout) {
        if (!t->sunk->read) {
            g_marksUse = Deko3DMarksLoss::Of(Deko3DMarksLoss::kCopy, uint8_t(layout));  // port 1976
            sendSunkFor(t, 0);
            g_marksUse = 0;
            return;
        }
        const RenderTextureBarrier b(const_cast<Deko3DTexture *>(t), layout);
        barriers(RenderBarrierStage::COPY, nullptr, 0, &b, 1);
    }

    // Port 1979: as settleSunk, for a shader that reads the stencil of an image moved to be sampled.
    [[gnu::noinline, gnu::cold]] void Deko3DReadsStencil(RenderCommandList *commandList, const RenderTexture *image) {
        const Deko3DTexture *t = static_cast<const Deko3DTexture *>(image);
        if (!t->hasSunkClears())
            return;
        Deko3DCommandList *cl = static_cast<Deko3DCommandList *>(commandList);
        g_marksUse = Deko3DMarksLoss::Of(Deko3DMarksLoss::kCopy, uint8_t(RenderTextureLayout::SHADER_READ));
        cl->sendSunkFor(t, 0);
        g_marksUse = 0;
        const RenderTextureBarrier b(const_cast<Deko3DTexture *>(t), RenderTextureLayout::SHADER_READ);
        cl->barriers(RenderBarrierStage::GRAPHICS, nullptr, 0, &b, 1);
    }

    // The clears held for the bound targets, before a draw into them (or a use of one of them).
    void Deko3DCommandList::sendSunkBound(uint32_t keep) {
        sunkBound = sunkStencil = false;
        const Deko3DFramebuffer *f = framebuffer;
        if (!f)
            return;
        for (uint32_t i = 0; i <= f->colorCount; i++) {
            const bool depth = i == f->colorCount;
            const Deko3DTexture *t = depth ? (f->hasDepth ? f->depthTexture : nullptr) : f->colorTextures[i];
            if (!t || !t->hasSunkClears())
                continue;
            const DkImageView &bound = depth ? f->depth : f->colors[i];
            const DkImageView &v = t->sunk->view;
            const uint32_t left = depth ? keep : 0u;
            if (!t->sunk->held.Within(f->reachWidth, f->reachHeight) || v.format != bound.format || v.type != bound.type ||
                bound.mipLevelOffset || bound.layerOffset || (!depth && t->sunk->srgb != f->srgb[0]) ||
                (depth && !keep && t->counts.state == Deko3DMarkCounts::kCounts)) {  // port 1978
                // Port 1979: what this use does not look at stays here too (a colour target smaller than the depth sent the stencil's with the first draw).
                if (t->sunk->held.Planes() & ~left)
                    sendSunkAlone(t, left);
                if (t->sunkHeld) {
                    sunkStencil = true;
                    sunkBound = !graphicsPipeline || graphicsPipeline->stencilEnabled;
                } else {
                    readAgain(depth && t->sunk->read);
                }
                continue;
            }
            if (depth && t->markedIn && (t->sunk->held.Planes() & ~left & Deko3DSunkClears::kStencil)) [[unlikely]]
                loseMarks(t, 0);  // port 1976 (before clearDepthStencilNow would call it a clear made at once)
            uint32_t sent = 0, stencil = 0;
            // Port 1454: read where they lie (they were copied, 292 bytes): what makes a clear never holds one.
            PLUME_FEW_TURNS
            for (const Deko3DSunkClears::Clear *c = t->sunk->held.clears, *const end = c + t->sunkHeld; c != end; ++c) {
                const uint32_t planes = c->planes & ~left;
                if (!planes)
                    continue;
                if (!sent++)
                    workSinceFragmentWait = true;
                const RenderRect r(c->rect.left, c->rect.top, c->rect.right, c->rect.bottom);
                float v[4];
                memcpy(v, c->value, sizeof(v));
                if (depth) {
                    stencil += (planes & Deko3DSunkClears::kStencil) != 0;
                    clearDepthStencilNow((planes & Deko3DSunkClears::kDepth) != 0, (planes & Deko3DSunkClears::kStencil) != 0, v[0],
                                         c->value[1], &r, 1);
                } else {
                    clearColorNow(i, RenderColor(v[0], v[1], v[2], v[3]), &r, 1);
                }
            }
            leaveSunk(t, left, sent, stencil);
            if (sent)
                t->writtenWaitEpoch = g_deko3dWaitEpoch.load(std::memory_order_relaxed);
            if (t->sunkHeld) {  // port 1530: until a pipeline tests the stencil; the one bound now may (a use of a target, not a draw)
                sunkStencil = true;
                sunkBound = !graphicsPipeline || graphicsPipeline->stencilEnabled;
            } else {
                readAgain(depth && t->sunk->read);
            }
        }
    }

    // Port 1545: the next command is a draw that writes every pixel of 't' and needs nothing of it (the renderer's proof). Not when that
    // draw would not be recorded, or not whole (Deko3DDiscardNextDraw, Deko3DNextDrawBehind, a sample mask), nor when the targets are not
    // what the proof was about: then they are sent, as before any draw.
    [[gnu::noinline]] void Deko3DCommandList::dropCovered(const Deko3DTexture *t) {
        const Deko3DFramebuffer *f = framebuffer;
        if (!t || !t->hasSunkClears() || !f || f->colorCount != 1 || f->colorTextures[0] != t || t->type != DkImageType_2D ||
            f->colors[0].mipLevelOffset || f->colors[0].layerOffset || !graphicsPipeline || !graphicsPipeline->valid ||
            nextDraw != kNextPlain || !(sampleMaskSet & 1u) || g_deko3dAblate || t->desc.width > f->reachWidth ||
            t->desc.height > f->reachHeight)
            return;
        addStat(GetDeko3DStats().clearsDropped, t->sunkHeld);
        addStat(GetDeko3DStats().clearsCovered, t->sunkHeld);
        t->sunkHeld = t->sunk->held.count = 0;
    }

    // Port 1530: a stencil's clears were sent while the bound depth target may be sampled (a move from one read layout to another is
    // none for the renderer): decompressed again, and what samples it waits for that.
    inline void Deko3DCommandList::readAgain(bool read) {
        if (!read)
            return;
        resolveBoundDepth(true);
        flushBarriersRaw();
    }

    // Held clears of a texture were sent, all but the planes in 'keep': 'sent' of them, 'stencil' with a stencil; counted.
    void Deko3DCommandList::leaveSunk(const Deko3DTexture *t, uint32_t keep, uint32_t sent, uint32_t stencil) {
        if (keep)
            t->sunk->held.Leave(keep);
        else
            t->sunk->held.count = 0;
        t->sunkHeld = t->sunk->held.count;
        if (stencil) {
            t->counts = {};  // port 1978
            if (t->markedIn) [[unlikely]]
                loseMarks(t, 0);  // port 1976
        }
        addStat(GetDeko3DStats().clearsSent, sent);
        addStat(GetDeko3DStats().clearsStencilSent, stencil);
        addStat(GetDeko3DStats().clearsStencilLeft, t->sunkHeld != 0);
    }

    // A target's held clears with it bound alone, then the framebuffer again (as resolveUnboundDepth).
    [[gnu::noinline]] void Deko3DCommandList::sendSunkAlone(const Deko3DTexture *t, uint32_t keep) {
        const uint32_t count = t->sunkHeld;
        flushBarriers();
        emitBarrier(DkBarrier_Fragments, 0);  // after whatever last used it (its move to a target's layout may be long past)
        Deko3DCondDraws::read(t->condDraw);
        t->usedWaitEpoch = t->writtenWaitEpoch = g_deko3dWaitEpoch.load(std::memory_order_relaxed);
        const bool depth = (t->desc.flags & RenderTextureFlag::DEPTH_TARGET) != 0;
        const DkImageView *color[1] = {&t->sunk->view};
        dkCmdBufBindRenderTargets(cmd, color, depth ? 0 : 1, depth ? &t->sunk->view : nullptr);
        boundTargetsSerial = 0;
        workSinceFragmentWait = true;
        if (!depth)
            writeFramebufferSrgb(this, t->sunk->srgb);
        uint32_t sent = 0, stencil = 0;
        const bool counts = depth && !keep && t->counts.state == Deko3DMarkCounts::kCounts;  // port 1978: the clear is no longer what the game sees
        if (counts) [[unlikely]] {
            if (t->markedIn)
                loseMarks(t, 0);
            takeMarksOut(t);
        }
        for (uint32_t k = 0; k < count; k++) {
            const Deko3DSunkClears::Clear &c = t->sunk->held.clears[k];
            uint32_t planes = c.planes & ~keep;
            if (counts) {
                stencil += (planes & Deko3DSunkClears::kStencil) != 0;
                planes &= ~Deko3DSunkClears::kStencil;
            }
            if (!planes)
                continue;
            sent++;
            const DkScissor s = {uint32_t(c.rect.left), uint32_t(c.rect.top), uint32_t(c.rect.right - c.rect.left),
                                 uint32_t(c.rect.bottom - c.rect.top)};
            setScissor(this, s);
            float v[4];
            memcpy(v, c.value, sizeof(v));
            if (depth) {
                stencil += (planes & Deko3DSunkClears::kStencil) != 0;
                dkCmdBufClearDepthStencil(cmd, (planes & Deko3DSunkClears::kDepth) != 0, v[0],
                                          (planes & Deko3DSunkClears::kStencil) ? 0xFF : 0, uint8_t(c.value[1]));
            } else {
                dkCmdBufClearColorFloat(cmd, 0, DkColorMask_RGBA, v[0], v[1], v[2], v[3]);
            }
        }
        leaveSunk(t, keep, sent, stencil);
        if (depth) {  // as a clear and the bind point left: compressed tiles, decompressed here or by the read that needs it
            t->depthUnresolved = true;
            const bool bound = framebuffer && framebuffer->hasDepth && framebuffer->depthTexture == t;
            if (t->compressed && Deko3DGetOptions().depthResolve) {
                if (bound) {
                    depthDirty = true;
                } else if (Deko3DGetOptions().depthResolveLazy) {
                    t->depthPending = true;
                    t->depthPendingView = t->sunk->view;
                } else if (!lazyResolvable(t)) {
                    dkCmdBufResolveDepthValues(cmd);
                    t->depthUnresolved = false;
                    drawNews = kDrawNews;  // port 1663 (as at each of these: the next draw notes its writes again)
                }
            }
        }
        restoreScissors();
        bindTargetsAgain();
        srgbSet = 0xFFu;
        if (framebuffer) {
            srgbSet = framebuffer->colorCount && framebuffer->srgb[0];
            writeFramebufferSrgb(this, srgbSet != 0);
        }
        // The next bind or draw writes a target the GPU is still clearing for: no wait is needed for that (one pipeline), but the
        // epochs above must not be older than this work.
        addStat(GetDeko3DStats().clearsSentAlone, sent);
    }

    [[gnu::noinline]] void Deko3DCommandList::sendSunkFor(const Deko3DTexture *t, uint32_t keep) {
        if (keep && !(t->sunk->held.Planes() & ~keep))
            return;  // port 1530: nothing held that this use looks at
        if (framebuffer && boundTargetsSerial == framebuffer->serial) {
            bool bound = framebuffer->hasDepth && framebuffer->depthTexture == t;
            PLUME_FEW_TURNS
            for (uint32_t i = 0; i < framebuffer->colorCount; i++)
                bound |= framebuffer->colorTextures[i] == t;
            if (bound) {
                sendSunkBound(keep);
                return;
            }
        }
        sendSunkAlone(t, keep);
    }

    void Deko3DCommandList::clearColor(uint32_t attachmentIndex, RenderColor color, const RenderRect *rects, uint32_t rectsCount) {
        if (framebuffer && attachmentIndex < framebuffer->colorCount) {  // port 1289
            static_assert(sizeof(color) == 16 && offsetof(RenderColor, r) == 0 && offsetof(RenderColor, a) == 12);
            uint32_t value[4];
            memcpy(value, &color, sizeof(value));
            if (holdClear(framebuffer->colorTextures[attachmentIndex], framebuffer->colors[attachmentIndex],
                          Deko3DSunkClears::kColour, value, rects, rectsCount))
                return;
        }
        clearColorNow(attachmentIndex, color, rects, rectsCount);
    }

    void Deko3DCommandList::clearDepthStencil(bool clearDepth, bool clearStencil, float depthValue, uint32_t stencilValue, const RenderRect *rects, uint32_t rectsCount) {
        if (framebuffer && framebuffer->hasDepth && (clearDepth || clearStencil)) {  // port 1289
            uint32_t value[4] = {0, clearStencil ? (stencilValue & 0xFFu) : 0u, 0, 0};
            if (clearDepth)
                memcpy(&value[0], &depthValue, sizeof(depthValue));
            if (holdClear(framebuffer->depthTexture, framebuffer->depth,
                          (clearDepth ? Deko3DSunkClears::kDepth : 0u) | (clearStencil ? Deko3DSunkClears::kStencil : 0u), value, rects,
                          rectsCount))
                return;
        }
        clearDepthStencilNow(clearDepth, clearStencil, depthValue, stencilValue, rects, rectsCount);
    }

    [[gnu::noinline, gnu::cold]] static void noteClear(const char *token) {
        if (Deko3DGetOptions().diagBarriers)
            Deko3DCommandList::bumpStat(GetDeko3DStats().diagClears);  // sasrt-nx (2026-11-08): the census
        if (g_deko3dTrace)
            Deko3DTraceToken(token);
    }

    // Port 1454: a clear's rectangle (null: the whole target) and what comes before it: one form of what stood here four times.
    // deko3d's clears go through scissor 0 (it enables the clear's scissor flag): a rectangle is a scissor.
    [[gnu::noinline]] void Deko3DCommandList::clearScissor(const RenderRect *r, const char *token) {
        DkScissor s = {0, 0, 16384, 16384};
        if (r)
            s = {uint32_t(std::max(r->left, 0)), uint32_t(std::max(r->top, 0)), uint32_t(std::max(r->right - r->left, 0)),
                 uint32_t(std::max(r->bottom - r->top, 0))};
        setScissor(this, s);
        flushBarriers();
        if (uint32_t(Deko3DGetOptions().diagBarriers) | uint32_t(g_deko3dTrace)) [[unlikely]]
            noteClear(token);
    }

    [[gnu::noinline]] void Deko3DCommandList::clearColorNow(uint32_t attachmentIndex, RenderColor color, const RenderRect *rects, uint32_t rectsCount) {
#if defined(PLUME_DEKO3D_GUARDS)
        if (g_traceClears.fetch_add(1) < 40) {
            const Deko3DFramebuffer *f = framebuffer;
            logf("trace clear: target %u of %u (%ux%u, image format %d) to (%.3f %.3f %.3f %.3f), %u rects%s", attachmentIndex,
                 f ? f->colorCount : 0, f ? f->width : 0, f ? f->height : 0,
                 f && attachmentIndex < f->colorCount ? int(f->colors[attachmentIndex].pImage ? 0 : -1) : -2, color.r, color.g,
                 color.b, color.a, rectsCount, rectsCount ? "" : " (whole target)");
        }
#endif
        uint32_t i = 0;
        do {
            clearScissor(rectsCount ? rects + i : nullptr, "Cc");
            dkCmdBufClearColorFloat(cmd, attachmentIndex, DkColorMask_RGBA, color.r, color.g, color.b, color.a);
        } while (++i < rectsCount);
        restoreScissors();
    }

    [[gnu::noinline]] void Deko3DCommandList::clearDepthStencilNow(bool clearDepth, bool clearStencil, float depthValue, uint32_t stencilValue, const RenderRect *rects, uint32_t rectsCount) {
        // pgr3-nx (diagnostic, A/B 452): the scene's depth kept from the frame before: what hidden pixels cost, in a parked scene.
        if ((g_deko3dAblate & 0x20000u) && framebuffer && framebuffer->width == 1229) [[unlikely]]
            clearDepth = false;
        uint32_t i = 0;
        do {
            clearScissor(rectsCount ? rects + i : nullptr, "Cd");
            if (clearDepth || clearStencil) [[likely]]
                dkCmdBufClearDepthStencil(cmd, clearDepth, depthValue, clearStencil ? 0xFF : 0, uint8_t(stencilValue));
        } while (++i < rectsCount);
        restoreScissors();
        // sasrt-nx (2026-10-21, Deko3DOptions::depthResolve): a clear leaves compressed tiles.
        if (framebuffer && framebuffer->hasDepth && framebuffer->depthCompressed && Deko3DGetOptions().depthResolve)
            depthDirty = true;
        if (framebuffer && framebuffer->depthTexture) {
            framebuffer->depthTexture->depthUnresolved = true;  // sasrt-nx (2026-11-08, preciseDepthResolve)
            if (clearStencil && framebuffer->depthTexture->markedIn) [[unlikely]]
                loseMarks(framebuffer->depthTexture, Deko3DMarksLoss::Of(Deko3DMarksLoss::kClearNow, uint8_t(stencilValue) | uint64_t(uint16_t(rectsCount)) << 8));  // port 1976
        }
    }

    // Port 161 (from fnxf_xiii): see copyRunFenced (plume_deko3d.h).
    void Deko3DCommandList::beforeBufferCopy() {
        if (pendingBarrier && copyRunFenced && Deko3DGetOptions().copyRunBarriers) {
            pendingBarrierMode = DkBarrier_Full;
            return;
        }
        flushBarriersRaw();
    }

    void Deko3DCommandList::copyBufferRegion(RenderBufferReference dst, RenderBufferReference src, uint64_t size) {
        const Deko3DBuffer *d = static_cast<const Deko3DBuffer *>(dst.ref);
        const Deko3DBuffer *s = static_cast<const Deko3DBuffer *>(src.ref);
        if (!d || !s || size == 0)
            return;
        beforeBufferCopy();  // port 161
        addStat(GetDeko3DStats().copyBuffer);  // banjo-nx (2026-10-19)
        if (g_deko3dTrace)
            Deko3DTraceToken("K");  // sasrt-nx (2026-11-08, the trace)
        workSinceFragmentWait = true;  // sasrt-nx (2026-11-08, leanBarrierSkip)
        dkCmdBufCopyBuffer(cmd, s->gpu + src.offset, d->gpu + dst.offset, uint32_t(size));
    }

    [[gnu::noinline]] static DkImageView subresourceView(const Deko3DTexture *t, uint32_t mip, uint32_t layer) {
        DkImageView v = t->defaultView();
        v.mipLevelOffset = uint8_t(mip);
        v.mipLevelCount = 1;
        if (t->type == DkImageType_2DArray || t->type == DkImageType_Cubemap || t->type == DkImageType_CubemapArray ||
            t->type == DkImageType_1DArray || t->type == DkImageType_2DMSArray) {
            v.layerOffset = uint16_t(layer);
            v.layerCount = 1;
        }
        return v;
    }

    static uint32_t mipDim(uint32_t d, uint32_t mip) { return std::max<uint32_t>(d >> mip, 1); }

    // Bytes per block of a plume format, and its block width (1 for uncompressed).
    static uint32_t blockBytes(RenderFormat f) {
        switch (f) {
        case RenderFormat::BC1_TYPELESS: case RenderFormat::BC1_UNORM: case RenderFormat::BC1_UNORM_SRGB:
        case RenderFormat::BC4_TYPELESS: case RenderFormat::BC4_UNORM: case RenderFormat::BC4_SNORM:
            return 8;
        case RenderFormat::BC2_TYPELESS: case RenderFormat::BC2_UNORM: case RenderFormat::BC2_UNORM_SRGB:
        case RenderFormat::BC3_TYPELESS: case RenderFormat::BC3_UNORM: case RenderFormat::BC3_UNORM_SRGB:
        case RenderFormat::BC5_TYPELESS: case RenderFormat::BC5_UNORM: case RenderFormat::BC5_SNORM:
        case RenderFormat::BC6H_TYPELESS: case RenderFormat::BC6H_UF16: case RenderFormat::BC6H_SF16:
        case RenderFormat::BC7_TYPELESS: case RenderFormat::BC7_UNORM: case RenderFormat::BC7_UNORM_SRGB:
            return 16;
        default:
            return RenderFormatSize(f);
        }
    }

    // sasrt-nx (2026-11-08, Deko3DOptions::trackedTargetWait, trackedImageInvalidate): a texture a copy, resolve, blit
    // or decompression uses now: the next move into a target layout waits for it (and a read move drops the cache).
    // Port 1174: 'read' false for a decompression, which changes no texel: a draw that may be left out still may.
    static inline void markUsed(const RenderTexture *texture, bool read = true) {
        if (const Deko3DTexture *t = static_cast<const Deko3DTexture *>(texture)) {
            if (read)
                Deko3DCondDraws::read(t->condDraw);  // port 1174
            t->usedWaitEpoch = relaxed(g_deko3dWaitEpoch);
            t->writtenWaitEpoch = t->usedWaitEpoch;  // sasrt-nx (2026-11-08, trackedReadWait): a write, or so taken
            t->sampledEpoch = relaxed(g_deko3dTexDropEpoch);
        }
    }

    // Port 1455 (host code round, 2026-12-27): what the copies, resolves and blits have in common, once (each had all of it).
    // Before anything else: the clears held for either texture sent (port 1289), both marked as used now. True: both can be used.
    [[gnu::noinline]] bool Deko3DCommandList::useTextures(const RenderTexture *dst, const RenderTexture *src) {
        const Deko3DTexture *d = static_cast<const Deko3DTexture *>(dst), *s = static_cast<const Deko3DTexture *>(src);
        sunkUse(d, RenderTextureLayout::COPY_DEST);
        sunkUse(s, RenderTextureLayout::COPY_SOURCE);
        markUsed(d);  // sasrt-nx (2026-11-08)
        markUsed(s);
        return d && s && d->valid && s->valid;
    }

    // Right before the copy's own command: what is pending first, then its count, its token in the trace, and that there is work.
    [[gnu::noinline, gnu::noclone]] void Deko3DCommandList::startCopy(std::atomic<uint64_t> &count, bool traced) {
        flushBarriers();
        addStat(count);  // banjo-nx (2026-10-19)
        if (traced && g_deko3dTrace) [[unlikely]]
            Deko3DTraceToken("K");  // sasrt-nx (2026-11-08, the trace)
        workSinceFragmentWait = true;  // sasrt-nx (2026-11-08, leanBarrierSkip)
    }

    // A buffer's side of a copy with a texture of this format.
    [[gnu::noinline]] static DkCopyBuf footprintOf(const RenderTextureCopyLocation &l, const Deko3DBuffer *b, RenderFormat format) {
        const auto &fp = l.placedFootprint;
        const uint32_t bw = RenderFormatBlockWidth(format);
        const uint32_t rowBytes = (fp.rowWidth + bw - 1) / bw * blockBytes(format);
        const uint32_t rows = (fp.height + bw - 1) / bw;
        return {b->gpu + fp.offset, rowBytes, rowBytes * rows};
    }

    static DkImageRect boxRect(const RenderBox &b) {
        return {uint32_t(b.left), uint32_t(b.top), uint32_t(b.front), uint32_t(b.right - b.left), uint32_t(b.bottom - b.top),
                uint32_t(std::max(b.back - b.front, 1))};
    }

    // renut-ultimate (port 64, 2026-11-10, sasrt-nx's GPU hang): never past either image (deko3d does not check). Both rectangles
    // begin inside theirs; they shrink alike. 'kind': 0 a copy, 1 a resolve's blit.
    [[gnu::noinline, gnu::cold]] static void noteCut(int kind, const DkImageRect &from, const DkImageRect &to, uint32_t w, uint32_t h,
                                                     uint32_t sw, uint32_t sh, uint32_t dw, uint32_t dh) {
        static std::atomic<uint32_t> logged[2]{};
        if (logged[kind].fetch_add(1) < 16)
            logf("%s clamped: %ux%u to %ux%u (source %ux%u at (%u, %u), destination %ux%u at (%u, %u))",
                 kind ? "resolve blit" : "image copy", from.width, from.height, w, h, sw, sh, from.x, from.y, dw, dh, to.x, to.y);
    }
    static void cutToImages(int kind, DkImageRect &from, DkImageRect &to, uint32_t sw, uint32_t sh, uint32_t dw, uint32_t dh) {
        const uint32_t w = std::min({from.width, sw - from.x, dw - to.x});
        const uint32_t h = std::min({from.height, sh - from.y, dh - to.y});
        if (w != from.width || h != from.height) [[unlikely]]
            noteCut(kind, from, to, w, h, sw, sh, dw, dh);
        from.width = to.width = w;
        from.height = to.height = h;
    }

    [[gnu::noinline, gnu::cold]] static void noteCopyRefused(const DkImageRect &from, const DkImageRect &to, uint32_t sw, uint32_t sh,
                                                             uint32_t dw, uint32_t dh) {
        static std::atomic<uint32_t> logged{0};
        if (logged.fetch_add(1) < 16)
            logf("image copy refused: source %ux%u at (%u, %u), destination %ux%u at (%u, %u)", sw, sh, from.x, from.y, dw, dh, to.x, to.y);
    }

    void Deko3DCommandList::copyTextureRegion(const RenderTextureCopyLocation &dstLoc, const RenderTextureCopyLocation &srcLoc, uint32_t dstX, uint32_t dstY, uint32_t dstZ, const RenderBox *srcBox) {
        const bool both = useTextures(dstLoc.texture, srcLoc.texture);
#if defined(PLUME_DEKO3D_GUARDS)
        if (g_traceCopies.fetch_add(1) < 60) {
            auto describe = [](const RenderTextureCopyLocation &l, char *out, size_t n) {
                if (l.type == RenderTextureCopyType::PLACED_FOOTPRINT)
                    snprintf(out, n, "buffer (%ux%u, format %d, row %u texels)", l.placedFootprint.width, l.placedFootprint.height,
                             int(l.placedFootprint.format), l.placedFootprint.rowWidth);
                else {
                    const Deko3DTexture *t = static_cast<const Deko3DTexture *>(l.texture);
                    snprintf(out, n, "texture %p (%ux%u, format %d, mip %u layer %u)", (const void *)t, t ? t->desc.width : 0,
                             t ? t->desc.height : 0, t ? int(t->desc.format) : -1, l.subresource.mipLevel, l.subresource.arrayIndex);
                }
            };
            char a[160], b[160];
            describe(srcLoc, a, sizeof(a));
            describe(dstLoc, b, sizeof(b));
            logf("trace copy: %s -> %s at (%u, %u, %u)%s", a, b, dstX, dstY, dstZ, srcBox ? " (box)" : "");
        }
#endif
        if (dstLoc.type == RenderTextureCopyType::SUBRESOURCE && srcLoc.type == RenderTextureCopyType::PLACED_FOOTPRINT) {
            const Deko3DTexture *t = static_cast<const Deko3DTexture *>(dstLoc.texture);
            const Deko3DBuffer *b = static_cast<const Deko3DBuffer *>(srcLoc.buffer);
            if (!t || !t->valid || !b)
                return;
            const auto &fp = srcLoc.placedFootprint;
            const DkCopyBuf src = footprintOf(srcLoc, b, t->desc.format);
            DkImageView v = subresourceView(t, dstLoc.subresource.mipLevel, dstLoc.subresource.arrayIndex);
            const bool layered = t->type == DkImageType_3D;
            const DkImageRect rect = {dstX, dstY, layered ? dstZ : 0, fp.width, fp.height, std::max<uint32_t>(fp.depth, 1)};
            startCopy(GetDeko3DStats().copyUpload, true);
            dkCmdBufCopyBufferToImage(cmd, &src, &v, &rect, 0);
            invalidateZcullAfterCopy(t);  // banjo-nx (2026-10-18): an upload into a depth target, the same as a copy
        }
        else if (dstLoc.type == RenderTextureCopyType::PLACED_FOOTPRINT && srcLoc.type == RenderTextureCopyType::SUBRESOURCE) {
            const Deko3DTexture *t = static_cast<const Deko3DTexture *>(srcLoc.texture);
            const Deko3DBuffer *b = static_cast<const Deko3DBuffer *>(dstLoc.buffer);
            if (!t || !t->valid || !b)
                return;
            const auto &fp = dstLoc.placedFootprint;
            const DkCopyBuf dst = footprintOf(dstLoc, b, t->desc.format);
            DkImageView v = subresourceView(t, srcLoc.subresource.mipLevel, srcLoc.subresource.arrayIndex);
            DkImageRect rect;
            if (srcBox)
                rect = boxRect(*srcBox);
            else
                rect = {0, 0, 0, fp.width, fp.height, std::max<uint32_t>(fp.depth, 1)};
            // The copy engine finishes, and its writes leave the GPU's L2, before the CPU reads them (after a fence).
            // sasrt-nx (2026-11-08, Deko3DOptions::readbackMerge): both full barriers as pending ones: the first with the
            // pending one before it (the texture's move into the copy layout), the second with the next one after the
            // copy (its move back), each emitted before the next work or at the list's end.
            const bool merge = Deko3DGetOptions().mergeBarriers && Deko3DGetOptions().readbackMerge;
            if (merge) {
                bumpRound<6>();
                pendingBarrierMode = DkBarrier_Full;
                pendingBarrierInvalidate |= DkInvalidateFlags_Image;
                pendingBarrierWhy |= Deko3DWhyCopy | (pendingBarrier ? uint32_t(Deko3DWhyMerged) : 0u);
                pendingBarrier = true;
            } else {
                flushBarriers();
                dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_Image);
            }
            startCopy(GetDeko3DStats().copyReadback, true);
            dkCmdBufCopyImageToBuffer(cmd, &v, &rect, &dst, 0);
            if (merge) {
                flushBarriers();
                pendingBarrierMode = DkBarrier_Full;
                pendingBarrierInvalidate |= DkInvalidateFlags_L2Cache;
                pendingBarrierWhy = Deko3DWhyCopy;
                pendingBarrier = true;
            } else {
                flushBarriers();
                dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_L2Cache);
            }
        }
        else {
            const Deko3DTexture *dt = static_cast<const Deko3DTexture *>(dstLoc.texture);
            const Deko3DTexture *st = static_cast<const Deko3DTexture *>(srcLoc.texture);
            if (!both)
                return;
            DkImageView dv = subresourceView(dt, dstLoc.subresource.mipLevel, dstLoc.subresource.arrayIndex);
            DkImageView sv = subresourceView(st, srcLoc.subresource.mipLevel, srcLoc.subresource.arrayIndex);
            const uint32_t sw = mipDim(st->desc.width, srcLoc.subresource.mipLevel);
            const uint32_t sh = mipDim(st->desc.height, srcLoc.subresource.mipLevel);
            const uint32_t dw = mipDim(dt->desc.width, dstLoc.subresource.mipLevel);
            const uint32_t dh = mipDim(dt->desc.height, dstLoc.subresource.mipLevel);
            DkImageRect srect;
            if (srcBox)
                srect = boxRect(*srcBox);
            else
                srect = {0, 0, 0, sw, sh, st->type == DkImageType_3D ? mipDim(st->desc.depth, srcLoc.subresource.mipLevel) : 1};
            DkImageRect drect = {dstX, dstY, dt->type == DkImageType_3D ? dstZ : 0, srect.width, srect.height, srect.depth};
            if (srect.x >= sw || srect.y >= sh || drect.x >= dw || drect.y >= dh) [[unlikely]] {
                noteCopyRefused(srect, drect, sw, sh, dw, dh);
                return;
            }
            cutToImages(0, srect, drect, sw, sh, dw, dh);
            startCopy(GetDeko3DStats().copyImage, true);
            dkCmdBufCopyImage(cmd, &sv, &srect, &dv, &drect, 0);
            invalidateZcullAfterCopy(dt);
        }
    }

    void Deko3DCommandList::invalidateZcullAfterCopy(const Deko3DTexture *dst) {
        dst->depthUnresolved = true;  // sasrt-nx (2026-11-08, preciseDepthResolve): written by a copy
        // banjo-nx (2026-10-18): deko3d drops the Zcull data only when another depth target is bound; a copy into the
        // bound one (the copy engine does not update Zcull) leaves it describing the old depth, which would cull draws
        // the new depth passes.
        // sasrt-nx (2026-10-30): the braces. Without them only flushBarriers was conditional and the Zcull
        // invalidate was recorded after every copy and upload, into any texture, with Zcull on or off. With the queue's
        // Zcull off (banjo_deko3d_zcull = false) sasrt-nx's console stopped during the boot twice (its newlogs6), most
        // likely this: a Zcull invalidate on a queue without a Zcull context.
        if (Deko3DGetOptions().zcull && (dst->desc.flags & RenderTextureFlag::DEPTH_TARGET)) {
            flushBarriers();
            dkCmdBufBarrier(cmd, DkBarrier_None, DkInvalidateFlags_Zcull);
        }
    }

    // renut-ultimate (2026-11-08, Deko3DOptions::depthResolveLazy).
    // Port 426 (Theft4-NX; plume_deko3d.h).
    void Deko3DInvalidateZcull(RenderCommandList *commandList) {
        Deko3DCommandList *cl = static_cast<Deko3DCommandList *>(commandList);
        if (!cl || !Deko3DGetOptions().zcull)
            return;
        cl->flushBarriers();
        dkCmdBufBarrier(cl->cmd, DkBarrier_None, DkInvalidateFlags_Zcull);
    }

    void Deko3DCommandList::deferBoundDepth() {
        if (!depthDirty)
            return;
        if (!framebuffer || !framebuffer->hasDepth || !framebuffer->depthTexture) {
            resolveBoundDepth(false);
            return;
        }
        depthDirty = false;
        drawNews = kDrawNews;  // port 1663
        const Deko3DTexture *t = framebuffer->depthTexture;
        t->depthPending = true;
        t->depthPendingView = framebuffer->depth;
        addStat(GetDeko3DStats().depthResolvesDeferred);
    }

    void Deko3DCommandList::resolvePendingDepth(const Deko3DTexture *t, bool rebind) {
        if (!t->depthPending)
            return;
        t->depthPending = false;
        flushBarriers();
        // renut-ultimate (2026-11-13, sasrt-nx's finding merging port 45): as resolveUnboundDepth. The texture used and
        // written now (trackedTargetWait, trackedReadWait: the read's barrier recorded next waits for this decompression);
        // work since the last fragment wait (leanBarrierSkip); the bound targets' serial dropped (sameTargetsKept: with no
        // framebuffer to bind again, or rebind false, the GPU has only this view bound, and the next setFramebuffer of the
        // last bound framebuffer skipped its bind: draws with no targets); the image known decompressed
        // (preciseDepthResolve).
        markUsed(t, false);  // port 1174: in place, nobody's read
        if (g_deko3dTrace)
            Deko3DTraceToken("Z");
        dkCmdBufBindRenderTargets(cmd, nullptr, 0, &t->depthPendingView);
        boundTargetsSerial = 0;
        workSinceFragmentWait = true;
        dkCmdBufResolveDepthValues(cmd);
        t->depthUnresolved = false;
        drawNews = kDrawNews;  // port 1663
        if (rebind) {
            bindTargetsAgain();
        }
        addStat(GetDeko3DStats().depthResolvesLater);
    }

    // sasrt-nx (2026-10-21, Deko3DOptions::depthResolve).
    // Port 1456: the test where it is asked, the work once (GCC had made two copies of it).
    inline void Deko3DCommandList::resolveBoundDepth(bool barrierAfter) {
        if (depthDirty)
            resolveDirtyDepth(barrierAfter);
    }
    [[gnu::noinline]] void Deko3DCommandList::resolveDirtyDepth(bool barrierAfter) {
        depthDirty = false;
        drawNews = kDrawNews;  // port 1663
        if (framebuffer && framebuffer->hasDepth)  // sasrt-nx (2026-11-08)
            markUsed(framebuffer->depthTexture, false);  // port 1174: in place, nobody's read
        if (!Deko3DGetOptions().depthResolve)
            return;
        // sasrt-nx (2026-11-08, Deko3DOptions::decompressMerge): the pending barrier after the decompression, with the
        // one that follows it (below): one barrier. The decompression is ordered after the draws before it as when
        // nothing is pending (then nothing was emitted before it either). A full barrier (the copy engine) goes first.
        const bool keepPending = barrierAfter && Deko3DGetOptions().mergeBarriers && Deko3DGetOptions().decompressMerge &&
                                 pendingBarrier && pendingBarrierMode != DkBarrier_Full;
        if (!keepPending)
            flushBarriers();
        else
            bumpRound<5>();
        if (tilePass.on) [[unlikely]]  // port 1229: the pending barrier was kept, not flushed
            endTiles();
        if (g_deko3dTrace)
            Deko3DTraceToken("Z");
        workSinceFragmentWait = true;  // sasrt-nx (2026-11-08, leanBarrierSkip)
        dkCmdBufResolveDepthValues(cmd);
        addStat(GetDeko3DStats().depthResolvesBound);
        if (framebuffer && framebuffer->depthTexture)
            framebuffer->depthTexture->depthUnresolved = false;  // sasrt-nx (2026-11-08, preciseDepthResolve)
        if (!barrierAfter)
            return;
        waitForDecompression();
    }

    // The texture-cache barrier after a decompression, merged with the pending one when barriers merge.
    void Deko3DCommandList::waitForDecompression() {
        if (Deko3DGetOptions().mergeBarriers) {
            pendingBarrierMode = std::max(pendingBarrierMode, DkBarrier_Fragments);
            pendingBarrierInvalidate |= DkInvalidateFlags_Image;
            pendingBarrier = true;
        }
        else
            emitBarrier(DkBarrier_Fragments, DkInvalidateFlags_Image);
    }

    // sasrt-nx (2026-11-08, Deko3DOptions::lazyDepthResolve): the image bound alone as the depth target, decompressed,
    // then this list's targets bound again (deko3d invalidates Zcull at each change of depth target: it is empty after,
    // never another target's).
    bool Deko3DCommandList::lazyResolvable(const Deko3DTexture *t) {
        return t && t->desc.mipLevels <= 1 && t->desc.arraySize <= 1 && t->desc.depth <= 1 &&
               Deko3DGetOptions().lazyDepthResolve && Deko3DGetOptions().preciseDepthResolve;
    }

    void Deko3DCommandList::resolveUnboundDepth(const Deko3DTexture *t) {
        flushBarriers();
        markUsed(t, false);  // sasrt-nx (2026-11-08); port 1174: in place, nobody's read
        const DkImageView v = t->defaultView();
        dkCmdBufBindRenderTargets(cmd, nullptr, 0, &v);
        boundTargetsSerial = 0;  // sasrt-nx (2026-11-08, sameTargetsKept): set again below
        workSinceFragmentWait = true;  // sasrt-nx (2026-11-08, leanBarrierSkip)
        dkCmdBufResolveDepthValues(cmd);
        t->depthUnresolved = false;
        drawNews = kDrawNews;  // port 1663
        {  // counted with renut-ultimate's later decompresses (lazyDepthResolve, sasrt-nx's item 14, off by default)
            addStat(GetDeko3DStats().depthResolvesLater);
        }
        bumpRound<14>();
        bindTargetsAgain();
    }

    void Deko3DCommandList::copyBuffer(const RenderBuffer *dst, const RenderBuffer *src) {
        const Deko3DBuffer *d = static_cast<const Deko3DBuffer *>(dst);
        const Deko3DBuffer *s = static_cast<const Deko3DBuffer *>(src);
        if (!d || !s)
            return;
        beforeBufferCopy();  // port 161
        addStat(GetDeko3DStats().copyBuffer);  // banjo-nx (2026-10-19)
        if (g_deko3dTrace)
            Deko3DTraceToken("K");  // sasrt-nx (2026-11-08, the trace)
        workSinceFragmentWait = true;  // sasrt-nx (2026-11-08, leanBarrierSkip)
        dkCmdBufCopyBuffer(cmd, s->gpu, d->gpu, uint32_t(std::min(d->desc.size, s->desc.size)));
    }

    void Deko3DCommandList::copyTexture(const RenderTexture *dst, const RenderTexture *src) {
        const Deko3DTexture *dt = static_cast<const Deko3DTexture *>(dst);
        const Deko3DTexture *st = static_cast<const Deko3DTexture *>(src);
        if (!useTextures(dst, src))
            return;
        const uint32_t levels = std::min(std::max<uint32_t>(dt->desc.mipLevels, 1), std::max<uint32_t>(st->desc.mipLevels, 1));
        const uint32_t layers = std::max<uint32_t>(std::min(dt->desc.arraySize, st->desc.arraySize), 1);
        for (uint32_t m = 0; m < levels; m++) {
            for (uint32_t l = 0; l < layers; l++) {
                DkImageView dv = subresourceView(dt, m, l);
                DkImageView sv = subresourceView(st, m, l);
                const DkImageRect r = {0, 0, 0, mipDim(st->desc.width, m), mipDim(st->desc.height, m),
                                       st->type == DkImageType_3D ? mipDim(st->desc.depth, m) : 1};
                startCopy(GetDeko3DStats().copyImage, true);
                dkCmdBufCopyImage(cmd, &sv, &r, &dv, &r, 0);
            }
        }
        invalidateZcullAfterCopy(dt);
    }

    // Port 1455: a whole resolve through a view of its destination, for the three that make one.
    [[gnu::noinline]] void Deko3DCommandList::resolveInto(const Deko3DTexture *dt, const DkImageView &dv, const Deko3DTexture *st) {
        const DkImageView sv = st->defaultView();
        startCopy(GetDeko3DStats().copyResolve, false);
        dkCmdBufResolveImage(cmd, &sv, &dv);
        invalidateZcullAfterCopy(dt);
    }

    void Deko3DCommandList::resolveTexture(const RenderTexture *dst, const RenderTexture *src) {
        const Deko3DTexture *dt = static_cast<const Deko3DTexture *>(dst);
        if (useTextures(dst, src))
            resolveInto(dt, dt->defaultView(), static_cast<const Deko3DTexture *>(src));
    }

    // pgr4-nx (2026-12-11): resolveTexture into one layer of dst (a cube's face, an array's layer): dkCmdBufResolveImage through a
    // view of that layer, the resolve resolveTexture does into layer 0. Renut resolved such a face into a staging image
    // and copied it in with the copy engine (Deko3DResolveLayer).
    [[gnu::noinline]] void Deko3DCommandList::resolveTextureLayer(const RenderTexture *dst, uint32_t layer, const RenderTexture *src) {
        const Deko3DTexture *dt = static_cast<const Deko3DTexture *>(dst);
        if (useTextures(dst, src) && layer < std::max<uint32_t>(dt->desc.arraySize, 1u))
            resolveInto(dt, subresourceView(dt, 0, layer), static_cast<const Deko3DTexture *>(src));
    }

    [[gnu::noinline, gnu::cold]] static void noteResolveRefused(const RenderRect &r, uint32_t dstX, uint32_t dstY, const RenderTextureDesc &to,
                                                                const RenderTextureDesc &from) {
        static std::atomic<uint32_t> logged{0};
        if (logged.fetch_add(1) < 16)
            logf("resolve blit refused: source rect (%d, %d)-(%d, %d) of %ux%u, destination %ux%u at (%u, %u)", r.left, r.top, r.right,
                 r.bottom, from.width, from.height, to.width, to.height, dstX, dstY);
    }

    void Deko3DCommandList::resolveTextureRegion(const RenderTexture *dst, uint32_t dstX, uint32_t dstY, const RenderTexture *src, const RenderRect *srcRect, RenderResolveMode) {
        const Deko3DTexture *dt = static_cast<const Deko3DTexture *>(dst);
        const Deko3DTexture *st = static_cast<const Deko3DTexture *>(src);
        if (!useTextures(dst, src))
            return;
        const bool whole = dstX == 0 && dstY == 0 && dt->desc.width == st->desc.width && dt->desc.height == st->desc.height &&
                           (!srcRect || (srcRect->left == 0 && srcRect->top == 0 && uint32_t(srcRect->right) == st->desc.width &&
                                         uint32_t(srcRect->bottom) == st->desc.height));
        if (whole) {
            resolveInto(dt, dt->defaultView(), st);  // port 1455: used already (resolveTexture sent and marked both again)
            return;
        }
        // A region: the 2D engine's blit of the multisampled source (it averages the samples it covers).
        DkImageView dv = dt->defaultView();
        DkImageView sv = st->defaultView();
        const RenderRect r = srcRect ? *srcRect : RenderRect(0, 0, int32_t(st->desc.width), int32_t(st->desc.height));
        // renut-ultimate (port 64, 2026-11-10, sasrt-nx): the region never past either image (dkCmdBufBlitImage does not
        // check). Without scaling here (the same width and height both sides), so both rectangles shrink alike.
        if (r.left < 0 || r.top < 0 || r.right <= r.left || r.bottom <= r.top || uint32_t(r.left) >= st->desc.width ||
            uint32_t(r.top) >= st->desc.height || dstX >= dt->desc.width || dstY >= dt->desc.height) [[unlikely]] {
            noteResolveRefused(r, dstX, dstY, dt->desc, st->desc);
            return;
        }
        DkImageRect srect = {uint32_t(r.left), uint32_t(r.top), 0, uint32_t(r.right - r.left), uint32_t(r.bottom - r.top), 1};
        DkImageRect drect = {dstX, dstY, 0, srect.width, srect.height, 1};
        cutToImages(1, srect, drect, st->desc.width, st->desc.height, dt->desc.width, dt->desc.height);
        startCopy(GetDeko3DStats().copyBlit, false);
        dkCmdBufBlitImage(cmd, &sv, &srect, &dv, &drect, DkBlitFlag_FilterLinear, 0);
        invalidateZcullAfterCopy(dt);
    }

    [[gnu::noinline]] void Deko3DCommandList::blitScaled(const RenderTexture *dst, const RenderTexture *src, uint32_t srcW, uint32_t srcH, uint32_t dstW,
                                       uint32_t dstH, bool linear) {
        const Deko3DTexture *dt = static_cast<const Deko3DTexture *>(dst);
        const Deko3DTexture *st = static_cast<const Deko3DTexture *>(src);
        if (!useTextures(dst, src))
            return;
        // Never past either image (dkCmdBufBlitImage does not check).
        srcW = std::min(srcW, st->desc.width);
        srcH = std::min(srcH, st->desc.height);
        dstW = std::min(dstW, dt->desc.width);
        dstH = std::min(dstH, dt->desc.height);
        if (!srcW || !srcH || !dstW || !dstH)
            return;
        DkImageView dv = dt->defaultView();
        DkImageView sv = st->defaultView();
        const DkImageRect srect = {0, 0, 0, srcW, srcH, 1};
        const DkImageRect drect = {0, 0, 0, dstW, dstH, 1};
        startCopy(GetDeko3DStats().copyBlit, false);
        dkCmdBufBlitImage(cmd, &sv, &srect, &dv, &drect, linear ? DkBlitFlag_FilterLinear : DkBlitFlag_FilterNearest, 0);
        invalidateZcullAfterCopy(dt);
    }

    void Deko3DCommandList::buildBottomLevelAS(const RenderAccelerationStructure *, RenderBufferReference, const RenderBottomLevelASBuildInfo &) {}
    void Deko3DCommandList::buildTopLevelAS(const RenderAccelerationStructure *, RenderBufferReference, RenderBufferReference, const RenderTopLevelASBuildInfo &) {}
    // Port 558 (watchdogs-nx's plume-deko3d-uam-size-guard.patch, 2026-12-03; Deko3DOptions::discardClears): renut calls
    // this for a target it has just made (no defined content yet; D3D12 wants it discarded or cleared). Off, nothing is
    // done and the target holds whatever its memory held (on the console, a reused target's old tiles showed through
    // Watch Dogs' and Far Cry 4's menus as stripes). On, it is cleared as resolvePendingDepth binds a view: the target alone,
    // the whole of it, then the bound framebuffer again; a compressed depth target is decompressed after its clear, so no
    // compressed tiles and no pending resolve are left. 2D and 2D multisampled colour and depth targets only.
    void Deko3DCommandList::discardTexture(const RenderTexture *texture) {
        if (!Deko3DGetOptions().discardClears)
            return;
        const Deko3DTexture *t = static_cast<const Deko3DTexture *>(texture);
        if (!t || !t->valid || (t->type != DkImageType_2D && t->type != DkImageType_2DMS))
            return;
        const bool depth = (t->desc.flags & RenderTextureFlag::DEPTH_TARGET) != 0;
        if (!depth && !(t->desc.flags & RenderTextureFlag::RENDER_TARGET))
            return;
        flushBarriers();
        if (t->sunk)
            t->sunkHeld = t->sunk->held.count = 0;  // port 1289: all of it is cleared here
        t->counts = {};  // port 1978
        if (t->markedIn) [[unlikely]]
            loseMarks(t, Deko3DMarksLoss::Of(Deko3DMarksLoss::kClearNow));  // port 1976
        markUsed(t);
        if (g_deko3dTrace)
            Deko3DTraceToken("Cx");
        const DkImageView view = t->defaultView();
        if (depth) {
            dkCmdBufBindRenderTargets(cmd, nullptr, 0, &view);
        } else {
            const DkImageView *colors[1] = {&view};
            dkCmdBufBindRenderTargets(cmd, colors, 1, nullptr);
        }
        boundTargetsSerial = 0;  // sameTargetsKept: the GPU has this one bound now
        workSinceFragmentWait = true;
        setScissor(this, {0, 0, 16384, 16384});
        if (depth) {
            dkCmdBufClearDepthStencil(cmd, true, 1.0f, 0xFF, 0);
            if (t->compressed) {
                dkCmdBufResolveDepthValues(cmd);  // the clear's compressed tiles, decompressed here
            }
            t->depthUnresolved = false;
            drawNews = kDrawNews;  // port 1663
            t->depthPending = false;
        } else {
            dkCmdBufClearColorFloat(cmd, 0, DkColorMask_RGBA, 0.0f, 0.0f, 0.0f, 0.0f);
        }
        restoreScissors();
        bindTargetsAgain();
        addStat(GetDeko3DStats().discardClears);
    }
    void Deko3DCommandList::resetQueryPool(const RenderQueryPool *, uint32_t, uint32_t) {}

    void Deko3DCommandList::writeTimestamp(const RenderQueryPool *queryPool, uint32_t queryIndex) {
        const Deko3DQueryPool *pool = static_cast<const Deko3DQueryPool *>(queryPool);
        if (!pool || !pool->block || queryIndex >= pool->results.size())
            return;
        // The timestamp when the work before it has finished (bottom of the pipe), as Vulkan's.
        flushBarriers();
        const DkGpuAddr to = pool->gpu + uint64_t(queryIndex) * 16;
        if (uint32_t *const w = ownRoom(this, 6)) [[likely]]  // port 1661
            return words::Done(cmd, words::ReportTimestamp(w, to));
        dkCmdBufReportCounter(cmd, DkCounter_Timestamp, to);
    }

    // nfsmw-nx (2026-12-09, Deko3D-NFSMW's of 2026-10-19): an occlusion query is two reports of the samples passed
    // (the GPU counter, which counts on): one at begin and one at end (Deko3DQueryPool::queryResults subtracts).
    void Deko3DCommandList::beginOcclusionQuery(const RenderQueryPool *queryPool, uint32_t queryIndex) {
        const Deko3DQueryPool *pool = static_cast<const Deko3DQueryPool *>(queryPool);
        if (!pool || !pool->occlusion || !pool->block || queryIndex >= pool->results.size())
            return;
        dkCmdBufReportCounter(cmd, DkCounter_SamplesPassed, dkMemBlockGetGpuAddr(pool->block) + uint64_t(queryIndex) * 32);
    }

    void Deko3DCommandList::endOcclusionQuery(const RenderQueryPool *queryPool, uint32_t queryIndex) {
        const Deko3DQueryPool *pool = static_cast<const Deko3DQueryPool *>(queryPool);
        if (!pool || !pool->occlusion || !pool->block || queryIndex >= pool->results.size())
            return;
        dkCmdBufReportCounter(cmd, DkCounter_SamplesPassed, dkMemBlockGetGpuAddr(pool->block) + uint64_t(queryIndex) * 32 + 16);
    }

    void Deko3DCommandList::setBlendConstant(const float rgba[4]) {
        if (memcmp(blendConstant, rgba, sizeof(blendConstant)) == 0)
            return;
        memcpy(blendConstant, rgba, sizeof(blendConstant));
        dkCmdBufSetBlendConst(cmd, rgba[0], rgba[1], rgba[2], rgba[3]);
    }

    // Port 1450: the three storage binds' common part.
    static inline bool bindStorageSlot(Deko3DCommandList *cl, uint32_t slot, DkGpuAddr address, uint32_t size) {
        cl->graphicsBuffersDirty |= cl->graphicsSsbo.set(slot, address, size);
        return true;
    }

    bool Deko3DBindMemExport(RenderCommandList *commandList, const RenderBuffer *buffer) {
        Deko3DCommandList *cl = static_cast<Deko3DCommandList *>(commandList);
        const Deko3DBuffer *b = static_cast<const Deko3DBuffer *>(buffer);
        if (!cl || !b || !b->block)
            return false;
        return bindStorageSlot(cl, 14, b->gpu, uint32_t(std::min<uint64_t>(b->desc.size, 0xFFFFF000u)));
    }

    bool Deko3DBindFragmentTextures(RenderCommandList *commandList, uint32_t first, const uint32_t *slots, uint32_t count) {
        Deko3DCommandList *cl = static_cast<Deko3DCommandList *>(commandList);
        if (!cl || !cl->cmd || !slots || count == 0 || count > Deko3DCommandList::ExtraFragTextures || first + count > 32)
            return false;
        DkResHandle handles[Deko3DCommandList::ExtraFragTextures];
        PLUME_FEW_TURNS
        for (uint32_t k = 0; k < count; k++)  // pgr4-nx (2026-12-11): the sampler from bits 20 up (0 for every caller before)
            handles[k] = dkMakeTextureHandle(slots[k] & 0xFFFFFu, slots[k] >> 20);
        dkCmdBufBindTextures(cl->cmd, DkStage_Fragment, first, handles, count);
        cl->boundTexCount[2] = 0;  // the next bindTextures binds the whole stage again
        {  // sasrt-nx (2026-11-08): kept whatever the options
            cl->extraFragTexCount = 0;
            cl->markSampled(slots, count, 0xFFFFFu);
            PLUME_FEW_TURNS
            for (uint32_t k = 0; k < count; k++)
                cl->extraFragTex[cl->extraFragTexCount++] = slots[k] & 0xFFFFFu;
        }
        cl->texPipeline = nullptr;  // and does not skip its run
        cl->drawNews = Deko3DCommandList::kDrawNews;  // port 1663
        return true;
    }

    bool g_deko3dTrace = false;
    namespace {
        std::string g_traceText, g_traceLast;
        uint32_t g_traceRun = 0;
        std::vector<const void *> g_traceImages;
        void traceFlushRun() {
            if (!g_traceRun)
                return;
            g_traceText += g_traceLast;
            if (g_traceRun > 1) {
                char times[12];
                snprintf(times, sizeof(times), "*%u", g_traceRun);
                g_traceText += times;
            }
            g_traceText += ' ';
            g_traceRun = 0;
        }
        uint32_t traceImage(const void *p) {
            if (!p)
                return 0;
            for (uint32_t i = 0; i < g_traceImages.size(); i++)
                if (g_traceImages[i] == p)
                    return i + 1;
            g_traceImages.push_back(p);
            return uint32_t(g_traceImages.size());
        }
    }
    void Deko3DTraceToken(const char *token) {
        if (g_traceText.size() > (1u << 20))
            return;
        if (g_traceRun && g_traceLast == token) {
            ++g_traceRun;
            return;
        }
        traceFlushRun();
        g_traceLast = token;
        g_traceRun = 1;
    }
    std::string Deko3DTraceTake() {
        traceFlushRun();
        std::string t;
        t.swap(g_traceText);
        g_traceImages.clear();
        return t;
    }

    void Deko3DBufferWait(RenderCommandList *commandList, uint32_t invalidate, bool countsAsBufferWait) {
        Deko3DCommandList *cl = static_cast<Deko3DCommandList *>(commandList);
        if (!cl)
            return;
        if (countsAsBufferWait)
            ++cl->bufferWaits;
        if (Deko3DGetOptions().mergeBarriers) {
            cl->holdBarrier(DkBarrier_Primitives, invalidate, Deko3DWhyBuffer);
        } else {
            cl->flushBarriers();
            cl->pendingBarrierWhy = Deko3DWhyBuffer;
            cl->emitBarrier(DkBarrier_Primitives, invalidate);
        }
    }

    void Deko3DSetSampleMask(RenderCommandList *commandList, uint32_t mask) {  // port 166
        Deko3DCommandList *cl = static_cast<Deko3DCommandList *>(commandList);
        mask &= 0xFFFFu;  // the hardware's mask has 16 bits (fnxf_xiii: D3D's 0xFFFFFFFF as it is was a method error)
        if (!cl)
            return;
        cl->sampleMaskAsked = uint16_t(mask);
        cl->sampleMaskFor(cl->framebuffer);
    }

    void Deko3DDiscardNextDraw(RenderCommandList *commandList) {
        if (Deko3DCommandList *cl = static_cast<Deko3DCommandList *>(commandList))
            cl->nextDraw = Deko3DCommandList::kNextDiscarded;
    }

    void Deko3DNextDrawBehind(RenderCommandList *commandList) {  // port 1538
        if (Deko3DCommandList *cl = static_cast<Deko3DCommandList *>(commandList))
            cl->nextDraw = Deko3DCommandList::kNextBehind;
    }

    bool Deko3DPipelineValid(const RenderPipeline *pipeline) {  // port 2060
        const Deko3DPipeline *p = static_cast<const Deko3DPipeline *>(pipeline);
        return p && (p->type == Deko3DPipeline::Type::Graphics ? static_cast<const Deko3DGraphicsPipeline *>(p)->valid
                                                                : p->type == Deko3DPipeline::Type::Compute && static_cast<const Deko3DComputePipeline *>(p)->valid);  // (port 2065)
    }

    void Deko3DNextDrawIndirect(RenderCommandList *commandList, uint64_t address) {  // port 2060
        Deko3DCommandList *cl = static_cast<Deko3DCommandList *>(commandList);
        if (!cl || !address || (address & 3))
            return;
        cl->nextDraw = Deko3DCommandList::kNextIndirect;
        cl->nextIndirect = address;
    }

    void Deko3DHoldColourClears(const RenderTexture *texture) {  // port 1545
        const Deko3DTexture *t = static_cast<const Deko3DTexture *>(texture);
        if (t && t->valid && t->type == DkImageType_2D && t->desc.mipLevels <= 1 && !t->aliasOf &&
            (t->desc.flags & RenderTextureFlag::RENDER_TARGET) && !(t->desc.flags & RenderTextureFlag::DEPTH_TARGET))
            t->holdsColour = true;
    }

    void Deko3DNextDrawCovers(RenderCommandList *commandList, const RenderTexture *image) {  // port 1545
        if (Deko3DCommandList *cl = static_cast<Deko3DCommandList *>(commandList); cl && cl->sunkBound)
            cl->dropCovered(static_cast<const Deko3DTexture *>(image));
    }

    void Deko3DSetNextPrimitive(RenderCommandList *commandList, uint32_t primitive) {
        if (Deko3DCommandList *cl = static_cast<Deko3DCommandList *>(commandList)) {
            cl->nextPrimitive = primitive + 1;
            cl->drawNews = Deko3DCommandList::kDrawNews;  // port 1663
        }
    }

    uint64_t Deko3DBufferWaits(const RenderCommandList *commandList) {
        const Deko3DCommandList *cl = static_cast<const Deko3DCommandList *>(commandList);
        return cl ? cl->bufferWaits : 0;
    }

    void Deko3DFlushL2(RenderCommandList *commandList) {
        Deko3DCommandList *cl = static_cast<Deko3DCommandList *>(commandList);
        if (!cl)
            return;
        if (Deko3DGetOptions().mergeBarriers) {
            cl->pendingBarrierMode = std::max(cl->pendingBarrierMode, DkBarrier_Primitives);
            cl->pendingBarrierInvalidate |= DkInvalidateFlags_L2Cache;
            cl->pendingBarrierWhy |= Deko3DWhyBuffer | Deko3DWhyCompute;
            cl->pendingBarrier = true;
        } else {
            cl->flushBarriers();
            cl->pendingBarrierWhy = Deko3DWhyBuffer | Deko3DWhyCompute;
            cl->emitBarrier(DkBarrier_Primitives, DkInvalidateFlags_L2Cache);
        }
    }

    bool Deko3DBindFetchData(RenderCommandList *commandList, uint64_t address, uint32_t size) {
        Deko3DCommandList *cl = static_cast<Deko3DCommandList *>(commandList);
        if (!cl || !address)
            return false;
        return bindStorageSlot(cl, AddressWindowSlot, address, std::max<uint32_t>(alignUp(std::min(size, 0xFFFFF000u), 16), 16));
    }

    bool Deko3DBindStorage(RenderCommandList *commandList, uint32_t slot, uint64_t address, uint32_t size) {
        Deko3DCommandList *cl = static_cast<Deko3DCommandList *>(commandList);
        if (!cl || !address || slot >= 14)
            return false;
        return bindStorageSlot(cl, slot, address, std::max<uint32_t>(alignUp(size, 16), 16));
    }

    void Deko3DSetVertexBufferDedupe(bool on) {
        g_vtxDedupe = on;
    }

    bool Deko3DBindUniform(RenderCommandList *commandList, uint32_t slot, uint64_t address, uint32_t size) {
        Deko3DCommandList *cl = static_cast<Deko3DCommandList *>(commandList);
        if (!cl || !address || slot >= 16)
            return false;
        cl->graphicsBuffersDirty |= cl->graphicsUbo.set(slot, address, size);
        return true;
    }

    void Deko3DBindDrawLayout(RenderCommandList *commandList, const Deko3DDrawLayout &b) {  // port 1659
        Deko3DCommandList *cl = static_cast<Deko3DCommandList *>(commandList);
        cl->Deko3DCommandList::setGraphicsPipelineLayout(b.layout);
        const Deko3DDescriptorSet *const textures = static_cast<const Deko3DDescriptorSet *>(b.textures);
        const Deko3DDescriptorSet *const samplers = static_cast<const Deko3DDescriptorSet *>(b.samplers);
        if (textures->buffers.empty() && samplers->buffers.empty() && !textures->samplerAddr && !samplers->imageAddr) [[likely]] {
            bindSetTables(*cl, textures);
            bindSetTables(*cl, samplers);
        } else {  // (a set with buffers has them at each of its indices, and of two image tables the one at the last index stays)
            for (uint32_t i = 0; i < 5; i++)
                cl->Deko3DCommandList::setGraphicsDescriptorSet(i == 3 ? b.samplers : b.textures, i);
        }
        if (b.constants) {
            bool changed = cl->graphicsUbo.set(0, b.constants, b.floatSize);
            changed |= cl->graphicsUbo.set(1, b.constants + b.floatStride, b.floatSize);
            changed |= cl->graphicsUbo.set(2, b.constants + b.sharedOffset, b.sharedSize);
            cl->graphicsBuffersDirty |= changed;
        }
    }

    bool Deko3DPushUniformSlow(RenderCommandList *commandList, uint64_t address, uint32_t uboSize, uint32_t offset,
                               const void *data, uint32_t size) {
        Deko3DCommandList *cl = static_cast<Deko3DCommandList *>(commandList);
        if (!cl || !address || !size || offset + size > uboSize)
            return false;
        // Pipelined: the draws recorded before it read the old values (as setGraphicsPushConstants' updates). In pieces
        // of at most 1 KB: Ryujinx stages one update packet in a 512-word buffer and throws on a longer one (emulator
        // run 60: "Destination is too short" in ConstantBufferUpdater.Update, the GPU thread gone); the console takes
        // either, and consecutive pieces cost a few command words each.
        constexpr uint32_t kPiece = 1024;
        const uint8_t *bytes = static_cast<const uint8_t *>(data);
        for (uint32_t done = 0; done < size;) {
            const uint32_t n = std::min(kPiece, size - done);
            Deko3DPushWords(cl, address, uboSize, offset + done, alignUp(n, 4), bytes + done);
            done += n;
        }
        return true;
    }

    bool Deko3DSetSharedWords(RenderCommandList *commandList, const void *cpu, uint32_t size) {
        Deko3DCommandList *cl = static_cast<Deko3DCommandList *>(commandList);
        if (!cl)
            return false;
        cl->sharedWords = static_cast<const uint8_t *>(cpu);
        cl->sharedWordsSize = size;
        cl->texLinesWritten = ~0u;  // banjo-nx (2026-10-27): another copy, or none
        if (!cpu) {
            cl->sharedCpu = nullptr;  // looked up again where the bound buffer is
            cl->drawNews = Deko3DCommandList::kDrawNews;  // port 1663
        }
        return true;
    }

    void Deko3DReportCounter(RenderCommandList *commandList, const RenderQueryPool *queryPool, uint32_t index,
                             uint32_t counter) {
        auto *list = static_cast<Deko3DCommandList *>(commandList);
        const auto *pool = static_cast<const Deko3DQueryPool *>(queryPool);
        if (!list || !list->cmd || !pool || !pool->block || index >= pool->results.size())
            return;
        list->flushBarriers();
        if (counter != DkCounter_Timestamp)  // port 1229: a pass whose pixels or primitives are counted: not in tiles from here
            list->tilePass.Refuse();
        dkCmdBufReportCounter(list->cmd, DkCounter(counter), pool->gpu + uint64_t(index) * 16);
    }

    const volatile uint64_t *Deko3DQueryPoolWords(const RenderQueryPool *queryPool) {
        const auto *pool = static_cast<const Deko3DQueryPool *>(queryPool);
        return pool && pool->block ? pool->reports : nullptr;
    }

    bool Deko3DSetBlendConstant(RenderCommandList *commandList, const float rgba[4]) {
        if (!commandList)
            return false;
        static_cast<Deko3DCommandList *>(commandList)->setBlendConstant(rgba);
        return true;
    }

    // ---- Deko3DCommandQueue

    // A GPU self-test of the frame capture's path (debug builds): a render target cleared to a known colour, copied to a
    // buffer by the copy engine, read back by the CPU; with and without hardware compression. Logs the first pixel.
    static void readbackSelfTest(Deko3DDevice *device) {
        DkCmdBufMaker cm;
        dkCmdBufMakerDefaults(&cm, device->dk);
        DkCmdBuf cmd = dkCmdBufCreate(&cm);
        DkMemBlock cmdMem = device->makeBlock(64u << 10, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached, "self-test commands");
        DkMemBlock out = device->makeBlock(64u << 10, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached, "self-test readback");
        for (int compressed = 0; compressed < 2; compressed++) {
            DkImageLayoutMaker m;
            dkImageLayoutMakerDefaults(&m, device->dk);
            m.flags = DkImageFlags_UsageRender | DkImageFlags_Usage2DEngine | (compressed ? DkImageFlags_HwCompression : 0);
            m.format = DkImageFormat_RGBA8_Unorm;
            m.dimensions[0] = 64;
            m.dimensions[1] = 64;
            DkImageLayout layout;
            dkImageLayoutInitialize(&layout, &m);
            const uint32_t size = uint32_t(dkImageLayoutGetSize(&layout));
            DkMemBlock imgMem = device->makeBlock(alignUp(size, 1u << 16), DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image, "self-test image");
            DkImage image;
            dkImageInitialize(&image, &layout, imgMem, 0);
            memset(dkMemBlockGetCpuAddr(out), 0x11, 64 * 64 * 4);
            Deko3DCmdBufClear(cmd);
            dkCmdBufAddMemory(cmd, cmdMem, 0, 64u << 10);
            DkImageView view;
            dkImageViewDefaults(&view, &image);
            dkCmdBufBindRenderTarget(cmd, &view, nullptr);  // (the start-up probe: its own list)
            const DkScissor all = {0, 0, 64, 64};
            dkCmdBufSetScissors(cmd, 0, &all, 1);
            dkCmdBufClearColorFloat(cmd, 0, DkColorMask_RGBA, 0.25f, 0.5f, 0.75f, 1.0f);
            dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_Image);
            const DkImageRect rect = {0, 0, 0, 64, 64, 1};
            const DkCopyBuf dst = {dkMemBlockGetGpuAddr(out), 64 * 4, 64 * 64 * 4};
            GetDeko3DStats().copyReadback.store(GetDeko3DStats().copyReadback.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);  // banjo-nx (2026-10-19)
            dkCmdBufCopyImageToBuffer(cmd, &view, &rect, &dst, 0);
            dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_L2Cache);
            DkFence fence{};
            dkCmdBufSignalFence(cmd, &fence, true);
            dkQueueSubmitCommands(device->queue, dkCmdBufFinishList(cmd));
            dkQueueFlush(device->queue);
            const DkResult r = dkFenceWait(&fence, 2'000'000'000ll);
            const uint8_t *px = static_cast<const uint8_t *>(dkMemBlockGetCpuAddr(out));
            logf("self-test (%s render target): clear (0.25, 0.5, 0.75, 1) read back as %u %u %u %u (expected 64 128 191 255; "
                 "fence %d)", compressed ? "compressed" : "plain", px[0], px[1], px[2], px[3], int(r));
            dkQueueWaitIdle(device->queue);
            device->destroyBlock(imgMem);
        }
        Deko3DCmdBufDestroy(cmd);
        device->destroyBlock(cmdMem);
        device->destroyBlock(out);
    }

    Deko3DCommandQueue::Deko3DCommandQueue(Deko3DDevice *device, RenderCommandListType type) : device(device), type(type) {
#if defined(PLUME_DEKO3D_GUARDS)
        readbackSelfTest(device);
#endif
    }

    std::unique_ptr<RenderCommandList> Deko3DCommandQueue::createCommandList() {
        return std::make_unique<Deko3DCommandList>(this);
    }

    std::unique_ptr<RenderSwapChain> Deko3DCommandQueue::createSwapChain(const RenderSwapChainDesc &desc) {
        auto swapchain = std::make_unique<Deko3DSwapChain>(this, desc);
        return swapchain;
    }

    void Deko3DCommandQueue::executeCommandLists(const RenderCommandList **commandLists, uint32_t count, RenderCommandSemaphore **waitSemaphores, uint32_t waitSemaphoreCount, RenderCommandSemaphore **, uint32_t, RenderCommandFence *signalFence) {
        // One queue: its order already serialises what semaphores order in Vulkan (acquires and presents are queue
        // operations in deko3d).
        checkQueue(device, "before a submission");  // port 167
        // pgr4-nx (2026-12-07, Deko3DAcquireImageOnCpu): a swap chain image taken on the CPU, waited for here, before
        // the lists that draw into it (where dkQueueAcquireImage's wait stood when made right before the submission).
        for (uint32_t i = 0; waitSemaphores && i < waitSemaphoreCount; i++) {
            Deko3DCommandSemaphore *sem = static_cast<Deko3DCommandSemaphore *>(waitSemaphores[i]);
            if (sem && sem->pending) {
                dkQueueWaitFence(device->queue, &sem->fence);
                sem->pending = false;
            }
        }
        for (uint32_t i = 0; i < count; i++) {
            const Deko3DCommandList *cl = static_cast<const Deko3DCommandList *>(commandLists[i]);
            if (cl && cl->list) {
                dkQueueSubmitCommands(device->queue, cl->list);
                checkQueue(device, "after a command list was submitted");  // port 167
            }
        }
        if (signalFence) {
            Deko3DCommandFence *f = static_cast<Deko3DCommandFence *>(signalFence);
            // flush: the GPU's caches are written out before the fence signals, so the CPU reads what the GPU wrote
            // (readbacks, timestamps) once it has waited for it.
            dkQueueSignalFence(device->queue, &f->fence, true);
            f->pending = true;
            device->noteSubmission(&f->fence);  // port 1666
        } else {
            device->noteSubmission();
        }
        checkQueue(device, "before a flush");  // port 167
        dkQueueFlush(device->queue);
        checkQueue(device, "after a flush");  // port 167
        device->checkGuards();
        device->collectRetired();
    }

    void Deko3DCommandQueue::waitForCommandFence(RenderCommandFence *fence) {
        Deko3DCommandFence *f = static_cast<Deko3DCommandFence *>(fence);
        if (!f || !f->pending)
            return;
        // Until it signals, or the queue has failed: memory the submission uses (command memory with its compute
        // launch descriptors, uploads) is reused once this returns, so giving up on a late fence made the GPU run
        // garbage (Ryujinx run 16: shaders decoded from data, then a lost device). Logged at 2, 4, 8, 16 ... s.
        for (int waited = 1;; waited++) {
            const DkResult r = dkFenceWait(&f->fence, 2'000'000'000ll);
            if (r == DkResult_Success)
                break;
            const bool failed = dkQueueIsInErrorState(device->queue);
            if (failed || (waited & (waited - 1)) == 0)
                logf("a fence has not signalled after %d s (result %d)%s", waited * 2, int(r),
                     failed ? "; the queue is in an error state: not waited for" : "");
            if (failed) {
                checkQueue(device, "while waiting for a fence");  // port 167: why
                break;
            }
        }
        f->pending = false;
    }

    // ---- Deko3DSwapChain

    // banjo-nx (2026-10-21, from sa2-nx 1.0.3.1): Deko3DSetSwapChainSize's size (width << 32 | height; 0 = the window's).
    static std::atomic<uint64_t> g_wantedSwapChainSize{0};

    void Deko3DSetSwapChainSize(uint32_t width, uint32_t height) {
        g_wantedSwapChainSize.store(width && height ? (uint64_t(width) << 32 | height) : 0, std::memory_order_relaxed);
    }

    Deko3DSwapChain::Deko3DSwapChain(Deko3DCommandQueue *queue, const RenderSwapChainDesc &desc) : queue(queue), device(queue->device), desc(desc) {
        resize();
    }

    Deko3DSwapChain::~Deko3DSwapChain() { destroy(); }

    }  // namespace plume
    extern "C" void RexSwitchPerfPresentQuiesce(NWindow *nw);  // sdk/src/ui/switch_perf.cpp (port 145)
    namespace plume {

    void Deko3DSwapChain::destroy() {
        if (!swapchain)
            return;
        dkQueueWaitIdle(device->queue);
        // renut-ultimate (2026-11-16, port 145; tw2de_nx's, banjo_async_present): the buffer dequeued ahead goes back
        // first (libnx does not release the window's buffers while one is dequeued).
        NWindow *window = desc.renderWindow ? desc.renderWindow : nwindowGetDefault();
        RexSwitchPerfPresentQuiesce(window);
        dkSwapchainDestroy(swapchain);
        // Port 1110 (nfsmw-nx's issue 38, tekken6-nx the same, 2026-12-26): letting go of the window left its format at 0;
        // "not set" again, as in a new window, or the next swap chain on it asks for buffers of format 0
        // (plume_deko3d_swapchain_rules.h).
        if (nwindowIsValid(window) && WindowFormatLeftUnset(window->slots_configured, window->format))
            window->format = kWindowFormatNotSet;
        swapchain = nullptr;
        textures.clear();
        for (DkMemBlock b : blocks)
            device->destroyBlock(b);
        blocks.clear();
    }

    bool Deko3DSwapChain::resize() {
        // The window's size, read before the old swapchain lets go of the window (afterwards it reads 1x1: the first
        // emulator runs). An implausible size keeps the current one (1280x720 at first); the same size keeps the
        // swapchain.
        uint32_t w = 0, h = 0;
        NWindow *window = desc.renderWindow ? desc.renderWindow : nwindowGetDefault();
        // banjo-nx (2026-10-21, from sa2-nx 1.0.3.1): a size set by Deko3DSetSwapChainSize (the console's display: 1080p
        // docked) comes first; the window takes it below, once the old swapchain has let go of its buffers.
        const uint64_t wanted = g_wantedSwapChainSize.load(std::memory_order_relaxed);
        if (wanted) {
            w = uint32_t(wanted >> 32);
            h = uint32_t(wanted);
        } else if (nwindowGetDimensions(window, &w, &h) != 0 || w < 64 || h < 64) {
            w = width ? width : 1280;
            h = height ? height : 720;
        }
        if (swapchain && w == width && h == height)
            return true;
        destroy();
        if (wanted) {
            uint32_t cw = 0, ch = 0;
            if (nwindowGetDimensions(window, &cw, &ch) != 0 || cw != w || ch != h) {
                const Result rc = nwindowSetDimensions(window, w, h);
                logf("window: %ux%u -> %ux%u (%s)", cw, ch, w, h, R_SUCCEEDED(rc) ? "set" : "failed");
            }
        }
        width = w;
        height = h;
        DkImageFormat format = toDkFormat(desc.format);
        if (format == DkImageFormat_None)
            format = DkImageFormat_RGBA8_Unorm;
        const uint32_t count = std::max<uint32_t>(desc.textureCount, 2);
        opaque = Deko3DGetOptions().swapchainOpaque && format == DkImageFormat_RGBA8_Unorm;  // port 1546
        std::vector<const DkImage *> images;
        // Port 1248 (nfsmw-nx, for Switch Frame Tap): every image in one block that ends where the last one ends, with nothing mapped for the
        // GPU beside it. A block for each, next to the render targets of the same size, gave the tool dozens of candidates: it showed
        // another image, or black. None made: a block for each image, as before.
        DkMemBlock shared = nullptr;
        const void *sharedAt = nullptr;
        uint32_t step = 0;  // from one image to the next in it
        for (uint32_t i = 0; i < count; i++) {
            auto t = std::make_unique<Deko3DTexture>(device);
            t->desc = RenderTextureDesc::ColorTarget(w, h, desc.format);
            t->format = format;
            t->type = DkImageType_2D;
            t->ownsMemory = false;
            DkImageLayoutMaker m;
            dkImageLayoutMakerDefaults(&m, device->dk);
            m.flags = DkImageFlags_UsageRender | DkImageFlags_UsagePresent | DkImageFlags_Usage2DEngine |
                      (Deko3DGetOptions().swapchainCompression ? DkImageFlags_HwCompression : 0u) |  // ssasr-nx (2026-12-01)
                      (Deko3DGetOptions().swapchainLoadStore ? DkImageFlags_UsageLoadStore : 0u);
            // Port 1546: the same bytes, their alpha not shown. (t->format stays the drawn one: what copies into it goes by that.)
            m.format = opaque ? DkImageFormat_RGBX8_Unorm : format;
            aliasFlags = m.flags;
            m.dimensions[0] = w;
            m.dimensions[1] = h;
            dkImageLayoutInitialize(&t->layout, &m);
            const uint32_t size = uint32_t(dkImageLayoutGetSize(&t->layout));
            const uint32_t align = dkImageLayoutGetAlignment(&t->layout);
            if (i == 0) {
                const SwapImagesBlock all = SwapImagesTogether(size, align, DK_MEMBLOCK_ALIGNMENT, count);
                step = all.step;
                if (all.bytes && Deko3DGetOptions().swapchainOneBlock)
                    shared = device->makeIsolatedBlock(all.bytes, DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image, "swapchain images", &sharedAt);
                if (shared)
                    blocks.push_back(shared);
            }
            DkMemBlock block = shared ? shared : device->makeBlock(alignUp(size, std::max<uint32_t>(align, DK_MEMBLOCK_ALIGNMENT)), DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image, "swapchain image");
            if (!block) {
                // sasrt-nx (2026-12-02; the 1.0.x crash log on the user's card: dkImageInitialize on a null block here,
                // the heap out): no swapchain this time. makeBlock raised the memory emergency (the renderer frees what
                // it can at its next frame); the present is skipped and the next one tries again (needsResize).
                logf("swapchain image %u of %ux%u: no memory block for %u KiB; tried again at the next present", i, w, h,
                     size >> 10);
                textures.clear();
                for (DkMemBlock b : blocks)
                    device->destroyBlock(b);
                blocks.clear();
                return false;
            }
            if (!shared)
                blocks.push_back(block);
            dkImageInitialize(&t->image, &t->layout, block, shared ? i * step : 0);
            t->alloc.block = block;  // (port 1546: where it lies; the chain's own, not the texture's: ownsMemory)
            t->alloc.offset = shared ? i * step : 0;
            t->valid = true;
            images.push_back(&t->image);
            textures.push_back(std::move(t));
        }
        DkSwapchainMaker sm;
        dkSwapchainMakerDefaults(&sm, device->dk, window, images.data(), count);
        swapchain = dkSwapchainCreate(&sm);
        if (!swapchain) {
            logf("dkSwapchainCreate failed");
            return false;
        }
        // port 165: Deko3DOptions::swapInterval refreshes an image with vsync
        const uint32_t interval = SwapChainInterval(vsync, Deko3DGetOptions().swapInterval);
        dkSwapchainSetSwapInterval(swapchain, interval);
        logf("swapchain: %u images of %ux%u (format %d, %s), swap interval %u, %s", count, w, h, int(format),
             Deko3DGetOptions().swapchainCompression ? "compressed" : "not compressed", interval,
             shared ? "in one block of their own" : "a block for each");
        if (shared) {  // what a capture tool sees: the memory map's entry at the first image, which has to be the block's size
            MemoryInfo info{};
            u32 page = 0;
            const u64 at = reinterpret_cast<u64>(sharedAt);
            if (R_SUCCEEDED(svcQueryMemory(&info, &page, at)))
                logf("swapchain: block of %u KiB; the memory map's entry there: %llu KiB, %u device mappings%s",
                     dkMemBlockGetSize(shared) >> 10, (unsigned long long)(info.size >> 10), info.device_refcount,
                     info.addr == at && info.size == dkMemBlockGetSize(shared) ? "" : " (NOT the block alone: Switch Frame Tap has to guess)");
        }
        return true;
    }

    bool Deko3DSwapChain::needsResize() const {
        if (swapchain == nullptr)
            return true;
        // banjo-nx (2026-10-21, from sa2-nx 1.0.3.1): another size wanted (docking or undocking).
        const uint64_t wanted = g_wantedSwapChainSize.load(std::memory_order_relaxed);
        return wanted && (uint32_t(wanted >> 32) != width || uint32_t(wanted) != height);
    }

    void Deko3DSwapChain::setVsyncEnabled(bool vsyncEnabled) {
        vsync = vsyncEnabled;
        if (swapchain)
            dkSwapchainSetSwapInterval(swapchain, SwapChainInterval(vsync, Deko3DGetOptions().swapInterval));  // port 165
    }

    RenderTexture *Deko3DSwapChain::getTexture(uint32_t textureIndex) {
        return textureIndex < textures.size() ? textures[textureIndex].get() : nullptr;
    }

    bool Deko3DSwapChain::acquireTexture(RenderCommandSemaphore *, uint32_t *textureIndex) {
        if (!swapchain)
            return false;
        // A queue operation: the queue waits for the image before the commands submitted after this.
        const int slot = dkQueueAcquireImage(device->queue, swapchain);
        if (slot < 0)
            return false;
        *textureIndex = uint32_t(slot);
        return true;
    }

    bool Deko3DSwapChain::present(uint32_t textureIndex, RenderCommandSemaphore **, uint32_t) {
        if (!swapchain)
            return false;
        dkQueuePresentImage(device->queue, swapchain, int(textureIndex));
        return true;
    }

    // pgr4-nx (2026-12-07, pgr4_present_cpu_acquire): plume_deko3d.h. dkSwapchainAcquireImage touches only the swap
    // chain's window (NWindow, under its own mutex), not the queue: the render thread takes the image while the command
    // stage submits, and the stage (or whichever thread submits) puts the queue's wait in at the submission.
    // Port 1546: see plume_deko3d.h. The layout the image has but for its format, so the same tiles, kind and size.
    std::unique_ptr<RenderTexture> Deko3DSwapImageAlias(RenderSwapChain *swapChain, uint32_t index) {
        Deko3DSwapChain *sc = static_cast<Deko3DSwapChain *>(swapChain);
        if (!sc || !sc->swapchain || !sc->opaque || index >= sc->textures.size() || !sc->textures[index]->alloc.block)
            return nullptr;
        const Deko3DTexture &of = *sc->textures[index];
        auto t = std::make_unique<Deko3DTexture>(sc->device);
        t->desc = RenderTextureDesc::ColorTarget(sc->width, sc->height, RenderFormat::R8G8B8A8_UNORM);
        t->format = DkImageFormat_RGBA8_Unorm;
        t->type = DkImageType_2D;
        t->ownsMemory = false;
        DkImageLayoutMaker m;
        dkImageLayoutMakerDefaults(&m, sc->device->dk);
        m.flags = sc->aliasFlags;
        m.format = t->format;
        m.dimensions[0] = sc->width;
        m.dimensions[1] = sc->height;
        dkImageLayoutInitialize(&t->layout, &m);
        if (dkImageLayoutGetSize(&t->layout) != dkImageLayoutGetSize(&of.layout))
            return nullptr;
        dkImageInitialize(&t->image, &t->layout, of.alloc.block, of.alloc.offset);  // (t->alloc stays empty: no alias of this one)
        t->compressed = (m.flags & DkImageFlags_HwCompression) != 0;
        t->valid = true;
        return t;
    }

    void Deko3DWaitAcquired(RenderSwapChain *swapChain, RenderCommandSemaphore *semaphore) {
        Deko3DSwapChain *sc = static_cast<Deko3DSwapChain *>(swapChain);
        Deko3DCommandSemaphore *sem = static_cast<Deko3DCommandSemaphore *>(semaphore);
        if (sc && sem && sem->pending) {
            dkQueueWaitFence(sc->device->queue, &sem->fence);
            sem->pending = false;
        }
    }

    bool Deko3DAcquireImageOnCpu(RenderSwapChain *swapChain, RenderCommandSemaphore *semaphore, uint32_t *textureIndex) {
        Deko3DSwapChain *sc = static_cast<Deko3DSwapChain *>(swapChain);
        Deko3DCommandSemaphore *sem = static_cast<Deko3DCommandSemaphore *>(semaphore);
        if (!sc || !sc->swapchain || !sem || !textureIndex)
            return false;
        int slot = -1;
        DkFence fence{};
        dkSwapchainAcquireImage(sc->swapchain, &slot, &fence);
        if (slot < 0)
            return false;
        sem->fence = fence;
        sem->pending = true;
        *textureIndex = uint32_t(slot);
        return true;
    }

    void Deko3DSwapChain::wait() {}
};

// Port 167 (from fnxf_xiii, its note of 2026-10-27): a kickoff that failed (sdk/src/ui/switch_perf.cpp's
// __wrap_nvGpuChannelKickoff calls this), reported at once: deko3d turns its queue to "error" inside that flush and
// stops the game at its next one, so a check around deko3d's calls never runs. Port 157 sends a refused submission
// again in parts first; what fails here failed that too.
extern "C" void RexSwitchGpuKickoffFailed(NvGpuChannel *channel, uint32_t rc) {
    plume::reportChannel(channel, "a kickoff failed", rc);
}
