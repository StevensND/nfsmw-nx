#pragma once
// Port 1976 (renut-ultimate, 2026-12-28; renut_taa_marks): marks in the stencil. A pass that wants to know of every pixel which thing its depth is of
// (TAA: the things that move by themselves) had each such thing drawn a second time into a target of its own. The depth target has a stencil plane, and
// while the game's whole clear of it is held (port 1530) no draw of the game has asked for it: until then each draw that writes depth writes a number
// there too, in the same draw. The game sees nothing of it: its first draw with a stencil test sends the held clear, which wipes the marks, and
// whoever wanted them is told that they are lost.
// Only the rules, without deko3d: tools/tests/depth_marks_test.py runs them with plume's own functions against a GPU of words.
#include <cstdint>
#include <cstdio>
#include <iterator>

namespace plume {

// A pipeline's depth and stencil test, in deko3d's numbers (compare: 1 never, less, equal, less or equal, greater, not equal, greater or equal, 8
// always; the reference stands on the left. Operations: 1 keep, zero, replace, up and stop, down and stop, invert, up and round, 8 down and round).
struct Deko3DStencilTest {
    uint8_t compare = 8, fail = 1, pass = 1, depthFail = 1, reference = 0, readMask = 0xFF, writeMask = 0xFF;
    bool twoSided = false, depthTest = false, depthWrite = false;
};

// Why a scene's marks are gone, for the log: what it was in the low byte, more about it above.
struct Deko3DMarksLoss {
    enum Why : uint8_t { kNone, kNoClear, kNotWhole, kImage, kDraw, kBarrier, kCopy, kOtherClear, kClearNow, kCounts, kDrawnOver };
    static constexpr uint64_t Of(Why why, uint64_t about = 0) { return uint64_t(why) | about << 8; }
    // (kNotWhole: how many clears of the stencil are held, and where the first of them is)
    static constexpr uint64_t Part(uint32_t clears, int32_t left, int32_t top, int32_t right, int32_t bottom) {
        const auto at = [](int32_t v, uint32_t place) { return uint64_t(v < 0 ? 0 : v > 8191 ? 8191 : v) << place; };
        return Of(kNotWhole, uint64_t(clears & 15u) | at(left, 4) | at(top, 17) | at(right, 30) | at(bottom, 43));
    }
    static constexpr uint64_t Test(const Deko3DStencilTest &t) {
        return Of(kDraw, uint64_t(t.compare & 15u) | uint64_t(t.fail & 15u) << 4 | uint64_t(t.pass & 15u) << 8 | uint64_t(t.depthFail & 15u) << 12 |
                             uint64_t(t.reference) << 16 | uint64_t(t.readMask) << 24 | uint64_t(t.writeMask) << 32 | uint64_t(t.twoSided) << 40 |
                             uint64_t(t.depthTest) << 41 | uint64_t(t.depthWrite) << 42);
    }
    [[gnu::noinline, gnu::cold]] static void Tell(uint64_t loss, uint32_t width, uint32_t height, char *to, size_t size) {
        static constexpr const char *kCompare[8] = {"never", "<", "=", "<=", ">", "!=", ">=", "always"};
        static constexpr const char *kOp[8] = {"keep", "zero", "replace", "up", "down", "invert", "up around", "down around"};
        const uint64_t a = loss >> 8;
        const auto bits = [a](uint32_t place, uint32_t count) { return uint32_t(a >> place) & ((1u << count) - 1); };
        const auto name = [&](const char *const (&of)[8], uint32_t place) { return of[(bits(place, 4) - 1) & 7u]; };
        switch (Why(loss & 0xFF)) {
        case kNone: std::snprintf(to, size, "it is not known why"); break;
        case kNoClear: std::snprintf(to, size, "no clear of its stencil was held back at its first draw (%u clears held, planes %u)", bits(0, 8), bits(8, 8)); break;
        case kNotWhole:
            std::snprintf(to, size, "the clear held back at its first draw is not of all of its stencil: %u clears, the first %u,%u to %u,%u of %ux%u", bits(0, 4),
                          bits(4, 13), bits(17, 13), bits(30, 13), bits(43, 13), width, height);
            break;
        case kImage:
            std::snprintf(to, size, "its depth image cannot have them (%u: 1 not a plain one, 2 its stencil has a view of its own, 4 no stencil clears are held back)", bits(0, 8));
            break;
        case kDraw:
            std::snprintf(to, size, "a draw with a stencil test asked for the clear held back (%u %s stencil, masks %02X %02X; fails: %s, passes: %s, depth fails: %s%s; depth %s)",
                          bits(16, 8), name(kCompare, 0), bits(24, 8), bits(32, 8), name(kOp, 4), name(kOp, 8), name(kOp, 12), bits(40, 1) ? "; the back faces otherwise" : "",
                          !bits(41, 1) ? "not tested" : bits(42, 1) ? "tested and written" : "tested");
            break;
        case kBarrier: std::snprintf(to, size, "its depth moved to layout %u, for which the clear held back was sent", bits(0, 8)); break;
        case kCopy: std::snprintf(to, size, "a copy or a resolve (layout %u) needed the clear held back", bits(0, 8)); break;
        case kOtherClear: std::snprintf(to, size, "another clear sent the one held back"); break;
        case kClearNow: std::snprintf(to, size, "its stencil was cleared at once in the middle of it (to %u, %u parts)", bits(0, 8), bits(8, 16)); break;
        case kCounts: std::snprintf(to, size, "the game's counts of a pass before may still be in its stencil"); break;
        case kDrawnOver: {
            static constexpr const char *kOver[] = {"", "; left out by a count of the GPU, or its numbers are the GPU's", "; a query counts it", "; the draw is of something that moves",
                                                    "; too many such draws", "; it draws over a depth that is there"};
            std::snprintf(to, size, "a draw wrote depth while the game's counts (of %u triangles) may still have been in its stencil (its draws, the last one on the right: %X%s)", bits(0, 16),
                          uint32_t(a >> 16), kOver[bits(48, 8) < std::size(kOver) ? bits(48, 8) : 0]);
            break;
        }
        }
    }
};

// Port 1978 (renut_taa_marks_shadows): the game's counts beside the marks. A stencil shadow (Beautiful Katamari's under the ball) counts the faces of a
// volume up and down in the stencil in the middle of the scene, darkens where something is left and sets that back to 0; things are drawn before and
// behind it. The game's stencil is 0 everywhere before and after, so its eight bits have room for both, by their value: up to 127 it is a mark (0: none)
// and the game's stencil is 0 there; from 128 on the game's is the value less 128, and the pixel has no mark. The game's draws are made with another
// test that says the same of these values as theirs does of the game's:
//   counting up (always, a face adds 1): first the same draw without its colours, which makes a value below 128 one of 128 where the count will go up;
//     then the draw as it is. The two find the same pixels: neither writes depth.
//   counting down, not below 0: the draw without its counting; then without its colours, where the value is above 128. A game's 0 stays 0, and the
//     mark there stays.
//   asking (count against a number): the same with 128 more. What it sets to 0 where the count is 0 already stays as it is.
// No draw may write depth while a count may be there (its mark would overwrite the count): from the first draw that counts up until one that sets to 0
// whatever count it finds and is known to write every pixel (the renderer's proof). A value cannot come past 255 as long as no more than 127
// triangles have counted up. Whoever else looks at the stencil while counts may be there gets the game's: two draws over the whole of it take the
// marks out and 128 off the others (Deko3DCommandList::takeMarksOut).
struct Deko3DMarkCounts {
    static constexpr uint8_t kBase = 128;
    static constexpr uint32_t kMostMarks = kBase - 1, kMostUps = 255 - kBase;
    enum State : uint8_t { kNone, kNoCounts, kCounts };  // not shared: the stencil is as Deko3DDepthMarks says; no count is there; counts may be
    State state = kNone;
    uint8_t ups = 0;  // the triangles that counted up since there was none
    // For the log of a loss: the draws that counted or asked, the last one lowest, four bits each: 1 up, 2 down, 3 wiped every pixel, 4 wiped, not
    // known to be everywhere, 5 known to be, in targets that are not all of the depth, 6 asked.
    uint32_t made = 0;
    uint8_t overs = 0;  // port 1998: the draws over counts since Begin

