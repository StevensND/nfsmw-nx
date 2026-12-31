// Which queued shader compile the uam thread takes next, and how long it rests when none may start (plume_deko3d.cpp's
// compileWorker). No deko3d here: tools/tests/compile_order_test.cpp runs it on the PC.
//
// Port 1132 (BAO-NX, 2026-12-26; its console run: 100 pipelines drew with their slow generic stand-ins for a minute after
// entering an area). A queue holds, front to back, the compiles a thread waits for, the cache reads, the compiles for
// pipelines a draw uses the stand-in of, and the prebuild's. Before: the urgent ones (Deko3DSetUrgentVariants: a thread that
// does not draw waits) always went first, each added to the rest (Deko3DOptions::backgroundCompileShare) the queued ones
// wait out, so as long as urgent ones came the draws' own never started. With 'turns' the two kinds take turns, apart by a
// short rest only, and the prebuild's wait out the whole one as before.
#pragma once

#include <cstddef>
#include <cstdint>

namespace plume {
    struct Deko3DCompilePick {
        static constexpr size_t None = ~size_t(0);
        size_t index = None;    // of the queue; None: nothing may start yet
        uint64_t restNs = 0;    // None: look again after this long (or when a job comes)
        bool draws = false;     // 'turns': a draw's compile was taken, so the next turn is an urgent one's (else the draws')
        bool tookTurn = false;  // 'draws' says something
    };

    // Jobs: an indexable container of pointers to { bool async, cached, drawWaits, urgent, background, raw, rawRests }.
    // restUntilNs: the background share's rest; drawsRestUntilNs: the short one between two turns; drawsTurn: whose turn.
    template <typename Jobs>
    Deko3DCompilePick Deko3DPickCompile(const Jobs &queue, bool turns, bool hurry, bool drawsTurn, uint64_t restUntilNs,
                                        uint64_t drawsRestUntilNs, uint64_t nowNs) {
        Deko3DCompilePick pick;
        const size_t count = queue.size();
        if (count == 0)
            return pick;
        // At once, whatever rest is due: a cache read (milliseconds), a compile a drawing thread waits for, any waited-for
        // one while a drawing thread waits for the prebuild (hurry); without turns the urgent ones too.
        // Port 1119: a raw one (LSFG's chain) unless it rests: no draw waits for it, so 'hurry' is not for it.
        for (size_t i = 0; i < count; ++i) {
            const auto &job = *queue[i];
            if (job.raw ? !job.rawRests : job.async ? job.cached : (job.drawWaits || hurry || (job.urgent && !turns))) {
                pick.index = i;
                return pick;
            }
        }
        if (turns) {
            size_t urgent = Deko3DCompilePick::None, draws = Deko3DCompilePick::None;
            for (size_t i = 0; i < count; ++i) {
                const auto &job = *queue[i];
                if (!job.async && job.urgent && urgent == Deko3DCompilePick::None)
                    urgent = i;
                if (job.async && !job.background && draws == Deko3DCompilePick::None)
                    draws = i;
            }
            if (urgent != Deko3DCompilePick::None || draws != Deko3DCompilePick::None) {
                if (nowNs < drawsRestUntilNs) {
                    pick.restNs = drawsRestUntilNs - nowNs;
                    return pick;
                }
                pick.draws = draws != Deko3DCompilePick::None && (drawsTurn || urgent == Deko3DCompilePick::None);
                pick.index = pick.draws ? draws : urgent;
                pick.tookTurn = true;
                return pick;
            }
        }
        if (nowNs < restUntilNs)
            pick.restNs = restUntilNs - nowNs;
        else
            pick.index = 0;
        return pick;
    }

    // The short rest after a compile of 'ns': a quarter of it, a second at most (a fifth of the core's time left to the
    // threads beside it).
    constexpr uint64_t Deko3DDrawsRestNs(uint64_t ns) { return ns / 4 < 1000000000ull ? ns / 4 : 1000000000ull; }
}
