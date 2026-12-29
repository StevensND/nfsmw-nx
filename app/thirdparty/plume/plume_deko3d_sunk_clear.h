#pragma once
// Port 1289 (renut-ultimate, 2026-12-27; Deko3DOptions::sunkClears, renut_deko3d_sunk_clears): the clears of a multisampled target that
// are not sent yet. A 360 game clears its target in its last resolve, strip by strip in a tiled frame, and again when its next pass
// starts; the first ones are written to memory (multisampled, compressed or not) for nothing. A clear is held with its target instead
// and sent when the target is next used: before a draw into it, a read, a copy. One that a later clear covers is never sent.
// Only what is held and in which order, without deko3d: tools/tests/sunk_clear_test.cpp checks it against clears made at once.
#include <cstdint>
#include <cstring>

#include "plume_few_turns.h"

namespace plume {

struct Deko3DSunkClears {
    static constexpr uint32_t kMost = 8;
    static constexpr uint32_t kColour = 1, kDepth = 1, kStencil = 2;  // planes (a colour target has one)

    struct Rect {
        int32_t left = 0, top = 0, right = 0, bottom = 0;
        bool Empty() const { return right <= left || bottom <= top; }
        bool Holds(const Rect &r) const { return left <= r.left && top <= r.top && right >= r.right && bottom >= r.bottom; }
    };
    struct Clear {
        Rect rect;
        uint32_t planes = 0;
        uint32_t value[4] = {};  // a colour's four words; or the depth's word and the stencil
    };

    uint32_t count = 0;   // (port 1664: before them, so that it lies with the first)
    Clear clears[kMost];  // in the order they were made

    // What a clear (or anything else) writes whole: the held clears under it go, plane by plane. Returns how many went.
    [[gnu::noinline]] uint32_t Cover(const Rect &rect, uint32_t planes) {
        uint32_t i = 0;
        PLUME_FEW_TURNS
        while (i < count && !rect.Holds(clears[i].rect))  // port 1454: those before the first one it holds stay where they are
            i++;
        uint32_t kept = i, gone = 0;
        for (; i < count; i++) {
            const uint32_t left = rect.Holds(clears[i].rect) ? clears[i].planes & ~planes : clears[i].planes;
            if (!left) {
                gone++;
                continue;
            }
            if (kept != i)
                clears[kept] = clears[i];
            clears[kept++].planes = left;
        }
        count = kept;
        return gone;
    }

    // Holds a clear. 'dropped' counts the held ones that will not be sent now (covered, or one with this). false: no room, nothing
    // changed but what it covers: the caller sends the held ones first.
    // Port 1454: the first one in line; one that comes to others in Meet.
    bool Hold(const Rect &rect, uint32_t planes, const uint32_t (&value)[4], uint32_t &dropped) {
        if (rect.Empty() || !planes)
            return true;
        if (count) {
            if (Meet(rect, planes, value, dropped))
                return true;
            if (count == kMost)
                return false;
        }
        Clear &c = clears[count++];
        c.rect = rect;
        c.planes = planes;
        std::memcpy(c.value, value, sizeof(value));
        return true;
    }

    // Port 1530: the planes that have a clear held.
    uint32_t Planes() const {
        uint32_t planes = 0;
        PLUME_FEW_TURNS
        for (uint32_t i = 0; i < count; i++)
            planes |= clears[i].planes;
        return planes;
    }

    // Port 1976: a clear of all of 'plane' over 'width' x 'height' is held.
    [[gnu::noinline, gnu::cold]] bool Whole(uint32_t plane, uint32_t width, uint32_t height) const {
        const Rect all{0, 0, int32_t(width), int32_t(height)};
        PLUME_FEW_TURNS
        for (uint32_t i = 0; i < count; i++)
            if ((clears[i].planes & plane) == plane && clears[i].rect.Holds(all))
                return true;
        return false;
    }

    // Port 1530: the others were sent: only the clears of 'planes' stay, in their order (a stencil's without the depth it came with, or
    // the next strip of the same stencil would not be one with it).
    [[gnu::noinline]] void Leave(uint32_t planes) {
        uint32_t kept = 0;
        PLUME_FEW_TURNS
        for (uint32_t i = 0; i < count; i++) {
            const uint32_t left = clears[i].planes & planes;
            if (!left)
                continue;
            if (kept != i)
                clears[kept] = clears[i];
            if (!(left & kDepth))
                clears[kept].value[0] = 0;
            clears[kept++].planes = left;
        }
        count = kept;
    }

    // Everything held lies inside 'width' x 'height' (a bind whose other target is smaller would cut the clears).
    bool Within(uint32_t width, uint32_t height) const {
        PLUME_FEW_TURNS
        for (uint32_t i = 0; i < count; i++)
            if (clears[i].rect.right > int32_t(width) || clears[i].rect.bottom > int32_t(height))
                return false;
        return true;
    }

private:
    // A clear and those held before it: the ones under it go; true: it is one with the last of them now.
    [[gnu::noinline]] bool Meet(const Rect &rect, uint32_t planes, const uint32_t (&value)[4], uint32_t &dropped) {
        dropped += Cover(rect, planes);
        if (!count)
            return false;
        Clear &last = clears[count - 1];
        if (last.planes != planes || !Same(last.value, value) || !Join(last.rect, rect))  // the strip next to the last one, with its value
            return false;
        dropped++;
        if (count > 1) {
            const Clear joined = last;
            count--;
            dropped += Cover(joined.rect, joined.planes);
            clears[count++] = joined;
        }
        return true;
    }
    static bool Same(const uint32_t (&a)[4], const uint32_t (&b)[4]) {
        return std::memcmp(a, b, sizeof(a)) == 0;
    }
    static bool Join(Rect &a, const Rect &b) {
        if (a.top == b.top && a.bottom == b.bottom && (a.right == b.left || b.right == a.left)) {
            a.left = a.left < b.left ? a.left : b.left;
            a.right = a.right > b.right ? a.right : b.right;
            return true;
        }
        if (a.left == b.left && a.right == b.right && (a.bottom == b.top || b.bottom == a.top)) {
            a.top = a.top < b.top ? a.top : b.top;
            a.bottom = a.bottom > b.bottom ? a.bottom : b.bottom;
            return true;
        }
        return false;
    }
};

}  // namespace plume
