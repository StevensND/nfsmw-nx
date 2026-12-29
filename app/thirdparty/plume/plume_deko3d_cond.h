//
// Port 1174 (mf2_nx, MasaGratoR, 2026-12-26: its CondCopy, mf2_colour_lazy_copy): draws that can still be left out after they
// were recorded. The rules alone (plume_deko3d.h Deko3DCondDrawNext / Deko3DCondDrawOverwritten use them;
// tools/tests/deko3d_cond_draws_test.cpp).
//
// A draw that only writes one image is recorded as an indirect draw, its instance count in memory the GPU reads when it reaches
// the draw. If the image is overwritten whole later in the same list, and no command recorded in between reads it, the
// count is set to 0: the GPU draws nothing, and nothing can tell. mf2_nx closes such a copy in its renderer, at the places that move a
// texture to a read layout; the base has paths that sample a texture with no such move (kept texture words, reused
// chains, replays), so here the question is asked where every read has to pass: the command list, which binds every handle and
// records every copy, in the order the GPU runs them (with the command stage: on its thread).
//
// - Made: the image gets the draw's number (never 0, never used twice).
// - Read (sampled, copied from, blitted, resolved from, bound as a target): the number is taken off the image: kept.
// - Read by who knows what (a shader that makes its own handles): every open draw is kept.
// - Overwritten: the image's number, if this list still holds it, names the draw to leave out.
// - The list's end (nothing is submitted before it): every open draw is kept. A number of an older list finds nothing.
//
#pragma once

#include <cstddef>
#include <cstdint>

namespace plume {

struct Deko3DCondDraws {
    static constexpr uint32_t kMax = 32;  // open at once; past that a draw is recorded as it always was
    struct Open {
        uint32_t number;
        uint32_t entry;  // its parameters' place in the list's block
    };
    Open open[kMax] = {};
    uint32_t count = 0;

    bool full() const { return count >= kMax; }

    // The draw is recorded and only wrote the image.
    template <typename Counter>
    void made(uint32_t &imageNumber, uint32_t entry, Counter &numbers) {
        uint32_t n = ++numbers;
        if (n == 0)
            n = ++numbers;
        open[count++] = {n, entry};
        imageNumber = n;
    }

    static void read(uint32_t &imageNumber) {
        if (imageNumber)
            imageNumber = 0;
    }

    void readUnknown() { count = 0; }
    void listEnds() { count = 0; }

    // The entry of the draw to leave out, or -1.
    int32_t overwritten(uint32_t &imageNumber) {
        const uint32_t n = imageNumber;
        imageNumber = 0;
        if (!n)
            return -1;
        for (uint32_t i = 0; i < count; i++) {
            if (open[i].number == n) {
                const int32_t entry = int32_t(open[i].entry);
                open[i] = open[--count];
                return entry;
            }
        }
        return -1;
    }
};

} // namespace plume