    struct Plan {
        enum Kind : uint8_t { kNo, kUp, kDown, kAsk };
        Kind kind = kNo;
        bool wipes = false;             // it leaves no count where it draws
        Deko3DStencilTest first, then;  // (kUp: 'first' has no colours; kDown: 'then' has none; kAsk: 'then' alone)
    };
    static Plan Of(const Deko3DStencilTest &t) {
        enum : uint8_t { kKeep = 1, kZero, kReplace, kIncr, kDecr, kInvert, kIncrWrap, kDecrWrap };
        enum : uint8_t { kNever = 1, kLess, kEqual, kLessEqual, kGreater, kNotEqual, kGreaterEqual, kAlways };
        Plan p;
        if (t.twoSided || t.depthWrite || t.writeMask != 0xFF)
            return p;
        const uint8_t depthFail = t.depthTest ? t.depthFail : uint8_t(kKeep);
        p.then = t;
        p.then.depthFail = depthFail;
        p.then.readMask = 0xFF;
        if (t.compare == kAlways) {
            const auto up = [](uint8_t op) { return op == kIncr || op == kIncrWrap; };
            p.then.fail = kKeep;
            if ((up(t.pass) || t.pass == kKeep) && (up(depthFail) || depthFail == kKeep)) {
                if (t.pass == kKeep && depthFail == kKeep) {
                    p.kind = Plan::kAsk;  // (it asks nothing)
                    return p;
                }
                p.kind = Plan::kUp;
                p.first = p.then;
                p.first.compare = kGreater;
                p.first.reference = kBase;
                p.first.pass = up(t.pass) ? kReplace : kKeep;
                p.first.depthFail = up(depthFail) ? kReplace : kKeep;
            } else if ((t.pass == kDecr || t.pass == kKeep) && (depthFail == kDecr || depthFail == kKeep)) {
                p.kind = Plan::kDown;
                p.first = p.then;
                p.first.pass = p.first.depthFail = kKeep;
                p.then.compare = kLess;
                p.then.reference = kBase;
            }
            return p;
        }
        if (t.readMask != 0xFF || t.reference >= kBase || t.compare < kNever || t.compare > kAlways)
            return p;
        // What the test says of a count of 0, and whether it says yes, or no, of any other (1 to 127).
        const uint32_t r = t.reference;
        const bool less = t.compare == kLess || t.compare == kLessEqual || t.compare == kNotEqual;          // r < count is a yes
        const bool same = t.compare == kEqual || t.compare == kLessEqual || t.compare == kGreaterEqual;
        const bool more = t.compare == kGreater || t.compare == kGreaterEqual || t.compare == kNotEqual;    // r > count is one
        const bool none = r ? more : same;
        const bool yes = (less && r < kMostUps) || (same && r) || (more && r > 1), no = (!less && r < kMostUps) || (!same && r) || (!more && r > 1);
        // 'op' where the test's answer is one that a count of 0 gets ('zero') or another count ('other'). false: it would take marks.
        const auto mapped = [](uint8_t op, bool zero, bool other, uint8_t &to) {
            to = !zero || !other ? op : uint8_t(kKeep);
            if (op == kZero && zero)
                to = kKeep;
            return op == kKeep || (op == kZero && !(zero && other));
        };
        if (!mapped(t.pass, none, yes, p.then.pass) || !mapped(depthFail, none, yes, p.then.depthFail) || !mapped(t.fail, !none, no, p.then.fail))
            return p;
        p.kind = Plan::kAsk;
        p.wipes = (!yes || (t.pass == kZero && (!t.depthTest || depthFail == kZero))) && (!no || t.fail == kZero);
        if (t.compare == kNever)
            return p;
        p.then.reference = uint8_t(kBase + r);
        if (!r)  // against 0: a mark is less than 128, and as good as it
            p.then.compare = t.compare == kLess || t.compare == kNotEqual ? uint8_t(kLess) : t.compare == kGreater ? uint8_t(kNever)
                             : t.compare == kLessEqual ? uint8_t(kAlways) : uint8_t(kGreaterEqual);
        return p;
    }

