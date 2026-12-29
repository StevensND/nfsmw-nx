// Port 1013 (tw2de_nx 37aaa4f72, from mf2_nx, 2026-12-26): the file system's own lock.
//
// The virtual file system, its devices and their entry trees took the global critical region (rex/thread/mutex.h: "no IO!").
// Resolving a path can read the SD card with the lock held (an entry not in memory yet: a stat, then a listing of its whole
// folder; a create, a delete), and every thread that takes the region then stopped behind that read: kernel waits, events,
// handles, notifications. mf2_nx's audio thread stopped for 30-80 ms at each such load and the sound ran dry.
//
// The order is: the global critical region first, this lock second. Nothing in sdk/src/filesystem takes the global region
// (checked by tools/tests/fs_own_lock_test.py), so the two never nest the other way round. No guest thread is ever paused
// by the kernel "under the region" (XThread::Suspend does not take it), so no invariant is lost with it.
#pragma once

#include <mutex>

namespace rex::filesystem {

class fs_critical_region {
 public:
  // The one lock of the whole file system: its own, or with filesystem_own_lock off the global critical region's.
  // Chosen once, at the first use (entry.cpp).
  static std::recursive_mutex& mutex();

  std::unique_lock<std::recursive_mutex> Acquire() { return std::unique_lock<std::recursive_mutex>(mutex()); }
};

}  // namespace rex::filesystem
