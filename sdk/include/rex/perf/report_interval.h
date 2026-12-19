/**
 * renut-ultimate, port 792 (pgr3-nx's finding, 2026-12-15): the time a profile report's figures cover.
 *
 * The Switch profiler (sdk/src/ui/switch_perf.cpp) reads the threads' tick counts and its counters inside Report(), and
 * its loop timed the next report from the END of the last one. The threads' ticks run from one read to the next; the
 * interval left out the report's own time (about a second with a parked eight-car grid in PGR3, over ten seconds in a
 * race on a starved system core). So each thread's "% of a core", "CPU total" and "game fps" read high, by an amount that
 * changed with the load: PGR3's race showed 52.9 "fps" against a real 20. A thread's ms a frame was right (both sides
 * off by the same factor), and so were tools/console_scenes.py's CPU seconds (share times the printed seconds).
 *
 * Take() gives the ticks since the last read when `exact` (the key switch_profile_exact_interval, default on), else
 * the caller's figure as before. A clock that did not move forward, or a first read, keeps the caller's figure.
 */
#pragma once

#include <cstdint>

namespace rex::perf {

struct ReportInterval {
  uint64_t measured_at = 0;  // the tick of the last read; 0: none yet

  uint64_t Take(uint64_t given, uint64_t now, bool exact) {
    uint64_t r = given;
    if (exact && measured_at != 0 && now > measured_at) r = now - measured_at;
    measured_at = now;
    return r ? r : 1;  // never a division by zero
  }
};

}  // namespace rex::perf