    // Port 1998 (renut_taa_marks_over): a draw that writes depth and has no stencil test of its own, while a count may be there (Beautiful Katamari draws one thing
    // between the faces of its shadow's volume and the quad that asks). The game's stencil under it stays, and the pixel gets the draw's number where it has room
    // for one. The same draw goes first without its colours and without writing its depth, and so finds the same pixels, as often as OverParts says:
    //   0: where the value is 128 or less, a mark or a count of 0: 0, which is as good to the game;
    //   1: (a number other than 0) where it is less than 128 now: the number.
    // Where a count is above 0 it stays: the pixel has no number, as under the faces themselves.
    static constexpr uint32_t kMostOvers = 16;  // (a scene; past them drawing the moving things once more is no dearer)
    static constexpr uint32_t OverParts(uint32_t number) { return number ? 2 : 1; }
    static Deko3DStencilTest Over(uint32_t part, uint8_t number, bool depthTest) {
        Deko3DStencilTest t;
        t.compare = part ? 3 : 7;  // equal; greater or equal (the reference to the value)
        t.pass = part ? 3 : 2;     // the reference; zero
        t.reference = part ? number : kBase;
        t.readMask = part ? kBase : 0xFF;
        t.depthTest = depthTest;
        return t;
    }

    // 'triangles': no fewer than the draw's.
    bool Takes(const Plan &p, uint32_t triangles) const {
        return state != kNone && p.kind != Plan::kNo && (p.kind != Plan::kUp || ups + uint64_t(triangles) <= kMostUps);
    }
    void Drawn(const Plan &p, uint32_t triangles, bool everywhere, bool said = false) {
        made = made << 4 | (p.kind == Plan::kUp ? 1u : p.kind == Plan::kDown ? 2u : !p.wipes ? 6u : everywhere ? 3u : said ? 5u : 4u);
        if (p.kind == Plan::kUp) {
            state = kCounts;
            ups = uint8_t(ups + triangles);
        } else if (p.wipes && everywhere) {
            state = kNoCounts;
            ups = 0;
        }
    }

