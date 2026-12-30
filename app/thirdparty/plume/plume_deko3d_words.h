#pragma once
// Port 1661 (host code round 2, 2026-12-27; Deko3DOptions::ownWords, renut_stage_own_words): the command words of the deko3d calls a draw is
// made of, written where the call stood. Each of those calls saves eight or ten registers, tests for room, writes two to eight
// words and loads the registers again, and those with a list of words copy it by a call of memcpy: some 25 to 60 instructions for a few stores,
// 600 times a frame in Katamari's hub and 2,000 times in a level. The words and their order are deko3d 0.5.0's own.
//
// What is read of deko3d's command buffer is its write position and the end of its block (CmdBuf's fields at +112 and +120). Where there is
// not room enough the call is made as before: it asks for the next block. plume_deko3d_commands.cpp proves both fields and
// every form here at the start against deko3d's own calls, word by word (Deko3DProveOwnWords); where one differs, all calls stay calls.
//
// No deko3d in this header: tools/tests/deko3d_own_words_test.py runs the library's functions and these side by side.
#include <cstddef>
#include <cstdint>
#include <cstring>

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

#include "plume_few_turns.h"

namespace plume::words {
    constexpr size_t kPosAt = 112, kEndAt = 120;

    // A header: 'count' words follow, for 'method' and the ones after it; all for 'method'; the first for 'method', the others for the
    // next; or a value of 13 bits in the header itself.
    constexpr uint32_t Each(uint32_t method, uint32_t count) { return 1u << 29 | count << 16 | method; }
    constexpr uint32_t Same(uint32_t method, uint32_t count) { return 3u << 29 | count << 16 | method; }
    constexpr uint32_t Value(uint32_t method, uint32_t value) { return 4u << 29 | (value & 0x1FFFu) << 16 | method; }
    constexpr uint32_t Once(uint32_t method, uint32_t count) { return 5u << 29 | count << 16 | method; }

    // Where the next words go, or null: not room for 'count' of them (deko3d wants one more than it writes, so this does too).
    [[gnu::always_inline]] inline uint32_t *Room(const void *cmd, uint32_t count) {
        uint32_t *at, *end;
        std::memcpy(&at, static_cast<const char *>(cmd) + kPosAt, sizeof(at));
        std::memcpy(&end, static_cast<const char *>(cmd) + kEndAt, sizeof(end));
        if (!(at + count < end))
            return nullptr;
        if (!at)  // (then 'end' is null too, and there was no room: a caller's own test of the answer is this one)
            __builtin_unreachable();
        return at;
    }
    [[gnu::always_inline]] inline void Done(void *cmd, uint32_t *at) { std::memcpy(static_cast<char *>(cmd) + kPosAt, &at, sizeof(at)); }

    // A float as the whole number at or below it, and as the one nearer to zero, not below 0 (the processor's own conversions).
    [[gnu::always_inline]] inline uint32_t Below(float f) {
#if defined(__aarch64__)
        return vcvtms_u32_f32(f);
#else
        return f > 0.0f ? uint32_t(__builtin_floorf(f)) : 0u;
#endif
    }
    [[gnu::always_inline]] inline uint32_t Whole(float f) {
#if defined(__aarch64__)
        return vcvts_u32_f32(f);
#else
        return f > 0.0f ? uint32_t(f) : 0u;
#endif
    }

    // 'count' words, at least one.
    [[gnu::always_inline]] inline uint32_t *Copy(uint32_t *to, const void *from, uint32_t count) {
#if defined(__aarch64__)
        const uint32_t *f = static_cast<const uint32_t *>(from);
        uint32_t *const end = to + count;
        if (count >= 4) [[likely]] {
            const uint32x4_t last = vld1q_u32(f + count - 4);  // (over words already copied, if there are not four left)
            PLUME_FEW_TURNS
            for (; count > 8; count -= 8, f += 8, to += 8) {
                const uint32x4_t a = vld1q_u32(f), b = vld1q_u32(f + 4);
                vst1q_u32(to, a);
                vst1q_u32(to + 4, b);
            }
            if (count > 4)
                vst1q_u32(to, vld1q_u32(f));
            vst1q_u32(end - 4, last);
            return end;
        }
        PLUME_FEW_TURNS
        for (; to != end; ++to, ++f)
            *to = *f;
        return end;
#else
        std::memcpy(to, from, size_t(count) * 4);
        return to + count;
#endif
    }

