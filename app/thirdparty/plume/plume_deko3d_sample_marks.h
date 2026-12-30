#pragma once
// Port 1660 (host code round 2, 2026-12-27; Deko3DOptions::sampleMarkList): which textures a draw has had bound for sampling since the
// texture cache was last dropped and since the last wait for the fragments, without touching the textures. Every handle bound wrote both
// epochs into its texture's own line: a line of some hundred objects a frame, met cold (the dearest single thing the command stage
// waited for), for the few textures a barrier asks about. Here a bind puts its image ids on a list, and a barrier looks for its texture there.
//
// - Note: the ids, each once between two waits as a rule ('last': 256 places by the id's low bits, with the stretch they were noted in;
//   an id that another one pushed out is noted twice, which changes no answer).
// - Look: the ids get the names (Deko3DTexture::serial, never used twice) their set has for them. Before anything asks, before the bound set
//   changes, at a list's end, and before the recording thread gives an id another texture: so an id counts for the texture it had when
//   it was noted. A thread that is not the recording one and gives a used id away meanwhile says so (Elsewhere): every texture counts as
//   sampled then until the next drop: a wait too many, never one too few.
// - An alias (Deko3DTexture::aliasOf) has its texture's name with kAlias: it counts for both; its texture never for the alias.
// - Dropped, Waited: the marks before are not of this stretch any more: nothing is walked.
// Only the recording thread's (the lists are recorded one after another), but Elsewhere. Without deko3d: tools/tests/sample_marks_test.cpp.
#include <atomic>
#include <cstdint>
#include <cstring>
#include <vector>

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

#include "plume_few_turns.h"

namespace plume {

struct alignas(64) Deko3DSampleMarks {
    static constexpr uint32_t kMost = 2048, kAtOnce = 32, kPlaces = 256;
    static constexpr uint32_t kIdBits = 0xFFFFFu, kStretch = 0x100000u, kAlias = 0x80000000u;

    uint32_t count = 0;               // words in use
    uint32_t known = 0;               // the first ones are names, the others ids of 'names'
    uint32_t waitFrom = 0;            // the ones noted since the last wait begin here
    uint32_t stretch = kStretch;      // above an id's bits: another one after each wait, drop, set and texture given
    bool allRead = false, allUsed = false;  // not known: every texture counts as sampled since the last drop, the last wait
    uint8_t mode = 1;                       // Deko3DOptions::sampleMarkList, as the list being recorded took it
    bool textures = false;                  // the textures are looked at too: mode 0 and 2, or a draw may be left out (port 1174)
    const std::vector<uint32_t> *names = nullptr;  // the bound set's, by id (0: no texture)
    // For the renderer's report: handles asked to be noted, noted, questions, and how often the list was full.
    uint64_t asked = 0, noted = 0, questions = 0;
    uint32_t full = 0;
    alignas(64) uint32_t last[kPlaces] = {};
    alignas(64) uint32_t words[kMost + kAtOnce];

    // Textures bound for sampling through ids of 'set' (the low 20 bits of each word; at most kAtOnce).
    void Note(const std::vector<uint32_t> &set, const uint32_t *ids, uint32_t n) {
        if (names != &set) [[unlikely]]
            Turn(&set);
        uint32_t at = count;
        const uint32_t now = stretch;
        asked += n;
        PLUME_FEW_TURNS
        for (uint32_t i = 0; i < n; i++) {
            const uint32_t id = ids[i] & kIdBits, want = id | now;
            uint32_t &place = last[id % kPlaces];
            words[at] = id;  // (stays only if it is new)
            at += place != want;
            place = want;
        }
        count = at;
        if (at > kMost) [[unlikely]]
            MakeRoom();
    }

    // The texture named 'name' was sampled since the last drop, since the last wait.
    bool Read(uint32_t name, bool alias) { return Ask(0, name, alias, allRead); }
    bool Used(uint32_t name, bool alias) { return Ask(waitFrom, name, alias, allUsed); }

    void Dropped() {
        noted += count;
        count = known = waitFrom = 0;
        allRead = allUsed = false;
        NewStretch();
    }
    void Waited() {
        waitFrom = count;
        allUsed = false;
        NewStretch();
    }
    // Nothing is known of what was sampled before now.
    [[gnu::noinline]] void Unknown() {
        Dropped();
        allRead = allUsed = true;
    }