    // What the renderer says before a draw that tests the stencil: how many triangles it has at most, and whether it writes every pixel.
    static constexpr uint32_t kSaid = 1u << 31, kEverywhere = 1u << 30, kTriangles = 0xFFFFu;
    static constexpr uint32_t Say(uint32_t triangles, bool everywhere) {
        return kSaid | (everywhere ? kEverywhere : 0u) | (triangles < kTriangles ? triangles : kTriangles);
    }
};

struct Deko3DDepthMarks {
    // What a pipeline does to the marks.
    enum Kind : uint8_t {
        kNone,    // nothing: it writes no depth, or has a stencil test of its own
        kWrites,  // it writes depth: its pixels get the draw's number, 0 of what has none
        kEquals,  // it draws over a depth that is there, only where that is its own (a pass behind one that wrote depth alone): a number other than 0
    };
    static constexpr Kind KindOf(bool test, bool write, bool equal, bool stencil, bool blends) {
        return stencil || !test ? kNone : write ? kWrites : equal && !blends ? kEquals : kNone;
    }

    // A list's mark: 0: none are made; else the number of the draws from here on, and one.
    static constexpr uint32_t kOff = 0;
    static constexpr uint32_t kMost = 255;  // (the stencil's eight bits)
    static constexpr uint32_t kAlone = 1u << 30;  // port 1998: said with a draw's number: it may not be made more than once (a query counts it)
    static constexpr bool Marks(Kind kind, uint32_t mark) { return kind == kWrites ? mark != kOff : kind == kEquals && mark > 1; }
    // What a list notes as its stencil values (Deko3DCommandList::boundGroups[6]) while they are a mark's: no pipeline's number.
    static constexpr uint32_t Values(uint32_t mark) { return 0xFF000000u + mark; }

    // Port 1995 (Deko3DOptions::marksFromFirst): where the image's stencil is known to be 0 all over when its marks begin (port 1978 made it so), a draw of
    // nothing that moves writes no 0 until a number was given: 0 is there. Its pipeline's own state is bound, as without marks. (2 and 3, to time the
    // parts: never such a 0, so that numbers show through what is drawn over them; and every draw with its test but no write, so that there are none.)
    // (4: no draw of depth has the test; 5: nor is a draw that counts made twice.)
    enum From : uint8_t { kFromBegin, kFromFirst, kNumbersAlone, kNoWrites, kNoTests, kNoSeconds };
    uint8_t from = kFromBegin;
    bool numbered = false;  // a draw had a number since Begin
    bool Needless(uint32_t mark, bool zeros) const {
        return (mark == 1 && zeros && ((from == kFromFirst && !numbered) || from == kNumbersAlone)) || from >= kNoTests;
    }

    // The image whose draws are marked: one at a time, by the number of the pass, which the image keeps. Of the thread that plays the lists.
    uint32_t pass = 0;
    bool kept = false;
    uint64_t why = 0;  // Deko3DMarksLoss: of the pass begun last
    // 'loss' 0: a clear of the image's whole stencil is held and nothing has seen its stencil. The number for the image, 0: it gets none.
    uint32_t Begin(uint64_t loss) {
        if (!++pass)
            ++pass;
        kept = !loss;
        why = loss;
        numbered = false;
        return kept ? pass : 0;
    }
    bool On(uint32_t of) const { return kept && of == pass; }
    // The image's stencil is the game's again.
    void Lost(uint32_t of, uint64_t loss) {
        if (!On(of))
            return;
        kept = false;
        why = loss;
    }
    // Whether every pixel written since Begin has its number.
    bool End() {
        const bool was = kept;
        kept = false;
        return was;
    }
};

}  // namespace plume
