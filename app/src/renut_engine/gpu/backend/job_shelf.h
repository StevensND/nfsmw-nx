// Port 1659 (host code round 2, 2026-12-27): jobs made on one thread and done on another, used again with the room their lists have.
// A kick's vertex conversions (render/draw.cpp, Pgr3FillJob) were a job made anew: four blocks of memory from the heap on the render thread, given
// back on the cleaner's, at every kick that has any. Take is for one thread alone; Give for whichever thread is done with the job, which must not
// look at it afterwards. With all kPlaces out (the other thread is far behind) a job is made for the one use. No game types here:
// tools/tests/job_shelf_test.py runs it on its own.
#pragma once

#include <array>
#include <atomic>
#include <cstddef>

namespace renut::gpu {

template <typename Job, size_t kPlaces>  // Job::Clear(): as new, but for the room its lists keep
class JobShelf {
public:
  struct Place : Job {
    std::atomic<bool> out{false};
    bool kept = false;  // on the shelf (false: made for one use)
  };

  Place *Take() {
    for (Place &p : places_)
      if (!p.out.load(std::memory_order_acquire)) {  // (what who gave it back did to it is seen)
        p.out.store(true, std::memory_order_relaxed);
        p.kept = true;
        return &p;
      }
    return new Place;
  }
  static void Give(Place *job) {
    if (!job->kept) [[unlikely]] {
      delete job;
      return;
    }
    job->Clear();
    job->out.store(false, std::memory_order_release);
  }

private:
  std::array<Place, kPlaces> places_{};
};

}  // namespace renut::gpu