    // dkCmdBufPushConstants: 7 words and the data's.
    [[gnu::always_inline]] inline uint32_t *PushConstants(uint32_t *w, uint64_t address, uint32_t uboSize, uint32_t offset, const void *data,
                                                          uint32_t count) {
        w[0] = Each(0x8E0, 4);  // the constant buffer selected: its size, its address, the place in it
        w[1] = (uboSize + 0xFFu) & ~0xFFu;
        w[2] = uint32_t(address >> 32);
        w[3] = uint32_t(address);
        w[4] = offset;
        w[5] = Value(0x68B, 0);
        w[6] = Same(0x8E4, 0) | (count & 0x1FFFu) << 16;
        return Copy(w + 7, data, count);
    }

    // Port 1669: the cache lines that lie wholly in the 'count' words at 'to', which are all written next, made this core's and empty: nothing
    // of what they held is read from memory for it. (Command memory is a ring of blocks that comes round after a few frames: none of it is in
    // a cache.) Lines of 64 bytes, checked at the start (LinesOf64).
    [[gnu::always_inline]] inline void EmptyLines(uint32_t *to, uint32_t count) {
        const uintptr_t end = reinterpret_cast<uintptr_t>(to + count);
        PLUME_FEW_TURNS
        for (uintptr_t at = (reinterpret_cast<uintptr_t>(to) + 63) & ~uintptr_t(63); at + 64 <= end; at += 64) {
#if defined(__aarch64__)
            __asm__ volatile("dc zva, %0" : : "r"(at) : "memory");
#else
            std::memset(reinterpret_cast<void *>(at), 0, 64);
#endif
        }
    }
    inline bool LinesOf64() {
#if defined(__aarch64__)
        uint64_t v;
        __asm__("mrs %0, dczid_el0" : "=r"(v));
        return (v & 0x1F) == 4;  // (bit 4: not allowed; bits 0-3: words of a line, as a power of two)
#else
        return true;
#endif
    }

    // Port 1666: 'count' words (a multiple of four) with their bytes turned round; 'flush': one whose exponent is all ones becomes 0.
    [[gnu::always_inline]] inline uint32_t *Swap(uint32_t *to, const void *from, uint32_t count, bool flush) {
#if defined(__aarch64__)
        const uint8_t *f = static_cast<const uint8_t *>(from);
        uint32_t *const end = to + count;
        const auto turned = [&](uint32_t at) { return vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(f + at))); };
        // (Its sign shifted out, a word whose exponent is all ones is 0xFF000000 or more: a value an instruction holds, no load for it.)
        const uint32x4_t above = vdupq_n_u32(0xFF000000u);
        const auto kept = [&](uint32x4_t v) { return vbicq_u32(v, vcgeq_u32(vaddq_u32(v, v), above)); };
        const auto all = [&](auto &&word) {
            PLUME_FEW_TURNS
            for (; end - to >= 16; to += 16, f += 64) {
                const uint32x4_t a = word(turned(0)), b = word(turned(16)), c = word(turned(32)), d = word(turned(48));
                vst1q_u32(to, a);
                vst1q_u32(to + 4, b);
                vst1q_u32(to + 8, c);
                vst1q_u32(to + 12, d);
            }
            PLUME_FEW_TURNS
            for (; to != end; to += 4, f += 16)
                vst1q_u32(to, word(turned(0)));
        };
        if (flush)
            all(kept);
        else
            all([](uint32x4_t v) { return v; });
        return end;
#else
        for (uint32_t k = 0; k < count; k++) {
            uint32_t v;
            std::memcpy(&v, static_cast<const char *>(from) + 4 * k, 4);
            v = __builtin_bswap32(v);
            to[k] = flush && (v & 0x7F800000u) == 0x7F800000u ? 0u : v;
        }
        return to + count;