    // The ids noted so far get their names.
    void Look() {
        if (known != count || elsewhere.load(std::memory_order_relaxed))
            LookUp();
    }

    // Another set's ids from here on (null: a list's end).
    [[gnu::noinline]] void Turn(const std::vector<uint32_t> *set) {
        Look();
        names = set;
        NewStretch();
    }
    // The recording thread is about to give an id of 'set' another texture.
    void Giving(const std::vector<uint32_t> &set) {
        if (names != &set)
            return;  // (its ids were looked up when it was left)
        Look();
        NewStretch();
    }
    // Another thread is.
    static void Elsewhere() {
        elsewhere.store(true, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);  // before the id's new name
    }

private:
    static inline std::atomic<bool> elsewhere{false};

    void NewStretch() {
        if (!(stretch += kStretch)) [[unlikely]]  // all 4095 were used: none of them is remembered
            Forget();
    }
    [[gnu::noinline, gnu::cold]] void Forget() {
        std::memset(last, 0, sizeof(last));
        stretch = kStretch;
    }
    [[gnu::noinline]] void LookUp() {
        const uint32_t *const of = names ? names->data() : nullptr;
        const uint32_t size = names ? uint32_t(names->size()) : 0u;
        PLUME_NO_VECTORS
        for (uint32_t k = known; k < count; k++)
            words[k] = words[k] < size ? __atomic_load_n(&of[words[k]], __ATOMIC_RELAXED) : 0u;
        known = count;
        std::atomic_thread_fence(std::memory_order_acquire);
        if (elsewhere.load(std::memory_order_relaxed)) [[unlikely]] {
            elsewhere.exchange(false, std::memory_order_acquire);
            Unknown();
        }
    }

    bool Ask(uint32_t from, uint32_t name, bool alias, const bool &all) {
        questions++;
        Look();
        return all || Find(from, name | (alias ? kAlias : 0u), alias ? ~0u : ~kAlias);
    }
    bool Find(uint32_t from, uint32_t name, uint32_t bits) const {
        uint32_t k = from;
#if defined(__aarch64__)
        const uint32x4_t want = vdupq_n_u32(name), mask = vdupq_n_u32(bits);
        PLUME_FEW_TURNS
        for (; k + 8 <= count; k += 8) {
            const uint32x4_t a = vceqq_u32(vandq_u32(vld1q_u32(words + k), mask), want);
            const uint32x4_t b = vceqq_u32(vandq_u32(vld1q_u32(words + k + 4), mask), want);
            if (vmaxvq_u32(vorrq_u32(a, b)))
                return true;
        }
#endif
        PLUME_FEW_TURNS
        for (; k < count; k++)
            if ((words[k] & bits) == name)
                return true;
        return false;
    }

    // Full: each name once in either part; still more than half full: everything before counts as sampled.
    [[gnu::noinline, gnu::cold]] void MakeRoom() {
        full++;
        Look();
        uint32_t before = Once(0, waitFrom), since = Once(waitFrom, count);
        std::memmove(words + before, words + waitFrom, since * sizeof(words[0]));
        if (before + since > kMost / 2) {  // what is older than the last wait: only Read asks for it
            allRead = true;
            std::memmove(words, words + before, since * sizeof(words[0]));
            before = 0;
        }
        if (since > kMost / 2) {
            allUsed = true;
            since = 0;
        }
        waitFrom = before;
        known = count = before + since;
        NewStretch();
    }
    // Puts the names from 'from' to 'end' in order, each once: how many there are.
    [[gnu::noinline, gnu::cold]] uint32_t Once(uint32_t from, uint32_t end) {
        uint32_t *const w = words + from;
        const uint32_t n = end - from;
        PLUME_NO_VECTORS
        for (uint32_t gap = 1023; gap; gap /= 2) {
            for (uint32_t i = gap; i < n; i++) {
                const uint32_t name = w[i];
                uint32_t k = i;
                for (; k >= gap && w[k - gap] > name; k -= gap)
                    w[k] = w[k - gap];
                w[k] = name;
            }
        }
        uint32_t kept = 0;
        PLUME_NO_VECTORS
        for (uint32_t i = 0; i < n; i++)
            if (!kept || w[kept - 1] != w[i])
                w[kept++] = w[i];
        return kept;
    }
};

}  // namespace plume