#endif
    }
    [[gnu::always_inline]] inline uint32_t *PushSwapped(uint32_t *w, uint64_t address, uint32_t uboSize, uint32_t offset, const void *data,
                                                        uint32_t count, bool flush) {
        w[0] = Each(0x8E0, 4);
        w[1] = (uboSize + 0xFFu) & ~0xFFu;
        w[2] = uint32_t(address >> 32);
        w[3] = uint32_t(address);
        w[4] = offset;
        w[5] = Value(0x68B, 0);
        w[6] = Same(0x8E4, 0) | (count & 0x1FFFu) << 16;
        return Swap(w + 7, data, count, flush);
    }

    // dkCmdBufBindTextures, a graphics stage: 3 words and the handles.
    [[gnu::always_inline]] inline uint32_t *BindTextures(uint32_t *w, uint32_t stage, uint32_t first, const uint32_t *handles, uint32_t count) {
        w[0] = Value(0xE06, stage * 104 + first + 4);
        w[1] = Value(0x68B, 0);
        w[2] = Same(0x8E4, 0) | (count & 0x1FFFu) << 16;
        return Copy(w + 3, handles, count);
    }

    // dkCmdBufBindVtxBuffers, one of them: 6 words.
    [[gnu::always_inline]] inline uint32_t *BindVtxBuffer(uint32_t *w, uint32_t slot, uint64_t address, uint32_t size) {
        const uint64_t from = size ? address : 0x1000u, last = size ? address + size - 1 : 0xFFFu;
        w[0] = Each(0x701 + 4 * slot, 2);
        w[1] = uint32_t(from >> 32);
        w[2] = uint32_t(from);
        w[3] = Each(0x7C0 + 2 * slot, 2);
        w[4] = uint32_t(last >> 32);
        w[5] = uint32_t(last);
        return w + 6;
    }

    // dkCmdBufBindIdxBuffer: 4 words.
    [[gnu::always_inline]] inline uint32_t *BindIdxBuffer(uint32_t *w, uint32_t format, uint64_t address) {
        w[0] = Each(0x5F2, 2);
        w[1] = uint32_t(address >> 32);
        w[2] = uint32_t(address);
        w[3] = Value(0x5F6, format);
        return w + 4;
    }

    // dkCmdBufDraw: at most 7 words.
    [[gnu::always_inline]] inline uint32_t *Draw(uint32_t *w, uint32_t primitive, uint32_t vertices, uint32_t instances, uint32_t firstVertex,
                                                 uint32_t firstInstance) {
        if (firstInstance)
            *w++ = Value(0xE06, 0);
        w[0] = Once(0xE00, 5);
        w[1] = primitive;
        w[2] = vertices;
        w[3] = instances;
        w[4] = firstVertex;
        w[5] = firstInstance;
        return w + 6;
    }

    // dkCmdBufDrawIndexed: at most 8 words.
    [[gnu::always_inline]] inline uint32_t *DrawIndexed(uint32_t *w, uint32_t primitive, uint32_t indices, uint32_t instances, uint32_t firstIndex,
                                                        int32_t baseVertex, uint32_t firstInstance) {
        if (uint32_t(baseVertex) | firstInstance)
            *w++ = Value(0xE06, 0);
        w[0] = Once(0xE02, 6);
        w[1] = primitive;
        w[2] = indices;
        w[3] = instances;
        w[4] = firstIndex;
        w[5] = uint32_t(baseVertex);
        w[6] = firstInstance;
        return w + 7;
    }

    // dkCmdBufSetScissors, one of them: 3 words.
    [[gnu::always_inline]] inline uint32_t *SetScissor(uint32_t *w, uint32_t index, uint32_t x, uint32_t y, uint32_t width, uint32_t height) {
        w[0] = Each(0x381 + 4 * index, 2);
        w[1] = x | (x + width) << 16;
        w[2] = y | (y + height) << 16;
        return w + 3;
    }

    // Port 1662: 'count' words (none too) in steps of four: up to three words behind them are written as well, which the next ones lie over
    // and the room asked for has to hold. For short pieces one after another.
    [[gnu::always_inline]] inline uint32_t *Pieces(uint32_t *to, const uint32_t *from, uint32_t count) {
        PLUME_FEW_TURNS
        for (uint32_t k = 0; k < count; k += 4)
#if defined(__aarch64__)
            vst1q_u32(to + k, vld1q_u32(from + k));
#else
            std::memcpy(to + k, from + k, 16);
#endif
        return to + count;
    }

    // dkCmdBufBindShaders's end: the graphics stages in 'mask' (bit DkStage) that have no shader: at most 5 words.
    [[gnu::always_inline]] inline uint32_t *NoShaders(uint32_t *w, uint32_t mask) {
        PLUME_FEW_TURNS
        for (uint32_t stage = 1; stage < 5; stage++) {
            if (mask >> stage & 1u)
                *w++ = Value(0x810 + 16 * stage, 16 * (stage + 1));
        }
        if (mask & 8u)
            *w++ = Value(0x47C, 0);  // (without a geometry shader: no layer from one)
        return w;
    }

    // dkCmdBufBindVtxAttribState: 1 + 'set' words: deko3d writes all 32, the ones from 'count' on as a constant. Here only up to 'set': the
    // ones behind it are that constant already. Those in 'drop' (below 'count') are made the constant too. Up to three words behind them are
    // written as well (Pieces).
    constexpr uint32_t kAttribs = 32, kNoAttrib = 0x3A400040u;
    [[gnu::always_inline]] inline uint32_t *VtxAttribs(uint32_t *w, const uint32_t *states, uint32_t drop, uint32_t count, uint32_t set) {
        if (!set)
            return w;
        *w++ = Each(0x458, set);
        Pieces(w, states, count);
        PLUME_FEW_TURNS
        for (uint32_t k = count; k < set; k += 4) {
#if defined(__aarch64__)
            vst1q_u32(w + k, vdupq_n_u32(kNoAttrib));
#else
            for (uint32_t j = 0; j < 4; j++)
                w[k + j] = kNoAttrib;
#endif
        }
        PLUME_FEW_TURNS
        for (; drop; drop &= drop - 1)
            w[__builtin_ctz(drop)] = kNoAttrib;
        return w + set;
    }

    // dkCmdBufBindVtxBufferState: the buffers there are ('states': the stride and the divisor of each), 2 or 4 words each; and the ones that go
    // ('count' to 'set'; deko3d writes all from 'count' to 15), a word each.
    constexpr uint32_t kBuffers = 16;
    inline uint32_t *VtxBuffers(uint32_t *w, const uint32_t *states, uint32_t count) {
        for (uint32_t k = 0; k < count; k++) {
            const uint32_t stride = states[2 * k], divisor = states[2 * k + 1];
            *w++ = Value(0x700 + 4 * k, 0x1000u | (stride & 0xFFFu));
            *w++ = Value(0x620 + k, divisor != 0);
            if (divisor) {
                *w++ = Each(0x703 + 4 * k, 1);
                *w++ = divisor;
            }
        }
        return w;
    }
    [[gnu::always_inline]] inline uint32_t *NoVtxBuffers(uint32_t *w, uint32_t count, uint32_t set) {
        PLUME_NO_VECTORS
        for (uint32_t k = count; k < set; k++)
            *w++ = Value(0x700 + 4 * k, 0);
        return w;
    }

    // Port 1665: dkCmdBufBarrier, any but a Full one (that one ends the piece of commands before it and the one after: deko3d's own call):
    // at most 11 words. 'mode': DkBarrier; 'flags': DkInvalidateFlags.
    inline uint32_t *Barrier(uint32_t *w, uint32_t mode, uint32_t flags) {
        if (mode == 1)
            *w++ = Value(0x3DF, 0);
        else if (mode == 2)
            *w++ = Value(0x378, 0);
        else if (mode == 3)
            *w++ = Value(0x044, 0);
        if (flags & 1u)
            *w++ = mode == 1 || mode == 2 ? Value(0x3DD, 0) : Value(0x4A2, 0);
        if (flags & 2u)
            *w++ = Value(0x369, 0x1011);
        if (flags & 4u) {
            *w++ = Value(0x50A, 0);
            *w++ = Value(0x509, 0);
        }
        if (flags & 8u)
            *w++ = Value(0x4B2, 0);
        if (flags & 16u) {
            *w++ = 0x2001C00Bu;
            *w++ = 0x80000000u;
            *w++ = 0x2001C00Bu;
            *w++ = 0x70000000u;
        }
        return w;
    }

    // dkCmdBufBindUniformBuffers, one of a graphics stage's: at most 5 words.
    [[gnu::always_inline]] inline uint32_t *BindUniform(uint32_t *w, uint32_t stage, uint32_t slot, uint64_t address, uint32_t size) {
        const uint32_t method = 0x904 + 8 * stage, at = 16 * (slot + 2) & 0x1F0u;
        if (size) {
            *w++ = Each(0x8E0, 3);
            *w++ = (size + 0xFFu) & ~0xFFu;
            *w++ = uint32_t(address >> 32);
            *w++ = uint32_t(address);
        }
        *w++ = Value(method, at | uint32_t(size != 0));
        return w;
    }

    // dkCmdBufBindStorageBuffers, one of a graphics stage's: 6 words ('extents': a DkBufExtents).
    [[gnu::always_inline]] inline uint32_t *BindStorage(uint32_t *w, uint32_t stage, uint32_t slot, const void *extents) {
        w[0] = Value(0xE06, 104 * stage + 4 * slot + 44);
        w[1] = Same(0x8E4, 0) | 4u << 16;
        return Copy(w + 2, extents, 4);
    }

    // dkCmdBufBindImageDescriptorSet (0x55D) and dkCmdBufBindSamplerDescriptorSet (0x557): 8 words.
    inline uint32_t *BindDescriptors(uint32_t *w, uint32_t method, uint64_t address, uint32_t count) {
        for (uint32_t k = 0; k < 2; k++, w += 4, method += 0x2000) {
            w[0] = Each(method, 3);
            w[1] = uint32_t(address >> 32);
            w[2] = uint32_t(address);
            w[3] = count - 1;
        }
        return w;
    }

    // Eight numbers against eight: bit k where the k-th ones differ.
    [[gnu::always_inline]] inline uint32_t Differ(const uint32_t (&a)[8], const uint32_t (&b)[8]) {
#if defined(__aarch64__)
        static constexpr uint16_t kBits[8] = {1, 2, 4, 8, 16, 32, 64, 128};
        const uint32x4_t low = vceqq_u32(vld1q_u32(a), vld1q_u32(b)), high = vceqq_u32(vld1q_u32(a + 4), vld1q_u32(b + 4));
        return vaddvq_u16(vbicq_u16(vld1q_u16(kBits), vuzp1q_u16(vreinterpretq_u16_u32(low), vreinterpretq_u16_u32(high))));
#else
        uint32_t bits = 0;
        for (uint32_t k = 0; k < 8; k++)
            bits |= uint32_t(a[k] != b[k]) << k;
        return bits;
#endif
    }

    // dkCmdBufSetViewports, one of them (upper-left origin, depth 0 to 1: the device's flags): 12 words. 'flipped': the transform's y the
    // other way round (scaleY = +height / 2): the register written once, right, instead of again after it.
    [[gnu::always_inline]] inline uint32_t *SetViewport(uint32_t *w, uint32_t index, float x, float y, float width, float height, float nearZ,
                                                        float farZ, bool flipped) {
        const float halfWidth = width * 0.5f, halfHeight = height * 0.5f, range = farZ - nearZ;
        const float transform[6] = {halfWidth, flipped ? halfHeight : -halfHeight, range, halfWidth + x, halfHeight + y, nearZ};
        const bool rising = range >= 0.0f;
        const float depth[2] = {rising ? nearZ : farZ, rising ? farZ : nearZ};
        const uint32_t left = Below(x), top = Below(y);
        w[0] = Each(0x280 + 8 * index, 6);
        std::memcpy(w + 1, transform, sizeof(transform));
        w[7] = Each(0x300 + 4 * index, 4);
        w[8] = left | Whole(__builtin_ceilf(width + x) - float(left)) << 16;
        w[9] = top | Whole(__builtin_ceilf(height + y) - float(top)) << 16;
        std::memcpy(w + 10, depth, sizeof(depth));
        return w + 12;
    }

    // dkCmdBufReportCounter of DkCounter_Timestamp: 6 words. (Port 1558: these were the words of counter 0, DkCounter_TimestampPipelineTop, whose
    // time is taken when the work before it has started; this one's is taken when that work has finished.)
    [[gnu::always_inline]] inline uint32_t *ReportTimestamp(uint32_t *w, uint64_t address) {
        w[0] = Each(0x6C0, 4);
        w[1] = uint32_t(address >> 32);
        w[2] = uint32_t(address);
        w[3] = 0;
        w[4] = 0x0000F002u;
        w[5] = Value(0x3E0, 0);
        return w + 6;
    }
}  // namespace plume::words
