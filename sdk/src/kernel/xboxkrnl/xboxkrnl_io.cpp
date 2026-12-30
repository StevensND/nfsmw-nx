/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2022 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

// Disable warnings about unused parameters for kernel functions
#pragma GCC diagnostic ignored "-Wunused-parameter"

#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <condition_variable>  // pgr3-nx (2026-12-02): the async reads
#include <deque>
#include <span>
#include <memory>
#include <thread>

#include <rex/cvar.h>
#include <rex/latched_switch.h>  // port 1178
#include <rex/filesystem/device.h>
#include <rex/filesystem/devices/host_path_device.h>
#include <rex/filesystem/devices/host_path_file.h>
#include <rex/filesystem/guest_path_rules.h>  // port 566
#include <rex/filesystem/repeat_log.h>  // port 804
#include <rex/filesystem/utility_device_rules.h>  // port 897
#include <rex/runtime.h>  // port 897: StfsCreateDevice (user_data_root)
#include <filesystem>  // port 897
#include <system_error>  // port 897
#include <rex/kernel/xboxkrnl/io_hooks.h>
#include <rex/kernel/xboxkrnl/iosb_store.h>  // port 1012
#include <rex/kernel/xboxkrnl/private.h>
#include <rex/logging.h>
#include <rex/memory.h>
#include <rex/hook.h>
#include <rex/types.h>

#if REX_PLATFORM_SWITCH
extern "C" void RexBootMark(const char* stage);  // prototype-nx: ui/windowed_app_main_switch.cpp (boot.txt)
#endif
#include <rex/system/info/file.h>
#include <rex/system/kernel_state.h>
#include <rex/system/thread_state.h>  // pgr3-nx (2026-12-02): pgr3_io_async_trace's guest stack
#include <rex/system/util/string_utils.h>
#include <rex/thread.h>
#include <rex/system/wait_registry.h>
#include <rex/system/wait_trace.h>  // port 1315
#include <rex/system/xevent.h>
#include <rex/system/xfile.h>
#include <rex/system/xiocompletion.h>
#include <rex/system/xsymboliclink.h>
#include <rex/system/xthread.h>
#include <rex/system/xtypes.h>
#include <rex/thread/mutex.h>

#include <cctype>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

/*
 * I/O measurement.
 *
 * The log only showed failures (they are WARN); everything else (how many opens there are, how long
 * each one takes, how much is read) went to TRACE and did not show. And that is where the time was:
 * failing opens cost 32 ms each. So every open and every read is timed, the ones over the limit are
 * reported, and a summary is written every few seconds.
 *
 * A monotonic clock read per call is a few nanoseconds next to a trip to the SD. It is on.
 */
REXCVAR_DEFINE_INT32(masseffect_io_warning_ms, 8, "Filesystem",
                     "Logs a warning for every open or read that takes more than this many ms (0 = never).");
REXCVAR_DEFINE_INT32(masseffect_io_us_per_kb, 0, "Filesystem",
                     "Diagnostic (Mac): every NtReadFile sleeps this many microseconds per KiB read after the read, to "
                     "emulate the Switch SD card (~100 = 13 ms per 128 KiB); 0 = off.");
// Port 897 (upstream rexglue-sdk 3dcc18b, NCAAFootball14Recomp, via ncaa14-nx, 2026-12-07).
REXCVAR_DEFINE_BOOL(stfs_create_device_utility, true, "Kernel",
                    "StfsCreateDevice mounts the console's utility (cache) partition as \\Device\\cache<N>, a folder "
                    "cache/cache<N> in the user data root (scratch space, not a content package), so a title that "
                    "creates it and links cache: to it finds a device. false: the call only reports success, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1952 (svr2007-nx 1.1.0, seaman-271, 2026-12-27): rex/filesystem/utility_device_rules.h.
REXCVAR_DEFINE_BOOL(stfs_utility_leftovers_remove, true, "Kernel",
                    "With stfs_create_device_utility = false: what an earlier run left in the utility partition's folders (cache/cache<N> in "
                    "the user data root, scratch space nobody reads any more) is deleted, so it does not take the card's room for good")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 898 (ncaa14-nx, 2026-12-09, the white helmet shells): XFile::Read told the file's completion ports and signalled
// the file before NtReadFile wrote the I/O status block (and set the event), so a waiter could wake to the status block
// as the game left it (STATUS_PENDING written before an overlapped read). NT writes the status block first.
REXCVAR_DEFINE_BOOL(ncaa14_io_complete_after_iosb, true, "Kernel",
                    "NtReadFile tells the file's completion ports and signals the file after it has written the I/O "
                    "status block and set the event, as NT does. false: inside the read, before the status block, as "
                    "before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1012 (tw2de_nx 3e6437219, 2026-12-26): the reads and writes that complete in the call stored the status before the
// byte count, with nothing to order the two. A game that polls the status block from another thread (or put PENDING in
// it itself) could read SUCCESS with the count of the read before. rex/kernel/xboxkrnl/iosb_store.h; the background
// reader (pgr3_io_async_min_kb) did it in this order already.
REXCVAR_DEFINE_BOOL(kernel_iosb_status_last, true, "Kernel",
                    "NtReadFile, NtReadFileScatter and NtWriteFile store the byte count in the I/O status block before "
                    "the status, with a release fence between, so a guest thread that polls the status on another core "
                    "then reads the right count. false: the status first, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(masseffect_io_summary_s, 15, "Filesystem",
                     "How many seconds between [io] summaries (0 = never).");
// Port 566 (fnv-nx, CypherNoodle/FNV-NX at e9e53ce): see NtCreateFile_entry and rex/filesystem/guest_path_rules.h.
REXCVAR_DEFINE_BOOL(kernel_io_completion_timeout_64, true, "Kernel",
                    "Port 579 (upstream ReXGlue v0.13.0): NtRemoveIoCompletion keeps all 64 bits of its timeout (a "
                    "relative timeout is negative). false: the low 32 bits, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(io_disc_root_open_as_volume, true, "Kernel",
                    "Port 566 (fnv-nx): \"d:\\\" opened with FILE_NON_DIRECTORY_FILE opens the disc's volume, as on "
                    "the console (Fallout: New Vegas's disc check). false: refused as a directory (as before)");
// deadpool-nx (v1.0.1, 25a2e309): NtOpenFile is (handle, access, attributes, io status, ShareAccess, OpenOptions).
REXCVAR_DEFINE_BOOL(deadpool_ntopenfile_share_access, true, "Kernel",
                    "deadpool-nx: NtOpenFile reads its six arguments: the fifth is the share access, the sixth the open "
                    "options. false: the fifth taken as the open options and the sixth not read, as before (a "
                    "FILE_SHARE_READ of 1 then reads as FILE_DIRECTORY_FILE)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// pgr3-nx (2026-12-02): overlapped reads completed in the background (AsyncReadMain below).
REXCVAR_DEFINE_INT32(pgr3_io_async_min_kb, 0, "Filesystem",
                     "pgr3-nx: an overlapped NtReadFile (a file opened without FILE_SYNCHRONOUS_IO_*, no APC routine, "
                     "an explicit offset) of at least this many KB returns STATUS_PENDING and is read by a background "
                     "thread, which then writes the I/O status block and sets the event, as the Xbox 360's kernel "
                     "does. 0: every read completes before NtReadFile returns (as before)")
    .range(0, 1048576)  // port 500 (hardened): up to 1 GB
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(pgr3_io_async_trace, false, "Filesystem",
                    "pgr3-nx (diagnostic): logs the first 64 overlapped reads of 64 KB or more (the file, the event, "
                    "the status block, the thread and the guest callers)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DECLARE(bool, xam_task_handle_exact);  // port 725 (xam_task.cpp)

namespace rex::kernel::xboxkrnl {
using namespace rex::system;

// Port 549 (fnxf_xiii-2, 2026-11-10): told of every synchronous NtReadFile before it writes guest memory (the buffer and
// its length), when the renderer sets it (io_hooks.h SetBeforeReadHook; render/draw.cpp, renut_read_waits_exports: its
// memexports into that memory finish first). Null: nothing is called.
std::atomic<BeforeReadHook> g_read_pre_observer{nullptr};

namespace {

struct CountersIo {
  std::atomic<uint64_t> opens_ok{0};
  std::atomic<uint64_t> opens_failure{0};
  std::atomic<uint64_t> us_opens{0};
  std::atomic<uint64_t> us_opening_worst{0};
  std::atomic<uint64_t> reads{0};
  std::atomic<uint64_t> bytes_read{0};
  std::atomic<uint64_t> us_reads{0};
  std::atomic<uint64_t> us_read_worst{0};
};

CountersIo g_io;
std::atomic<uint32_t> g_io_warnings{0};
std::atomic<uint64_t> g_io_next_summary{0};

/*
 * Which part of what is read had already been read, and whether it is read sequentially.
 *
 * Logging only how many bytes and from which file, not from where, the most that could be checked
 * was whether the (file, size) pair repeated, and it did: 270.2 MB of the 364.1 MB of slow reads
 * were repeats, and a large streaming file repeated the same sizes every ~90 s, which is one pass over the
 * route. But "same size" is not "same place": the same size also comes from a sequential sweep
 * (the 31 consecutive 4.00 MB reads at startup are exactly that). Without the offset the two cannot
 * be told apart, and whether a block cache would remove reads depends on it.
 *
 * So the exact range is recorded. Two fixed-size tables, with no allocation or growth:
 *  - ranges already seen (8,192 slots of 8 bytes = 64 KB), to count rereads of the same place;
 *  - end of the last read of each file (64 slots), to count the reads that start exactly where the
 *    previous one ended, which is what tells whether the read-ahead window has anything to do.
 *
 * It costs a hash of the name and a lock per read. That is 1,290 reads in 435 s: nothing.
 */
struct RangesState {
  static constexpr size_t kSlots = 8192;  // power of two
  static constexpr size_t kFiles = 64;
  static constexpr size_t kPolls = 8;

  std::mutex mutex;
  uint64_t key[kSlots] = {};
  uint64_t file_ids[kFiles] = {};
  uint64_t end[kFiles] = {};
  // Totals for the whole session; the summary reports the difference from the previous snapshot.
  uint64_t rereads = 0, bytes_reread = 0;
  uint64_t distinct = 0, bytes_distinct = 0;
  uint64_t consecutive = 0, evictions = 0;
};
RangesState g_ranges;

inline uint64_t HashPath(const std::string_view s) {
  uint64_t h = 1469598103934665603ull;
  for (unsigned char c : s) {
    h ^= c;
    h *= 1099511628211ull;
  }
  return h;
}

// Records the range read. Returns true if that exact range had already been read before.
bool NoteRange(const std::string_view path, uint64_t displacement, uint32_t bytes) {
  if (!bytes) {
    return false;
  }
  const uint64_t hr = HashPath(path);
  uint64_t key = hr ^ (displacement * 0x9E3779B97F4A7C15ull) ^ (uint64_t(bytes) << 1);
  if (key == 0) {
    key = 1;  // 0 marks a free slot
  }

  std::lock_guard<std::mutex> lock(g_ranges.mutex);

  // Sequential read: it starts exactly where the previous read of this same file ended.
  const size_t fi = static_cast<size_t>(hr % RangesState::kFiles);
  if (g_ranges.file_ids[fi] == hr && g_ranges.end[fi] == displacement) {
    ++g_ranges.consecutive;
  }
  g_ranges.file_ids[fi] = hr;
  g_ranges.end[fi] = displacement + bytes;

  // Repeated range. Open addressing with a few probes: if it does not fit, a slot is overwritten
  // and that is counted.
  const size_t base = static_cast<size_t>((key >> 17) & (RangesState::kSlots - 1));
  for (size_t p = 0; p < RangesState::kPolls; ++p) {
    const size_t j = (base + p) & (RangesState::kSlots - 1);
    if (g_ranges.key[j] == key) {
      ++g_ranges.rereads;
      g_ranges.bytes_reread += bytes;
      return true;
    }
    if (g_ranges.key[j] == 0) {
      g_ranges.key[j] = key;
      ++g_ranges.distinct;
      g_ranges.bytes_distinct += bytes;
      return false;
    }
  }
  g_ranges.key[base] = key;
  ++g_ranges.distinct;
  g_ranges.bytes_distinct += bytes;
  ++g_ranges.evictions;  // if this grows, the table is too small and the figures fall short too
  return false;
}

// Snapshot of the previous summary, to report the interval and not the whole-session total.
struct SnapshotIo {
  uint64_t opens_ok = 0, opens_failure = 0, us_opens = 0;
  uint64_t reads = 0, bytes_read = 0, us_reads = 0;
  uint64_t misses_in_dry = 0, stats_in_sd = 0, swept_in_sd = 0;
  uint64_t hits = 0, filled = 0, direct = 0, bytes_ram = 0;
  uint64_t rereads = 0, bytes_reread = 0, distinct = 0, bytes_distinct = 0, consecutive = 0;

  // Port 1468 (host code round, 2026-12-27; idea 6660): the interval since `before`, field after field (all of them counters).
  SnapshotIo Since(const SnapshotIo& before) const {
    using Fields = std::array<uint64_t, sizeof(SnapshotIo) / sizeof(uint64_t)>;
    const Fields then = std::bit_cast<Fields>(before);
    Fields d = std::bit_cast<Fields>(*this);
    for (size_t i = 0; i < d.size(); ++i) d[i] -= then[i];
    return std::bit_cast<SnapshotIo>(d);
  }
};
SnapshotIo g_io_snapshot;
std::mutex g_io_snapshot_mutex;

inline uint64_t NowUs() {
  return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                                   std::chrono::steady_clock::now().time_since_epoch())
                                   .count());
}

inline void MaxAtomic(std::atomic<uint64_t>& target, uint64_t value) {
  uint64_t seen = target.load(std::memory_order_relaxed);
  while (value > seen &&
         !target.compare_exchange_weak(seen, value, std::memory_order_relaxed)) {
  }
}

std::string AsyncReadsSummary();  // pgr3-nx (2026-12-02): below, with the async reads

[[gnu::cold, gnu::noinline]] void WriteSummaryIo(int32_t period_s);

// A single thread writes the summary: whichever wins the exchange of the next deadline.
// Port 1468 (host code round, 2026-12-27; idea 6659): one copy of the test, and the summary itself out of its way.
[[gnu::noinline]] void MaybeSummaryIo(uint64_t now_us) {
  const int32_t period_s = REXCVAR_GET(masseffect_io_summary_s);
  if (period_s <= 0) {
    return;
  }
  uint64_t next = g_io_next_summary.load(std::memory_order_relaxed);
  const uint64_t step = static_cast<uint64_t>(period_s) * 1000000ull;
  if (next == 0) {
    // First call: only the timer is armed, nothing is written yet.
    g_io_next_summary.compare_exchange_strong(next, now_us + step,
                                                 std::memory_order_relaxed);
    return;
  }
  if (now_us < next) {
    return;
  }
  if (!g_io_next_summary.compare_exchange_strong(next, now_us + step,
                                                    std::memory_order_relaxed)) {
    return;
  }
  WriteSummaryIo(period_s);
}

void WriteSummaryIo(int32_t period_s) {
  const auto paths = rex::filesystem::ReadStatsPaths();
  const auto window = rex::filesystem::ReadStatsWindow();

  SnapshotIo now;
  now.opens_ok = g_io.opens_ok.load(std::memory_order_relaxed);
  now.opens_failure = g_io.opens_failure.load(std::memory_order_relaxed);
  now.us_opens = g_io.us_opens.load(std::memory_order_relaxed);
  now.reads = g_io.reads.load(std::memory_order_relaxed);
  now.bytes_read = g_io.bytes_read.load(std::memory_order_relaxed);
  now.us_reads = g_io.us_reads.load(std::memory_order_relaxed);
  now.misses_in_dry = paths.misses_in_dry;
  now.stats_in_sd = paths.stats_in_sd;
  now.swept_in_sd = paths.swept_in_sd;
  now.hits = window.hits;
  now.filled = window.filled;
  now.direct = window.direct;
  now.bytes_ram = window.bytes_ram;
  uint64_t evictions = 0;
  {
    std::lock_guard<std::mutex> lock(g_ranges.mutex);
    now.rereads = g_ranges.rereads;
    now.bytes_reread = g_ranges.bytes_reread;
    now.distinct = g_ranges.distinct;
    now.bytes_distinct = g_ranges.bytes_distinct;
    now.consecutive = g_ranges.consecutive;
    evictions = g_ranges.evictions;
  }

  SnapshotIo d;
  {
    std::lock_guard<std::mutex> lock(g_io_snapshot_mutex);
    d = now.Since(g_io_snapshot);
    g_io_snapshot = now;
  }

  const uint64_t worst_open = g_io.us_opening_worst.exchange(0, std::memory_order_relaxed);
  const uint64_t worst_read = g_io.us_read_worst.exchange(0, std::memory_order_relaxed);
  const uint64_t opens = d.opens_ok + d.opens_failure;

  REXKRNL_INFO(
      "[io] {} s: {} opens ({} failed) {:.1f} ms in total, worst {:.1f} ms, mean {:.2f} ms; "
      "{} reads {:.1f} MB in {:.1f} ms, worst {:.1f} ms",
      period_s, opens, d.opens_failure, d.us_opens / 1000.0, worst_open / 1000.0,
      opens ? (d.us_opens / 1000.0) / double(opens) : 0.0, d.reads,
      d.bytes_read / (1024.0 * 1024.0), d.us_reads / 1000.0, worst_read / 1000.0);
  REXKRNL_INFO(
      "[io] paths: {} resolved without touching the SD, {} stats, {} directory sweeps ({} entries "
      "in the tree); window: {} hits / {} fills / {} direct, {:.1f} MB from RAM, {} "
      "files with a window",
      d.misses_in_dry, d.stats_in_sd, d.swept_in_sd, paths.inputs_in_tree, d.hits,
      d.filled, d.direct, d.bytes_ram / (1024.0 * 1024.0), window.live_windows);
  // culdcept-nx (2026-11-20): since startup.
  const auto keep = rex::filesystem::ReadStatsKeepOpen();
  REXKRNL_INFO(
      "[io] keep-open: {} opens reused a parked handle, {} closes parked theirs, {} closed beyond the cap, {} parked "
      "now; {} size queries answered without a stat",
      keep.reused, keep.parked, keep.evicted, keep.live, keep.restats_skipped);

  /*
   * The line that tells whether a block cache is worth it and whether the window has anything to do.
   *  - "rereads"   = reads whose exact range (file+offset+size) had already been read before.
   *                  A cache would remove those bytes entirely; not the rest.
   *  - "sequential" = reads that start exactly where the previous one of the same file ended. If
   *                  this is high, read-ahead helps; if it is low, the game jumps around and the
   *                  window only gets in the way.
   *  - "evictions" = times the range table ran out of room. If it grows, the figures fall short.
   */
  const uint64_t reads_span = d.rereads + d.distinct;
  REXKRNL_INFO(
      "[io] ranges: {} rereads of {} ({:.0f} %), {:.1f} MB already read before out of {:.1f} MB ({:.0f} %); {} "
      "sequential ({:.0f} %); {} evictions",
      d.rereads, reads_span,
      reads_span ? 100.0 * double(d.rereads) / double(reads_span) : 0.0,
      d.bytes_reread / (1024.0 * 1024.0),
      (d.bytes_reread + d.bytes_distinct) / (1024.0 * 1024.0),
      (d.bytes_reread + d.bytes_distinct)
          ? 100.0 * double(d.bytes_reread) / double(d.bytes_reread + d.bytes_distinct)
          : 0.0,
      d.consecutive, reads_span ? 100.0 * double(d.consecutive) / double(reads_span) : 0.0,
      evictions);

  /*
   * The cache of large reads by exact range (masseffect_io_ranges_mb).
   *
   * It is accumulated since startup, not per interval: there are few events and what matters is
   * the session total. And it is always printed, whether it is on or not and whether there was
   * activity or not: there was already a counter that existed and was never printed, and without
   * the line there is no way to tell whether it works.
   *
   * How to read it:
   *  - "evictions" at 0 is what is expected. If it grows, the cap is too small and the LRU
   *    drops entries before reusing them, which is exactly how the block cache died.
   *  - "from the SD" against "from RAM" is the amplification. By exact range it must be 1:1 on
   *    the first lap and go down from there; if more SD were read than delivered, something is
   *    wrong (the block cache read 318 for 304 delivered, and that is why it was turned off).
   */
  const auto ranges = rex::filesystem::ReadStatsRanges();
  const uint64_t ranges_total = ranges.hits + ranges.failures;
  REXKRNL_INFO(
      "[io] range-cache: {} hits / {} misses ({:.0f} %), {:.1f} MB from RAM against {:.1f} MB "
      "from the SD; {} live entries ({:.1f} MB of {} cap), {} evictions; not cached: {} below the "
      "floor of {} KB, {} above the ceiling, {} from the load sweep ({:.1f} MB){}",
      ranges.hits, ranges.failures,
      ranges_total ? 100.0 * double(ranges.hits) / double(ranges_total) : 0.0,
      ranges.bytes_ram / (1024.0 * 1024.0), ranges.bytes_disk / (1024.0 * 1024.0), ranges.inputs,
      ranges.bytes_live / (1024.0 * 1024.0), ranges.cap_mb, ranges.cap_drops, ranges.low_floor,
      ranges.floor_kb, ranges.over_ceiling, ranges.sequential,
      ranges.sequential_bytes / (1024.0 * 1024.0), ranges.no_memory ? " [OFF: out of memory]" : "");
  if (const std::string async = AsyncReadsSummary(); !async.empty()) {
    REXKRNL_INFO("[io] {}", async);
  }
}

// Always measured: reading the monotonic clock on Horizon is a processor register read, not a system call.
[[gnu::noinline]] void NoteOpening(uint64_t us, bool ok, const std::string_view path) {
  if (ok) {
    g_io.opens_ok.fetch_add(1, std::memory_order_relaxed);
  } else {
    g_io.opens_failure.fetch_add(1, std::memory_order_relaxed);
  }
  g_io.us_opens.fetch_add(us, std::memory_order_relaxed);
  MaxAtomic(g_io.us_opening_worst, us);

  const int32_t warning_ms = REXCVAR_GET(masseffect_io_warning_ms);
  if (warning_ms > 0 && us >= static_cast<uint64_t>(warning_ms) * 1000ull &&
      g_io_warnings.fetch_add(1, std::memory_order_relaxed) < 300) {
    REXKRNL_WARN("[io] SLOW: open '{}' took {:.1f} ms ({})", path, us / 1000.0,
                 ok ? "opened" : "does not exist");
  }
}

[[gnu::noinline]] void NoteRead(uint64_t us, uint32_t bytes, const std::string_view path,  // (port 1468: once, for two callers)
                                uint64_t displacement) {
  g_io.reads.fetch_add(1, std::memory_order_relaxed);
  g_io.bytes_read.fetch_add(bytes, std::memory_order_relaxed);
  g_io.us_reads.fetch_add(us, std::memory_order_relaxed);
  MaxAtomic(g_io.us_read_worst, us);

  const bool reread = NoteRange(path, displacement, bytes);

  const int32_t warning_ms = REXCVAR_GET(masseffect_io_warning_ms);
  if (warning_ms > 0 && us >= static_cast<uint64_t>(warning_ms) * 1000ull &&
      g_io_warnings.fetch_add(1, std::memory_order_relaxed) < 300) {
    // The offset is included. Without it a sequential sweep cannot be told apart from a reread.
    REXKRNL_WARN("[io] SLOW: read {} bytes of '{}' at {} took {:.1f} ms{}", bytes, path,
                 displacement, us / 1000.0, reread ? " (REREAD)" : "");
  }
}

/*
 * pgr3-nx (2026-12-02, pgr3_io_async_min_kb): overlapped reads completed by a background thread.
 *
 * Every NtReadFile completes before it returns (the "true ||" in NtReadFile_entry). PGR3 streams its tracks from
 * NAME.stream2 on the Main XThread through XAPI's ReadFile with an OVERLAPPED (sub_823C1AD8: the OVERLAPPED's event,
 * no APC routine, its Internal set to STATUS_PENDING before the call), 0.5-5 MB a read, 30-90 ms each from the SD while
 * driving (con23): the game's logic thread stood still for each of them, the race's long frames. The Xbox 360's kernel
 * returns STATUS_PENDING for such a read and completes it later: the status block written, the event set, the file
 * object signalled and its completion ports told. This does that for a read the switch accepts: a file opened without
 * FILE_SYNCHRONOUS_IO_*, no APC routine (an APC queued from a host thread is not safe here, see
 * XThread::EnqueueApc), an explicit offset, and at least pgr3_io_async_min_kb KB. One thread reads them in issue order
 * (XFile::Read, the same call as the synchronous path; the file's lock as before). The event is reset when the read is
 * issued (NT's rule: a waiter must not see an earlier completion's signal). The bytes are the file's own: what changes
 * is when the game sees them, as on the console.
 */
/*
 * pgr3-nx (2026-12-03, the user's race restarts in London: Admiralty Arch pink and purple for a frame or two at the
 * countdown). The physical ranges the overlapped reads in flight write, so the renderer can wait for one before it
 * reads a texture there (WaitAsyncReadsOver, io_hooks.h). The game draws a building whose texture its stream is still
 * reading: on the Xbox 360 the GPU reaches the draw a frame later, the read long done; Renut's render thread reads the
 * texture as soon as it takes the draw, and took zeros (the log at the pink frame: "textures with an all-zero level:
 * 53 marked", 14 more than at the race's start; zero chroma is magenta through PGR3's colour encoding) until the read
 * marked the pages and the next check uploaded it again. Written only from the queueing thread and AsyncReadMain
 * (under g_pending_mutex), read without the lock by the renderer's check (a slot's id last).
 */
struct PendingRange {
  std::atomic<uint64_t> id{0};               // 0: free
  std::atomic<uint32_t> first{0}, end{0};    // physical bytes [first, end)
};
constexpr int kPendingRanges = 64;
PendingRange g_pending[kPendingRanges];
std::atomic<uint32_t> g_pending_count{0};
std::mutex g_pending_mutex;
std::condition_variable g_pending_cv;
uint64_t g_pending_next = 1;  // under g_pending_mutex
std::atomic<uint64_t> g_pending_waits{0}, g_pending_wait_us{0}, g_pending_wait_worst{0}, g_pending_untracked{0},
    g_pending_timeouts{0};

// A read's physical range taken into the table: its slot, or -1 (not physical memory, or no free slot: counted).
int RegisterPendingRange(rex::memory::Memory* memory, uint32_t buffer, uint32_t length) {
  rex::memory::BaseHeap* heap = memory ? memory->LookupHeap(buffer) : nullptr;
  if (!heap || !length || heap->heap_type() != rex::memory::HeapType::kGuestPhysical) return -1;
  const uint32_t first = static_cast<rex::memory::PhysicalHeap*>(heap)->GetPhysicalAddress(buffer);
  std::lock_guard lock(g_pending_mutex);
  for (int i = 0; i < kPendingRanges; ++i) {
    PendingRange& p = g_pending[i];
    if (p.id.load(std::memory_order_relaxed) == 0) {
      p.first.store(first, std::memory_order_relaxed);
      p.end.store(first + length, std::memory_order_relaxed);
      p.id.store(g_pending_next++, std::memory_order_release);
      g_pending_count.fetch_add(1, std::memory_order_release);
      return i;
    }
  }
  g_pending_untracked.fetch_add(1, std::memory_order_relaxed);
  return -1;
}

// After the read wrote its bytes and marked their pages (XFile::Read).
void ReleasePendingRange(int slot) {
  if (slot < 0) return;
  {
    std::lock_guard lock(g_pending_mutex);
    g_pending[slot].id.store(0, std::memory_order_release);
    g_pending_count.fetch_sub(1, std::memory_order_release);
  }
  g_pending_cv.notify_all();
}

bool PendingOver(uint32_t first, uint32_t end) {
  for (const PendingRange& p : g_pending) {
    if (p.id.load(std::memory_order_acquire) && p.first.load(std::memory_order_relaxed) < end &&
        first < p.end.load(std::memory_order_relaxed))
      return true;
  }
  return false;
}

struct AsyncRead {
  int pending_slot = -1;  // pgr3-nx (2026-12-03): its range in g_pending (RegisterPendingRange)
  object_ref<XFile> file;
  object_ref<XEvent> event;
  object_ref<XThread> thread;  // the issuing thread (its APC)
  rex::memory::Memory* memory = nullptr;
  uint32_t iosb = 0;  // the I/O status block's guest address (0: none)
  uint32_t buffer = 0;
  uint32_t length = 0;
  uint64_t offset = 0;
  uint32_t apc_routine = 0;  // 0: none
  uint32_t apc_context = 0;
  uint64_t issued_us = 0;
};

struct AsyncReads {
  std::mutex mutex;
  std::condition_variable wake;
  std::deque<AsyncRead> queue;
  // A host thread with a guest context of its own (XHostThread, as the XMA decoder's): XThread::EnqueueApc from it
  // takes the target's APC lock with this thread's context (NtQueueApcThread's path), and wakes the target's
  // alertable wait (QueueUserCallback).
  object_ref<XHostThread> thread;
  std::atomic<uint64_t> issued{0}, completed{0}, bytes{0}, us_waiting{0}, us_waiting_worst{0}, apcs{0};
};
// Port 1468 (host code round, 2026-12-27; idea 6661): never destroyed. Its thread runs until the process ends, so that a
// destructor at the exit could only take the queue and the condition variable from under it.
AsyncReads& Async() {
  static AsyncReads& a = *new AsyncReads;
  return a;
}

void AsyncReadMain() {
  AsyncReads& a = Async();
  for (;;) {
    AsyncRead r;
    {
      std::unique_lock lock(a.mutex);
      a.wake.wait(lock, [&] { return !a.queue.empty(); });
      r = std::move(a.queue.front());
      a.queue.pop_front();
    }
    uint32_t bytes_read = 0;
    const uint64_t t0 = NowUs();
    const X_STATUS result = r.file->Read(r.buffer, r.length, r.offset, &bytes_read, r.apc_context);
    ReleasePendingRange(r.pending_slot);  // pgr3-nx (2026-12-03): its bytes written, their pages marked
    const uint64_t t1 = NowUs();
    NoteRead(t1 - t0, bytes_read, r.file->path(), r.offset);
    MaybeSummaryIo(t1);
    if (r.iosb) {
      auto* iosb = r.memory->TranslateVirtual<X_IO_STATUS_BLOCK*>(r.iosb);
      iosb->information = bytes_read;
      std::atomic_thread_fence(std::memory_order_release);  // the bytes and the count before the status
      iosb->status = result;
    }
    std::atomic_thread_fence(std::memory_order_seq_cst);
    if (r.event) {
      r.event->Set(0, false);
    }
    // The APC as the synchronous path queues it (only with a context and a success; arg1 the status block).
    if (r.apc_routine && r.apc_context && result == X_STATUS_SUCCESS && r.thread) {
      r.thread->EnqueueApc(r.apc_routine, r.apc_context, r.iosb, 0);
      a.apcs.fetch_add(1, std::memory_order_relaxed);
    }
    a.completed.fetch_add(1, std::memory_order_relaxed);
    a.bytes.fetch_add(bytes_read, std::memory_order_relaxed);
    const uint64_t waited = t1 - r.issued_us;  // issue to completion
    a.us_waiting.fetch_add(waited, std::memory_order_relaxed);
    MaxAtomic(a.us_waiting_worst, waited);
  }
}

uint32_t AsyncReadMinBytes() {
  static const uint32_t min_bytes = uint32_t(std::max(0, REXCVAR_GET(pgr3_io_async_min_kb))) * 1024u;
  return min_bytes;
}
bool AsyncReadWanted(const XFile& file, bool has_thread, bool has_offset, uint32_t length) {
  const uint32_t min_bytes = AsyncReadMinBytes();
  return min_bytes && !file.is_synchronous() && has_thread && has_offset && length >= min_bytes;
}

void QueueAsyncRead(AsyncRead&& r) {
  AsyncReads& a = Async();
  {
    std::lock_guard lock(a.mutex);
    if (!a.thread) {
      a.thread = object_ref<XHostThread>(new XHostThread(REX_KERNEL_STATE(), 128 * 1024, 0, [] {
        AsyncReadMain();
        return 0;
      }));
      a.thread->set_name("rex io async");
      a.thread->Create();
      REXKRNL_INFO("[io] async reads (pgr3_io_async_min_kb {}): the reading thread started",
                   REXCVAR_GET(pgr3_io_async_min_kb));
    }
    a.queue.push_back(std::move(r));
  }
  a.issued.fetch_add(1, std::memory_order_relaxed);
  a.wake.notify_one();
}

// pgr3_io_async_trace: an overlapped read's caller, from the guest stack's back chain (each frame's first word is the
// caller's r1; the caller's return address is stored 8 bytes below it by the usual prologue).
void TraceOverlappedRead(const XFile& file, uint32_t event_handle, bool apc_requested, uint32_t apc_context,
                         uint32_t iosb, uint32_t length, uint64_t offset) {
  static std::atomic<uint32_t> logged{0};
  if (logged.fetch_add(1, std::memory_order_relaxed) >= 64) return;
  uint32_t chain[4] = {};
  if (auto* ctx = rex::runtime::current_ppc_context()) {
    auto* mem = REX_KERNEL_MEMORY();
    uint32_t sp = ctx->r1.u32;
    chain[0] = uint32_t(ctx->lr);  // the import's own return (into the caller of NtReadFile)
    for (uint32_t& ret : std::span(chain).subspan(1)) {
      if (!sp || !mem->LookupHeap(sp)) break;
      const uint32_t prev = *mem->TranslateVirtual<const rex::be<uint32_t>*>(sp);
      if (!prev || prev <= sp || !mem->LookupHeap(prev - 8)) break;
      ret = *mem->TranslateVirtual<const rex::be<uint32_t>*>(prev - 8);
      sp = prev;
    }
  }
  auto* thread = XThread::GetCurrentThread();
  REXKRNL_INFO("[io] overlapped read: {} bytes of '{}' at {}; event {:08X}, apc {}, apc context {:08X}, status block "
               "{:08X}; thread id {}; lr {:08X}, callers {:08X} {:08X} {:08X}",
               length, file.path(), offset, event_handle, apc_requested, apc_context, iosb,
               thread ? thread->thread_id() : 0u, chain[0], chain[1], chain[2], chain[3]);
}

// The async reads' line for the [io] summary (pgr3_io_async_min_kb).
std::string AsyncReadsSummary() {
  AsyncReads& a = Async();
  const uint64_t issued = a.issued.load(std::memory_order_relaxed);
  if (!issued) return {};
  const uint64_t done = a.completed.load(std::memory_order_relaxed);
  return fmt::format("async reads (pgr3_io_async_min_kb): {} issued, {} completed ({} APCs queued), {:.1f} MB; issue "
                     "to completion {:.1f} ms on average, worst {:.1f} ms; renderer reads that waited for one in "
                     "flight over their memory {} ({:.1f} ms in all, worst {:.1f} ms, {} gave up at the cap), reads not "
                     "tracked {}",
                     issued, done, a.apcs.load(std::memory_order_relaxed),
                     a.bytes.load(std::memory_order_relaxed) / (1024.0 * 1024.0),
                     done ? a.us_waiting.load(std::memory_order_relaxed) / 1000.0 / double(done) : 0.0,
                     a.us_waiting_worst.load(std::memory_order_relaxed) / 1000.0,
                     g_pending_waits.load(std::memory_order_relaxed),
                     g_pending_wait_us.load(std::memory_order_relaxed) / 1000.0,
                     g_pending_wait_worst.load(std::memory_order_relaxed) / 1000.0,
                     g_pending_timeouts.load(std::memory_order_relaxed),
                     g_pending_untracked.load(std::memory_order_relaxed));
}

}  // namespace

// nfsmw-nx (its SDK, rebase 2026-12-02): the last .wmv movie the game opens and the one it reads (the one playing).
// NFSMW's app opens it again through the VFS and decodes it with FFmpeg natively (app/src/nfsmw/nfsmw_video_*.cpp):
// the XDK's recompiled WMV decoder is not real time on the Switch.
namespace {
std::mutex g_nfsmw_wmv_mutex;
std::string g_nfsmw_last_wmv;
std::vector<std::pair<const rex::filesystem::Entry*, std::string>> g_nfsmw_open_wmvs;
std::string g_nfsmw_last_wmv_read;

void NfsmwNoteWmvOpen(const rex::filesystem::Entry* entry, const std::string& path) {
  std::lock_guard<std::mutex> lock(g_nfsmw_wmv_mutex);
  g_nfsmw_last_wmv = path;
  for (auto& [e, p] : g_nfsmw_open_wmvs) {
    if (e == entry) {
      p = path;
      return;
    }
  }
  if (g_nfsmw_open_wmvs.size() >= 64) {
    g_nfsmw_open_wmvs.erase(g_nfsmw_open_wmvs.begin());
  }
  g_nfsmw_open_wmvs.emplace_back(entry, path);
  REXLOG_INFO("[video] the game opens '{}'", path);
}

void NfsmwNoteWmvRead(const rex::filesystem::Entry* entry) {
  std::lock_guard<std::mutex> lock(g_nfsmw_wmv_mutex);
  for (const auto& [e, p] : g_nfsmw_open_wmvs) {
    if (e == entry) {
      if (p != g_nfsmw_last_wmv_read) {
        g_nfsmw_last_wmv_read = p;
        REXLOG_INFO("[video] the game reads '{}'", p);
      }
      return;
    }
  }
}
}  // namespace

std::string NfsmwUltimoWmvAbierto() {
  std::lock_guard<std::mutex> lock(g_nfsmw_wmv_mutex);
  return g_nfsmw_last_wmv;
}

std::string NfsmwUltimoWmvLeido() {
  std::lock_guard<std::mutex> lock(g_nfsmw_wmv_mutex);
  return g_nfsmw_last_wmv_read;
}

struct CreateOptions {
  // https://processhacker.sourceforge.io/doc/ntioapi_8h.html
  static const uint32_t FILE_DIRECTORY_FILE = 0x00000001;
  // Optimization - files access will be sequential, not random.
  static const uint32_t FILE_SEQUENTIAL_ONLY = 0x00000004;
  static const uint32_t FILE_SYNCHRONOUS_IO_ALERT = 0x00000010;
  static const uint32_t FILE_SYNCHRONOUS_IO_NONALERT = 0x00000020;
  static const uint32_t FILE_NON_DIRECTORY_FILE = 0x00000040;
  // Optimization - file access will be random, not sequential.
  static const uint32_t FILE_RANDOM_ACCESS = 0x00000800;
};

static bool IsValidPath(const std::string_view s, bool is_pattern) {
  // TODO(gibbed): validate path components individually
  bool got_asterisk = false;
  for (const auto& c : s) {
    if (c <= 31 || c >= 127) {
      return false;
    }
    if (got_asterisk) {
      // * must be followed by a . (*.)
      //
      // 4D530819 has a bug in its game code where it attempts to
      // FindFirstFile with filters of "Game:\\*_X3.rkv", "Game:\\m*_X3.rkv",
      // and "Game:\\w*_X3.rkv" and will infinite loop if the path filter is
      // allowed.
      if (c != '.') {
        return false;
      }
      got_asterisk = false;
    }
    switch (c) {
      case '"':
      // case '*':
      case '+':
      case ',':
      // case ':':
      // case ';':
      case '<':
      // case '=':
      case '>':
      // case '?':
      case '|': {
        return false;
      }
      case '*': {
        // Pattern-specific (for NtQueryDirectoryFile)
        if (!is_pattern) {
          return false;
        }
        got_asterisk = true;
        break;
      }
      case '?': {
        // Pattern-specific (for NtQueryDirectoryFile)
        if (!is_pattern) {
          return false;
        }
        break;
      }
      default: {
        break;
      }
    }
  }
  return true;
}

// gears-nx (2026-11-28): rex/kernel/xboxkrnl/io_hooks.h.
std::atomic<BeforeOpenHook> g_before_open{nullptr};
void SetBeforeOpenHook(BeforeOpenHook hook) { g_before_open.store(hook); }
void SetBeforeReadHook(BeforeReadHook hook) { g_read_pre_observer.store(hook, std::memory_order_release); }  // port 549

// pgr3-nx (2026-12-03): rex/kernel/xboxkrnl/io_hooks.h (the table above, g_pending).
uint64_t WaitAsyncReadsOver(uint32_t physical_first, uint32_t length, uint32_t max_ms) {
  if (g_pending_count.load(std::memory_order_acquire) == 0 || !length) return 0;
  const uint32_t end = physical_first + length;
  if (!PendingOver(physical_first, end)) return 0;
  const auto t0 = std::chrono::steady_clock::now();
  bool done;
  {
    std::unique_lock lock(g_pending_mutex);
    done = g_pending_cv.wait_for(lock, std::chrono::milliseconds(max_ms),
                                 [&] { return !PendingOver(physical_first, end); });
  }
  const uint64_t us = uint64_t(
      std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count());
  g_pending_waits.fetch_add(1, std::memory_order_relaxed);
  g_pending_wait_us.fetch_add(us, std::memory_order_relaxed);
  MaxAtomic(g_pending_wait_worst, us);
  if (!done) g_pending_timeouts.fetch_add(1, std::memory_order_relaxed);
  return std::max<uint64_t>(us, 1);  // tabletennis-nx (2026-12-29): never 0 after a wait (HashAgain asks)
}

u32 NtCreateFile_entry(mapped_u32 handle_out, u32 desired_access,
                       ppc_ptr_t<X_OBJECT_ATTRIBUTES> object_attrs,
                       ppc_ptr_t<X_IO_STATUS_BLOCK> io_status_block, mapped_u64 allocation_size_ptr,
                       u32 file_attributes, u32 share_access, u32 creation_disposition,
                       u32 create_options) {
  // note used. maybe later
  // uint64_t allocation_size = 0;  // is this correct???
  // if (allocation_size_ptr) {
  //  allocation_size = *allocation_size_ptr;
  //}

  if (!object_attrs) {
    // ..? Some games do this. This parameter is not optional.
    return X_STATUS_INVALID_PARAMETER;
  }
  assert_not_null(handle_out);

  auto object_name = REX_KERNEL_MEMORY()->TranslateVirtual<X_ANSI_STRING*>(object_attrs->name_ptr);

  rex::filesystem::Entry* root_entry = nullptr;

  // Compute path, possibly attrs relative.
  auto target_path = util::TranslateAnsiPath(REX_KERNEL_MEMORY(), object_name);
  REXKRNL_IMPORT_TRACE(
      "NtCreateFile", "path={} access={:#x} attrs={:#x} share={:#x} disp={:#x} options={:#x}",
      target_path, (uint32_t)desired_access, (uint32_t)file_attributes, (uint32_t)share_access,
      (uint32_t)creation_disposition, (uint32_t)create_options);

  // Enforce that the path is ASCII.
  if (!IsValidPath(target_path, false)) {
    return X_STATUS_OBJECT_NAME_INVALID;
  }
  if (const BeforeOpenHook hook = g_before_open.load(std::memory_order_relaxed)) hook(target_path);

  // Port 566 (fnv-nx; rex/filesystem/guest_path_rules.h): "d:\" opened as a file is the disc's volume, which the
  // console opens (Fallout: New Vegas checks its disc so, and showed its dirty-disc error when the root directory
  // refused FILE_NON_DIRECTORY_FILE). Only the disc's root, and only a path of its own (no root directory handle).
  if ((create_options & CreateOptions::FILE_NON_DIRECTORY_FILE) &&
      (object_attrs->root_directory == 0 || object_attrs->root_directory == 0xFFFFFFFD) &&
      rex::filesystem::IsDiscVolumeRoot(target_path)) {
    static std::atomic<int8_t> volume_on_slot{0};  // port 1178
    const bool volume_on =
        ::rex::LatchedFlag(volume_on_slot, [] { return bool(REXCVAR_GET(io_disc_root_open_as_volume)); });
    if (volume_on) {
      static std::atomic<uint32_t> told{0};
      if (told.fetch_add(1, std::memory_order_relaxed) < 4)
        REXKRNL_INFO("NtCreateFile: '{}' opened as the disc's volume (io_disc_root_open_as_volume)", target_path);
      create_options = uint32_t(create_options) & ~CreateOptions::FILE_NON_DIRECTORY_FILE;
    }
  }

  if (object_attrs->root_directory != 0xFFFFFFFD &&  // ObDosDevices
      object_attrs->root_directory != 0) {
    auto root_file = REX_KERNEL_OBJECTS()->LookupObject<XFile>(object_attrs->root_directory);
    // Port 748: the two asserts are nothing in a release build, where a handle of no file was read through null.
    if (!root_file || root_file->type() != XObject::Type::File) {
      REXKRNL_IMPORT_FAIL("NtCreateFile", "path='{}': the folder handle {:#x} it is relative to is no open file",
                          target_path, uint32_t(object_attrs->root_directory));
      return X_STATUS_INVALID_HANDLE;
    }

    root_entry = root_file->entry();
  }

  // Attempt open (or create).
  rex::filesystem::File* vfs_file;
  rex::filesystem::FileAction file_action{};  // port 396 (Fable 2 NX): set on every path the log reads it
  const uint64_t io_us_start = NowUs();
  X_STATUS result = REX_KERNEL_FS()->OpenFile(
      root_entry, target_path, rex::filesystem::FileDisposition((uint32_t)creation_disposition),
      desired_access, (create_options & CreateOptions::FILE_DIRECTORY_FILE) != 0,
      (create_options & CreateOptions::FILE_NON_DIRECTORY_FILE) != 0, &vfs_file, &file_action);
  const uint64_t io_us_end = NowUs();
  NoteOpening(io_us_end - io_us_start, XSUCCEEDED(result), target_path);
  MaybeSummaryIo(io_us_end);
  object_ref<XFile> file = nullptr;

  X_HANDLE handle = X_INVALID_HANDLE_VALUE;
  if (XSUCCEEDED(result)) {
    // If true, desired_access SYNCHRONIZE flag must be set.
    bool synchronous = (create_options & CreateOptions::FILE_SYNCHRONOUS_IO_ALERT) ||
                       (create_options & CreateOptions::FILE_SYNCHRONOUS_IO_NONALERT);
    file = object_ref<XFile>(new XFile(REX_KERNEL_STATE(), vfs_file, synchronous));

    // Handle ref is incremented, so return that.
    handle = file->handle();

    // nfsmw-nx (its SDK): note the .wmv movies (NfsmwUltimoWmvAbierto).
    if (target_path.size() > 4) {
      std::string extension(target_path.substr(target_path.size() - 4));
      for (char& c : extension) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      }
      if (extension == ".wmv") {
        NfsmwNoteWmvOpen(vfs_file->entry(), std::string(target_path));
      }
    }
  }

  if (io_status_block) {
    io_status_block->status = result;
    io_status_block->information = (uint32_t)file_action;
  }

  *handle_out = handle;
#if REX_PLATFORM_SWITCH
  // prototype-nx (2026-11-28, the console's black screen): the first 40 opens and their status in boot.txt
  // (ui/windowed_app_main_switch.cpp RexBootMark), readable when the log is not.
  {
    static std::atomic<int> marked{0};
    if (marked.fetch_add(1, std::memory_order_relaxed) < 40) {
      const std::string line = fmt::format("open '{}' -> {:#x}", target_path, uint32_t(result));
      RexBootMark(line.c_str());
    }
  }
#endif
  if (XFAILED(result)) {
    // Port 396 (Fable 2 NX, 2026-11-24): what was asked, and whether the folder resolved (action 3: not there).
    // Port 748 (Project G.E.C.K.): and the folder handle the path is relative to, if any.
    // Port 804 (tekken6-nx): a path failing again and again at its 1st, 2nd, 4th... failure only (vfs_log_throttle).
    if (rex::filesystem::RepeatedFailureLogged(target_path))
      REXKRNL_IMPORT_FAIL("NtCreateFile",
                          "path='{}' -> {:#x} (access {:#x}, disposition {}, options {:#x}, action {}, relative to {})",
                          target_path, result, (uint32_t)desired_access, (uint32_t)creation_disposition,
                          (uint32_t)create_options, (uint32_t)file_action,
                          root_entry ? root_entry->path() : std::string("no folder"));
  } else {
    REXKRNL_IMPORT_RESULT("NtCreateFile", "{:#x} handle={:#x}", result, handle);
  }
  return result;
}

u32 NtOpenFile_entry(mapped_u32 handle_out, u32 desired_access,
                     ppc_ptr_t<X_OBJECT_ATTRIBUTES> object_attributes,
                     ppc_ptr_t<X_IO_STATUS_BLOCK> io_status_block, u32 share_access,
                     u32 open_options) {
  static std::atomic<int8_t> six_args_slot{0};  // port 1178
  const bool six_args =
      ::rex::LatchedFlag(six_args_slot, [] { return bool(REXCVAR_GET(deadpool_ntopenfile_share_access)); });
  if (!six_args) {
    // The reading before deadpool-nx's fix: the fifth argument (the game's ShareAccess) as the open options.
    return NtCreateFile_entry(handle_out, desired_access, object_attributes, io_status_block, nullptr,
                              0, 0, static_cast<uint32_t>(rex::filesystem::FileDisposition::kOpen),
                              share_access);
  }
  return NtCreateFile_entry(handle_out, desired_access, object_attributes, io_status_block, nullptr,
                            0, share_access,
                            static_cast<uint32_t>(rex::filesystem::FileDisposition::kOpen),
                            open_options);
}

// Port 1012: the status block on the host, or null, and the order it is written in (kernel_iosb_status_last).
static X_IO_STATUS_BLOCK* IosbHost(const ppc_ptr_t<X_IO_STATUS_BLOCK>& iosb) {
  return iosb ? iosb.host_address() : nullptr;
}
static bool IosbStatusLast() {
  static std::atomic<int8_t> last_slot{0};
  return ::rex::LatchedFlag(last_slot, [] { return bool(REXCVAR_GET(kernel_iosb_status_last)); });
}

// Port 1468 (host code round, 2026-12-27; idea 6658): an overlapped read's trace and its hand-over to the async reader
// (pgr3-nx, both off by default), out of NtReadFile. Whether the read was handed over.
[[gnu::cold, gnu::noinline]] static bool OverlappedReadLong(const object_ref<XFile>& file, const object_ref<XEvent>& ev,
                                                            uint32_t event_handle, uint32_t apc_routine, uint32_t apc_context,
                                                            const ppc_ptr_t<X_IO_STATUS_BLOCK>& io_status_block,
                                                            uint32_t buffer, uint32_t buffer_length, const uint64_t* byte_offset,
                                                            bool trace) {
  if (trace && buffer_length >= 64 * 1024) {
    TraceOverlappedRead(*file, event_handle, apc_routine != 0, apc_context, io_status_block.guest_address(), buffer_length,
                        byte_offset ? *byte_offset : ~0ull);
  }
  XThread* const issuer = XThread::GetCurrentThread();
  if (!AsyncReadWanted(*file, issuer != nullptr, byte_offset != nullptr, buffer_length)) return false;
  if (ev) {
    ev->Reset();  // NT: the event is cleared when the read is issued
  }
  if (io_status_block) {
    io_status_block->status = X_STATUS_PENDING;
    io_status_block->information = 0;
  }
  AsyncRead r;
  r.file = file;
  r.event = ev;
  r.thread = retain_object(issuer);
  r.apc_routine = apc_routine;
  r.memory = REX_KERNEL_MEMORY();
  r.iosb = io_status_block.guest_address();
  r.buffer = buffer;
  r.length = buffer_length;
  r.offset = *byte_offset;
  r.apc_context = apc_context;
  r.issued_us = NowUs();
  r.pending_slot = RegisterPendingRange(r.memory, r.buffer, r.length);  // pgr3-nx (2026-12-03)
  QueueAsyncRead(std::move(r));
  REXKRNL_IMPORT_RESULT("NtReadFile", "{:#x} (queued for the async reader)", X_STATUS_PENDING);
  return true;
}

#if REX_PLATFORM_SWITCH
extern "C" bool RexSwitchReaderGivesPriorityBack(void);  // port 1313: core/threading_switch.cpp
#endif

u32 NtReadFile_entry(u32 file_handle, u32 event_handle, mapped_void apc_routine_ptr,
                     mapped_void apc_context, ppc_ptr_t<X_IO_STATUS_BLOCK> io_status_block,
                     mapped_void buffer, u32 buffer_length, mapped_u64 byte_offset_ptr) {
  uint64_t byte_offset = byte_offset_ptr ? static_cast<uint64_t>(*byte_offset_ptr) : 0;
  const bool apc_requested = (static_cast<uint32_t>(apc_routine_ptr) & ~1u) != 0;
  // blur-nx (2026-11-14, rex/system/wait_registry.h): the stall watchdog's quiet trigger counts the reads.
  rex::system::waitreg::NoteFileRead(buffer_length);
#if REX_PLATFORM_SWITCH
  if (RexSwitchReaderGivesPriorityBack())  // port 1313
    REXKRNL_INFO("[threads] a thread raised by switch_thread_priorities reads files: back to 0x3B "
                 "(switch_thread_priorities_until_read)");
#endif
  REXKRNL_IMPORT_TRACE(
      "NtReadFile",
      "handle={:#x} event={:#x} apc={:#x} apc_ctx={:#x} iosb={:#x} buf={:#x} len={:#x} offset={}",
      (uint32_t)file_handle, (uint32_t)event_handle, apc_routine_ptr.guest_address(),
      apc_context.guest_address(), io_status_block.guest_address(), buffer.guest_address(),
      (uint32_t)buffer_length, byte_offset_ptr ? (int64_t)byte_offset : -1);
  X_STATUS result = X_STATUS_SUCCESS;
  bool apc_queued = false;

  // nfsmw-nx (its SDK): the last .wmv movie read (NfsmwUltimoWmvLeido).
  if (auto read_file = REX_KERNEL_OBJECTS()->LookupObject<XFile>(file_handle)) {
    NfsmwNoteWmvRead(read_file->entry());
  }

  bool signal_event = false;
  // port 898
  static std::atomic<int8_t> complete_after_iosb_slot{0};  // port 1178
  const bool complete_after_iosb =
      ::rex::LatchedFlag(complete_after_iosb_slot, [] { return bool(REXCVAR_GET(ncaa14_io_complete_after_iosb)); });
  X_STATUS read_status = X_STATUS_SUCCESS;
  uint32_t read_bytes = 0;
  auto ev = REX_KERNEL_OBJECTS()->LookupObject<XEvent>(event_handle);
  if (event_handle && !ev) {
    result = X_STATUS_INVALID_HANDLE;
  }

  auto file = REX_KERNEL_OBJECTS()->LookupObject<XFile>(file_handle);
  if (!file) {
    result = X_STATUS_INVALID_HANDLE;
  }

  // pgr3-nx (2026-12-02): an overlapped read's caller (pgr3_io_async_trace), and the overlapped read completed in the
  // background (pgr3_io_async_min_kb; AsyncReadMain).
  if (XSUCCEEDED(result) && !file->is_synchronous()) {
    static std::atomic<int8_t> trace_slot{0};  // port 1178
    const bool trace = ::rex::LatchedFlag(trace_slot, [] { return bool(REXCVAR_GET(pgr3_io_async_trace)); });
    if (trace || AsyncReadMinBytes()) [[unlikely]] {
      if (OverlappedReadLong(file, ev, event_handle, static_cast<uint32_t>(apc_routine_ptr) & ~1u,
                             apc_context.guest_address(), io_status_block, buffer.guest_address(), buffer_length,
                             byte_offset_ptr ? &byte_offset : nullptr, trace))
        return X_STATUS_PENDING;
    }
  }

  if (XSUCCEEDED(result)) {
    /*
     * Why the "true ||" stays, and what happens if it is removed.
     *
     * It was not added by this port: it comes unchanged from Xenia and upstream ReXGlue, in
     * NtReadFile, NtReadFileScatter and NtWriteFile. The else branch below is Xenia's unfinished gap
     * ("TODO(benvanik): async."): it reads nothing, it only writes PENDING to the status block and
     * returns PENDING. Removing the "true ||" does not make the I/O asynchronous, it makes every
     * file opened without FILE_SYNCHRONOUS_IO return zero bytes.
     *
     * And games open files that way. In the game this was measured on, NtReadFile was called from three places:
     *   site A: event=0, apc=0, ctx=0, 64 KB per iteration in a loop. Right after, it reads
     *               information from the status block without waiting for anything. It expects an
     *               already completed answer.
     *   site B: event=0, apc=0, ctx=0. Compares the result with 259 (0x103 = PENDING) and has a
     *               path for that case.
     *   site C: event = [r31+16], apc=0, ctx, status block = r31, and before the call it writes
     *               259 to r31+0. That one is a real asynchronous path, OVERLAPPED style.
     *
     * Honoring the asynchrony (an I/O thread that, on completion, writes the status block, signals
     * the event and queues the APC) was evaluated and rejected, because measured it gains nothing:
     * reads already run on a thread other than the render thread, and outside loading screens there
     * is no correlation between slow reads and stutters (1 of 17 stutters over 150 ms falls within
     * 0.25 s of a slow read, against a base rate of 5 %). The only place it could gain is inside
     * loading, if the game overlaps; that is 29.7 s out of 483. Not worth the risk.
     */
    if (true || file->is_synchronous()) {
      // Synchronous.
      uint32_t bytes_read = 0;
      // Where the read starts. If no offset is given, the game reads from the file position.
      const uint64_t displacement =
          byte_offset_ptr ? static_cast<uint64_t>(*byte_offset_ptr) : file->position();
      if (auto *pre = g_read_pre_observer.load(std::memory_order_acquire); pre && buffer_length)
        pre(buffer.guest_address(), buffer_length);  // port 549
      const uint64_t io_us_start = NowUs();
      result = file->Read(buffer.guest_address(), buffer_length,
                          byte_offset_ptr ? static_cast<uint64_t>(*byte_offset_ptr) : -1,
                          &bytes_read, apc_context.guest_address(),
                          /*notify_completion=*/!complete_after_iosb);  // port 898: told below, after the status block
      read_status = result;
      read_bytes = bytes_read;
      if (const int32_t us_kb = REXCVAR_GET(masseffect_io_us_per_kb); us_kb > 0 && bytes_read) {
        std::this_thread::sleep_for(std::chrono::microseconds(uint64_t(us_kb) * bytes_read / 1024));
      }
      const uint64_t io_us_end = NowUs();
      NoteRead(io_us_end - io_us_start, bytes_read, file->path(), displacement);
      if (rex::system::waitreg::WaitTraceOpen()) [[unlikely]]  // port 1315
        rex::system::waitreg::WaitTraceMark("file read", rex::system::waitreg::NowNs() - (io_us_end - io_us_start) * 1000);
      MaybeSummaryIo(io_us_end);
      StoreIoStatus(IosbHost(io_status_block), result, bytes_read, IosbStatusLast());  // port 1012

      // Queue the APC callback. It must be delivered via the APC mechanism even
      // though were are completing immediately.
      // Low bit probably means do not queue to IO ports.
      if ((uint32_t)apc_routine_ptr & ~1) {
        if (apc_context && result == X_STATUS_SUCCESS) {
          auto thread = XThread::GetCurrentThread();
          uint32_t apc_routine = static_cast<uint32_t>(apc_routine_ptr) & ~1u;
          uint32_t apc_ctx = apc_context.guest_address();
          uint32_t apc_arg1 = io_status_block.guest_address();
          REXKRNL_IMPORT_TRACE("NtReadFile",
                               "queue_apc thid={} normal={:#x} ctx={:#x} arg1={:#x} arg2=0",
                               thread ? thread->thread_id() : 0, apc_routine, apc_ctx, apc_arg1);
          thread->EnqueueApc(apc_routine, apc_ctx, apc_arg1, 0);
          apc_queued = true;
        } else {
          REXKRNL_IMPORT_TRACE("NtReadFile", "skip_apc_queue (apc_ctx={:#x}, status={:#x})",
                               apc_context.guest_address(), result);
        }
      }

      if (!file->is_synchronous() && result != X_STATUS_END_OF_FILE) {
        result = X_STATUS_PENDING;
      }

      // Mark that we should signal the event now. We do this after
      // we have written the info out.
      signal_event = true;
    } else {
      // TODO(benvanik): async.

      // X_STATUS_PENDING if not returning immediately.
      // XFile is waitable and signalled after each async req completes.
      // reset the input event (->Reset)
      /*xeNtReadFileState* call_state = new xeNtReadFileState;
      XAsyncRequest* request = new XAsyncRequest(
      state, file,
      (XAsyncRequest::CompletionCallback)xeNtReadFileCompleted,
      call_state);*/
      // result = file->Read(buffer.guest_address, buffer_length, byte_offset,
      //                     request);
      if (io_status_block) {
        io_status_block->status = X_STATUS_PENDING;
        io_status_block->information = 0;
      }

      result = X_STATUS_PENDING;
    }
  }

  if (XFAILED(result)) {
    StoreIoStatus(IosbHost(io_status_block), result, 0, IosbStatusLast());  // port 1012
  }

  if (ev && signal_event) {
    ev->Set(0, false);
  }
  // Port 898: the completion ports told and the file signalled last, after the status block and the event, as NT's I/O
  // manager completes a request (signal_event is set only by the synchronous branch that called Read above).
  if (complete_after_iosb && signal_event && file) {
    file->CompleteIo(apc_context.guest_address(), read_bytes, read_status);
  }

  // Log detailed completion info for debugging async IO issues
  if (file) {
    REXKRNL_IMPORT_RESULT(
        "NtReadFile",
        "{:#x} (sync={}, iosb_status={:#x}, iosb_info={}, ev_signaled={}, apc_requested={}, "
        "apc_queued={})",
        result, file->is_synchronous(),
        io_status_block ? (uint32_t)io_status_block->status : 0xDEAD,
        io_status_block ? (uint32_t)io_status_block->information : 0, ev && signal_event,
        apc_requested, apc_queued);
  } else {
    REXKRNL_IMPORT_RESULT("NtReadFile", "{:#x} (apc_requested={}, apc_queued={})", result,
                          apc_requested, apc_queued);
  }
  return result;
}

u32 NtReadFileScatter_entry(u32 file_handle, u32 event_handle, mapped_void apc_routine_ptr,
                            mapped_void apc_context, ppc_ptr_t<X_IO_STATUS_BLOCK> io_status_block,
                            mapped_u32 segment_array, u32 length, mapped_u64 byte_offset_ptr) {
  X_STATUS result = X_STATUS_SUCCESS;

  bool signal_event = false;
  auto ev = REX_KERNEL_OBJECTS()->LookupObject<XEvent>(event_handle);
  if (event_handle && !ev) {
    result = X_STATUS_INVALID_HANDLE;
  }

  auto file = REX_KERNEL_OBJECTS()->LookupObject<XFile>(file_handle);
  if (!file) {
    result = X_STATUS_INVALID_HANDLE;
  }

  if (XSUCCEEDED(result)) {
    if (true || file->is_synchronous()) {
      // Synchronous.
      uint32_t bytes_read = 0;
      result = file->ReadScatter(segment_array.guest_address(), length,
                                 byte_offset_ptr ? static_cast<uint64_t>(*byte_offset_ptr) : -1,
                                 &bytes_read, apc_context.guest_address());
      StoreIoStatus(IosbHost(io_status_block), result, bytes_read, IosbStatusLast());  // port 1012

      // Queue the APC callback. It must be delivered via the APC mechanism even
      // though were are completing immediately.
      // Low bit probably means do not queue to IO ports.
      if ((uint32_t)apc_routine_ptr & ~1) {
        if (apc_context) {
          auto thread = XThread::GetCurrentThread();
          thread->EnqueueApc(static_cast<uint32_t>(apc_routine_ptr) & ~1u,
                             apc_context.guest_address(), io_status_block.guest_address(), 0);
        }
      }

      if (!file->is_synchronous()) {
        result = X_STATUS_PENDING;
      }

      // Mark that we should signal the event now. We do this after
      // we have written the info out.
      signal_event = true;
    } else {
      // TODO(benvanik): async.

      // TODO: On Windows it might be worth trying to use Win32 ReadFileScatter
      // here instead of handling it ourselves

      // X_STATUS_PENDING if not returning immediately.
      // XFile is waitable and signalled after each async req completes.
      // reset the input event (->Reset)
      /*xeNtReadFileState* call_state = new xeNtReadFileState;
      XAsyncRequest* request = new XAsyncRequest(
      state, file,
      (XAsyncRequest::CompletionCallback)xeNtReadFileCompleted,
      call_state);*/
      // result = file->Read(buffer.guest_address, buffer_length, byte_offset,
      //                     request);
      if (io_status_block) {
        io_status_block->status = X_STATUS_PENDING;
        io_status_block->information = 0;
      }

      result = X_STATUS_PENDING;
    }
  }

  if (XFAILED(result)) {
    StoreIoStatus(IosbHost(io_status_block), result, 0, IosbStatusLast());  // port 1012
  }

  if (ev && signal_event) {
    ev->Set(0, false);
  }

  return result;
}

u32 NtWriteFile_entry(u32 file_handle, u32 event_handle, u32 apc_routine, mapped_void apc_context,
                      ppc_ptr_t<X_IO_STATUS_BLOCK> io_status_block, mapped_void buffer,
                      u32 buffer_length, mapped_u64 byte_offset_ptr) {
  X_STATUS result = X_STATUS_SUCCESS;

  // Grab event to signal.
  bool signal_event = false;
  auto ev = REX_KERNEL_OBJECTS()->LookupObject<XEvent>(event_handle);
  if (event_handle && !ev) {
    result = X_STATUS_INVALID_HANDLE;
  }

  // Grab file.
  auto file = REX_KERNEL_OBJECTS()->LookupObject<XFile>(file_handle);
  if (!file) {
    result = X_STATUS_INVALID_HANDLE;
  }

  // Execute write.
  if (XSUCCEEDED(result)) {
    // TODO(benvanik): async path.
    if (true || file->is_synchronous()) {
      // Synchronous request.
      uint32_t bytes_written = 0;
      result = file->Write(buffer.guest_address(), buffer_length,
                           byte_offset_ptr ? static_cast<uint64_t>(*byte_offset_ptr) : -1,
                           &bytes_written, apc_context.guest_address());

      StoreIoStatus(IosbHost(io_status_block), result, bytes_written, IosbStatusLast());  // port 1012

      // Queue the APC callback. It must be delivered via the APC mechanism even
      // though were are completing immediately.
      // Low bit probably means do not queue to IO ports.
      if ((uint32_t)apc_routine & ~1) {
        if (apc_context) {
          auto thread = XThread::GetCurrentThread();
          thread->EnqueueApc(static_cast<uint32_t>(apc_routine) & ~1u, apc_context.guest_address(),
                             io_status_block.guest_address(), 0);
        }
      }

      if (!file->is_synchronous()) {
        result = X_STATUS_PENDING;
      }

      // Mark that we should signal the event now. We do this after
      // we have written the info out.
      signal_event = true;
    } else {
      // X_STATUS_PENDING if not returning immediately.
      result = X_STATUS_PENDING;

      if (io_status_block) {
        io_status_block->status = X_STATUS_PENDING;
        io_status_block->information = 0;
      }
    }
  }

  if (XFAILED(result)) {
    StoreIoStatus(IosbHost(io_status_block), result, 0, IosbStatusLast());  // port 1012
  }

  if (ev && signal_event) {
    ev->Set(0, false);
  }

  return result;
}

u32 NtCreateIoCompletion_entry(mapped_u32 out_handle, u32 desired_access,
                               mapped_void object_attribs, u32 num_concurrent_threads) {
  // Port 396 (Fable 2 NX, the himdo fork): held by reference (the creation's reference was never released).
  auto completion = object_ref<XIOCompletion>(new XIOCompletion(REX_KERNEL_STATE()));
  if (out_handle) {
    *out_handle = completion->handle();
  }

  return X_STATUS_SUCCESS;
}

u32 NtSetIoCompletion_entry(u32 handle, u32 key_context, u32 apc_context, u32 completion_status,
                            u32 num_bytes) {
  auto port = REX_KERNEL_OBJECTS()->LookupObject<XIOCompletion>(handle);
  if (!port) {
    return X_STATUS_INVALID_HANDLE;
  }

  XIOCompletion::IONotification notification;
  notification.key_context = key_context;
  notification.apc_context = apc_context;
  notification.num_bytes = num_bytes;
  notification.status = completion_status;

  port->QueueNotification(notification);
  return X_STATUS_SUCCESS;
}

// Dequeues a packet from the completion port.
u32 NtRemoveIoCompletion_entry(u32 handle, mapped_u32 key_context, mapped_u32 apc_context,
                               ppc_ptr_t<X_IO_STATUS_BLOCK> io_status_block, mapped_u64 timeout) {
  X_STATUS status = X_STATUS_SUCCESS;
  // uint32_t info = 0;

  auto port = REX_KERNEL_OBJECTS()->LookupObject<XIOCompletion>(handle);
  if (!port) {
    return X_STATUS_INVALID_HANDLE;  // port 396 (Fable 2 NX): it went on to wait on the null port
  }

  // Port 579 (kernel_io_completion_timeout_64, upstream v0.13.0 1266bae): a relative timeout is negative, so it needs
  // all 64 bits; the base kept the low 32 (a relative wait read as an absolute time).
  static std::atomic<int8_t> timeout_64_slot{0};  // port 1178
  const bool timeout_64 =
      ::rex::LatchedFlag(timeout_64_slot, [] { return bool(REXCVAR_GET(kernel_io_completion_timeout_64)); });
  uint64_t timeout_ticks = timeout ? (timeout_64 ? static_cast<uint64_t>(*timeout) : static_cast<uint32_t>(*timeout))
                                   : static_cast<uint64_t>(std::numeric_limits<int64_t>::min());
  XIOCompletion::IONotification notification;
  if (port->WaitForNotification(timeout_ticks, &notification)) {
    if (key_context) {
      *key_context = notification.key_context;
    }
    if (apc_context) {
      *apc_context = notification.apc_context;
    }

    if (io_status_block) {
      io_status_block->status = notification.status;
      io_status_block->information = notification.num_bytes;
    }
  } else {
    status = X_STATUS_TIMEOUT;
  }

  return status;
}

u32 NtQueryFullAttributesFile_entry(ppc_ptr_t<X_OBJECT_ATTRIBUTES> obj_attribs,
                                    ppc_ptr_t<X_FILE_NETWORK_OPEN_INFORMATION> file_info) {
  auto object_name = REX_KERNEL_MEMORY()->TranslateVirtual<X_ANSI_STRING*>(obj_attribs->name_ptr);
  auto path_str = util::TranslateAnsiPath(REX_KERNEL_MEMORY(), object_name);
  REXKRNL_IMPORT_TRACE("NtQueryFullAttributesFile", "path={}", path_str);

  object_ref<XFile> root_file;
  if (obj_attribs->root_directory != 0xFFFFFFFD &&  // ObDosDevices
      obj_attribs->root_directory != 0) {
    root_file = REX_KERNEL_OBJECTS()->LookupObject<XFile>(obj_attribs->root_directory);
    assert_not_null(root_file);
    assert_true(root_file->type() == XObject::Type::File);
    assert_always();
  }

  auto target_path = util::TranslateAnsiPath(REX_KERNEL_MEMORY(), object_name);

  // Enforce that the path is ASCII.
  if (!IsValidPath(target_path, false)) {
    return X_STATUS_OBJECT_NAME_INVALID;
  }

  // Resolve the file using the virtual file system.
  auto entry = REX_KERNEL_FS()->ResolvePath(target_path);
  if (entry) {
    // Found.
    file_info->creation_time = entry->create_timestamp();
    file_info->last_access_time = entry->access_timestamp();
    file_info->last_write_time = entry->write_timestamp();
    file_info->change_time = entry->write_timestamp();
    file_info->allocation_size = entry->allocation_size();
    file_info->end_of_file = entry->size();
    file_info->attributes = entry->attributes();

    REXKRNL_IMPORT_RESULT("NtQueryFullAttributesFile", "0x0 size={}", (uint64_t)entry->size());
    return X_STATUS_SUCCESS;
  }

  REXKRNL_IMPORT_RESULT("NtQueryFullAttributesFile", "X_STATUS_NO_SUCH_FILE");
  return X_STATUS_NO_SUCH_FILE;
}

u32 NtQueryDirectoryFile_entry(u32 file_handle, u32 event_handle, u32 apc_routine,
                               mapped_void apc_context,
                               ppc_ptr_t<X_IO_STATUS_BLOCK> io_status_block,
                               ppc_ptr_t<X_FILE_DIRECTORY_INFORMATION> file_info_ptr, u32 length,
                               ppc_ptr_t<X_ANSI_STRING> file_name, u32 restart_scan) {
  if (length < 72) {
    return X_STATUS_INFO_LENGTH_MISMATCH;
  }

  X_STATUS result = X_STATUS_UNSUCCESSFUL;
  uint32_t info = 0;

  auto file = REX_KERNEL_OBJECTS()->LookupObject<XFile>(file_handle);
  auto name = util::TranslateAnsiPath(REX_KERNEL_MEMORY(), file_name);

  // Enforce that the path is ASCII.
  if (!IsValidPath(name, true)) {
    return X_STATUS_INVALID_PARAMETER;
  }

  if (file) {
    // X_FILE_DIRECTORY_INFORMATION dir_info = {0};
    result = file->QueryDirectory(file_info_ptr, length, name, restart_scan != 0);
    if (XSUCCEEDED(result)) {
      info = length;
    }
  } else {
    result = X_STATUS_NO_SUCH_FILE;
  }

  if (XFAILED(result)) {
    info = 0;
  }

  if (io_status_block) {
    io_status_block->status = result;
    io_status_block->information = info;
  }

  return result;
}

/*
 * This used to lie: it returned SUCCESS without even looking at the handle.
 *
 * The game calls it right after saving: it is its way of saying "this must be on disk now". If
 * nobody honors it, what was written is at the mercy of whenever the file system decides to flush
 * it, and on the Switch that means that leaving through the HOME menu or turning the console off
 * right after saving can leave the save half written on the SD. It shows up as the game's
 * damaged-profile message ("it looks like <profile> is damaged and cannot be used").
 */
u32 NtFlushBuffersFile_entry(u32 file_handle, ppc_ptr_t<X_IO_STATUS_BLOCK> io_status_block_ptr) {
  auto result = X_STATUS_SUCCESS;

  auto file = REX_KERNEL_OBJECTS()->LookupObject<XFile>(file_handle);
  if (!file) {
    result = X_STATUS_INVALID_HANDLE;
  } else {
    result = file->Flush();
    static std::atomic<uint32_t> warnings{0};
    if (warnings.fetch_add(1, std::memory_order_relaxed) < 16) {
      REXKRNL_INFO("[save] NtFlushBuffersFile: {} flushed to disk (result {:08X})",
                   file->path(), uint32_t(result));
    }
  }

  if (io_status_block_ptr) {
    io_status_block_ptr->status = result;
    io_status_block_ptr->information = 0;
  }

  return result;
}

// https://docs.microsoft.com/en-us/windows/win32/devnotes/ntopensymboliclinkobject
u32 NtOpenSymbolicLinkObject_entry(mapped_u32 handle_out,
                                   ppc_ptr_t<X_OBJECT_ATTRIBUTES> object_attrs) {
  if (!object_attrs) {
    return X_STATUS_INVALID_PARAMETER;
  }
  assert_not_null(handle_out);

  assert_true(object_attrs->attributes == 64);  // case insensitive

  auto object_name = REX_KERNEL_MEMORY()->TranslateVirtual<X_ANSI_STRING*>(object_attrs->name_ptr);

  auto target_path = util::TranslateAnsiPath(REX_KERNEL_MEMORY(), object_name);

  // Enforce that the path is ASCII.
  if (!IsValidPath(target_path, false)) {
    return X_STATUS_OBJECT_NAME_INVALID;
  }

  if (object_attrs->root_directory != 0) {
    assert_always();
  }

  if (rex::string::utf8_starts_with(target_path, "\\??\\")) {
    target_path = target_path.substr(4);  // Strip the full qualifier
  }

  std::string link_path;
  if (!REX_KERNEL_FS()->FindSymbolicLink(target_path, link_path)) {
    return X_STATUS_NO_SUCH_FILE;
  }

  object_ref<XSymbolicLink> symlink(new XSymbolicLink(REX_KERNEL_STATE()));
  symlink->Initialize(target_path, link_path);

  *handle_out = symlink->handle();

  return X_STATUS_SUCCESS;
}

// https://docs.microsoft.com/en-us/windows/win32/devnotes/ntquerysymboliclinkobject
u32 NtQuerySymbolicLinkObject_entry(u32 handle, ppc_ptr_t<X_ANSI_STRING> target) {
  auto symlink = REX_KERNEL_OBJECTS()->LookupObject<XSymbolicLink>(handle);
  if (!symlink) {
    return X_STATUS_NO_SUCH_FILE;
  }
  auto length = std::min(static_cast<size_t>(target->maximum_length), symlink->target().size());
  if (length > 0) {
    auto target_buf = REX_KERNEL_MEMORY()->TranslateVirtual(target->pointer);
    std::memcpy(target_buf, symlink->target().c_str(), length);
  }
  target->length = static_cast<uint16_t>(length);
  return X_STATUS_SUCCESS;
}

u32 FscGetCacheElementCount_entry(u32 r3) {
  return 0;
}

u32 FscSetCacheElementCount_entry(u32 unk_0, u32 unk_1) {
  // unk_0 = 0
  // unk_1 looks like a count? in what units? 256 is a common value
  return X_STATUS_SUCCESS;
}

// Port 1258 (tekken6-nx).
REXCVAR_DEFINE_BOOL(io_image_mount_probe, false, "Kernel",
                    "NtDeviceIoControlFile's 0x24400 on an open file answers success, with its status block and event (Tekken 6 "
                    "asks it before it reads its disc image). false (the default): an invalid parameter, as before; off because "
                    "what the console answers is not known")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

u32 NtDeviceIoControlFile_entry(u32 handle, u32 event_handle, u32 apc_routine, u32 apc_context,
                                u32 io_status_block, u32 io_control_code, mapped_void input_buffer,
                                u32 input_buffer_len, mapped_void output_buffer,
                                u32 output_buffer_len) {
  // Called by XMountUtilityDrive cache-mounting code
  // (checks if the returned values look valid, values below seem to pass the
  // checks)
  const uint32_t cache_size = 0xFF000;

  const uint32_t X_IOCTL_DISK_GET_DRIVE_GEOMETRY = 0x70000;
  const uint32_t X_IOCTL_DISK_GET_PARTITION_INFO = 0x74004;

  if (io_control_code == X_IOCTL_DISK_GET_DRIVE_GEOMETRY) {
    if (output_buffer_len < 0x8) {
      assert_always();
      return X_STATUS_BUFFER_TOO_SMALL;
    }
    memory::store_and_swap<uint32_t>(output_buffer, cache_size / 512);
    memory::store_and_swap<uint32_t>(output_buffer + 4, 512);
  } else if (io_control_code == X_IOCTL_DISK_GET_PARTITION_INFO) {
    if (output_buffer_len < 0x10) {
      assert_always();
      return X_STATUS_BUFFER_TOO_SMALL;
    }
    memory::store_and_swap<uint64_t>(output_buffer, 0);
    memory::store_and_swap<uint64_t>(output_buffer + 8, cache_size);
  } else if (io_control_code == 0x24400 && REXCVAR_GET(io_image_mount_probe)) {
    auto event = REX_KERNEL_OBJECTS()->LookupObject<XEvent>(event_handle);
    if (!REX_KERNEL_OBJECTS()->LookupObject<XFile>(handle) || (event_handle && !event)) {
      return X_STATUS_INVALID_HANDLE;
    }
    if (io_status_block) {
      StoreIoStatus(REX_KERNEL_MEMORY()->TranslateVirtual<X_IO_STATUS_BLOCK*>(io_status_block), X_STATUS_SUCCESS, 0,
                    IosbStatusLast());
    }
    if (event) {
      event->Set(0, false);
    }
  } else {
    REXKRNL_DEBUG("NtDeviceIoControlFile(0x{:X}) - unhandled IOCTL!", uint32_t(io_control_code));
    assert_always();
    return X_STATUS_INVALID_PARAMETER;
  }

  return X_STATUS_SUCCESS;
}

u32 IoCreateDevice_entry(u32 device_struct, u32 r4, u32 r5, u32 r6, u32 r7, mapped_u32 out_struct) {
  // Called from XMountUtilityDrive XAM-task code
  // That code tries writing things to a pointer at out_struct+0x18
  // We'll alloc some scratch space for it so it doesn't cause any exceptions

  // 0x24 is guessed size from accesses to out_struct - likely incorrect
  auto out_guest = REX_KERNEL_MEMORY()->SystemHeapAlloc(0x24);

  auto out = REX_KERNEL_MEMORY()->TranslateVirtual<uint8_t*>(out_guest);
  memset(out, 0, 0x24);

  // XMountUtilityDrive writes some kind of header here
  // 0x1000 bytes should be enough to store it
  auto out_guest2 = REX_KERNEL_MEMORY()->SystemHeapAlloc(0x1000);
  memory::store_and_swap(out + 0x18, out_guest2);

  *out_struct = out_guest;
  return X_STATUS_SUCCESS;
}

u32 IoDismountVolumeByFileHandle_entry(u32 handle) {
  // Port 725 (upstream ReXGlue v0.14.0, its 18aca74): the handle is checked (no object: invalid handle; not a
  // file: a type mismatch); the mounts hold no cached copy of a volume to write back. With xam_task_handle_exact.
  static std::atomic<int8_t> exact_slot{0};  // port 1178
  const bool exact = ::rex::LatchedFlag(exact_slot, [] { return bool(REXCVAR_GET(xam_task_handle_exact)); });
  if (exact) {
    auto object = REX_KERNEL_OBJECTS()->LookupObject<rex::system::XObject>(handle);
    if (!object) {
      return X_STATUS_INVALID_HANDLE;
    }
    if (object->type() != rex::system::XObject::Type::File) {
      return X_STATUS_OBJECT_TYPE_MISMATCH;
    }
    return X_STATUS_SUCCESS;
  }
  REXKRNL_WARN("IoDismountVolumeByFileHandle({:#x}) - stub", (uint32_t)handle);
  return X_STATUS_SUCCESS;
}

u32 IoDismountVolumeByName_entry(ppc_ptr_t<X_ANSI_STRING> name) {
  REXKRNL_WARN("IoDismountVolumeByName - stub");
  return X_STATUS_SUCCESS;
}

u32 IoSynchronousDeviceIoControlRequest_entry(u32 ioctl, mapped_void device_object,
                                              mapped_void input_buffer, u32 input_length,
                                              mapped_void output_buffer, u32 output_length,
                                              mapped_u32 returned_length, u32 unk) {
  REXKRNL_WARN("IoSynchronousDeviceIoControlRequest({:#x}) - stub", (uint32_t)ioctl);
  return X_STATUS_SUCCESS;
}

// Port 1952: the bytes of the files below `folder`.
[[gnu::cold]] static uint64_t FilesBytes(const rex::filesystem::Entry& folder) {
  uint64_t bytes = 0;
  for (const auto& child : folder.children())
    bytes += (child->attributes() & rex::filesystem::kFileAttributeDirectory) ? FilesBytes(*child) : child->size();
  return bytes;
}

[[gnu::cold]] static void RemoveUtilityLeftovers() {
  auto* const kernel_state = REX_KERNEL_STATE();
  if (!REXCVAR_GET(stfs_utility_leftovers_remove) || !kernel_state || !kernel_state->emulator())
    return;
  std::error_code ec;
  const int removed = rex::filesystem::RemoveUtilityLeftovers(
      kernel_state->emulator()->user_data_root(),
      [&](const std::filesystem::path& folder) { return std::filesystem::is_directory(folder, ec) && !ec; },
      [&](const std::filesystem::path& folder) { return rex::filesystem::RemoveTree(folder, ec) + 1 > 1; });
  if (removed)
    REXKRNL_INFO("StfsCreateDevice: what earlier runs left on the utility partition is deleted ({} folder(s))", removed);
}

u32 StfsCreateDevice_entry(mapped_void device_object, u32 flags, mapped_u32 out_device) {
  // Port 897: mounts the utility partition on a host folder. Every failure (no kernel state, no user data root, a
  // folder that cannot be made, a mount that is refused, more than kMaxUtilityDevices calls) is logged and answered
  // with success, as the stub did: the title is never made to fail by a partition it can do without.
  static std::atomic<int8_t> mount_on_slot{0};  // port 1178
  const bool mount_on = ::rex::LatchedFlag(mount_on_slot, [] { return bool(REXCVAR_GET(stfs_create_device_utility)); });
  static std::atomic<int> utility_device_index{0};
  if (!mount_on) {
    REXKRNL_WARN("StfsCreateDevice - stub");
    if (utility_device_index.fetch_add(1) == 0)
      RemoveUtilityLeftovers();
    return X_STATUS_SUCCESS;
  }
  auto* kernel_state = REX_KERNEL_STATE();
  if (!kernel_state || !kernel_state->emulator() || !kernel_state->file_system()) {
    REXKRNL_WARN("StfsCreateDevice: no kernel state, nothing mounted");
    return X_STATUS_SUCCESS;
  }
  const int index = utility_device_index.fetch_add(1);
  const std::string mount_path = rex::filesystem::UtilityDeviceMountPath(index);
  const auto host_path = rex::filesystem::UtilityDeviceHostFolder(kernel_state->emulator()->user_data_root(), index);
  if (mount_path.empty() || host_path.empty()) {
    REXKRNL_WARN("StfsCreateDevice: no user data root or too many calls (#{}), nothing mounted", index);
    return X_STATUS_SUCCESS;
  }
  std::error_code ec;
  std::filesystem::create_directories(host_path, ec);
  if (ec) {
    REXKRNL_ERROR("StfsCreateDevice: cannot create {}: {}", host_path.string(), ec.message());
    return X_STATUS_SUCCESS;
  }
  auto device = std::make_unique<rex::filesystem::HostPathDevice>(mount_path, host_path, /*read_only=*/false,
                                                                  /*allow_share_delete=*/true);
  device->AskPlainNamesOnly();  // port 1271
  const bool mounted = device->Initialize();
  const rex::filesystem::Entry* const root = mounted ? device->ResolvePath("") : nullptr;
  const uint64_t held = root ? FilesBytes(*root) : 0;  // port 1952
  if (!mounted || !kernel_state->file_system()->RegisterDevice(std::move(device))) {
    REXKRNL_ERROR("StfsCreateDevice: failed to register {}", mount_path);
    return X_STATUS_SUCCESS;
  }
  if (held >= rex::filesystem::kUtilityCopiesBytes)
    REXKRNL_WARN("StfsCreateDevice: the utility partition holds {} MB from earlier runs. If they are copies of the game's own files, the "
                 "Switch writes and reads them on the card the game is on: try stfs_create_device_utility = false (port 1952)",
                 held >> 20);
  REXKRNL_INFO("StfsCreateDevice: mounted {} -> {} (flags={:08X})", mount_path, host_path.string(), uint32_t(flags));
  return X_STATUS_SUCCESS;
}

u32 StfsControlDevice_entry(mapped_void device_object, u32 ioctl, mapped_void input_buffer,
                            u32 input_length, mapped_void output_buffer, u32 output_length) {
  REXKRNL_WARN("StfsControlDevice({:#x}) - stub", (uint32_t)ioctl);
  return X_STATUS_SUCCESS;
}

}  // namespace rex::kernel::xboxkrnl

REX_EXPORT(__imp__NtCreateFile, rex::kernel::xboxkrnl::NtCreateFile_entry)
REX_EXPORT(__imp__NtOpenFile, rex::kernel::xboxkrnl::NtOpenFile_entry)
REX_EXPORT(__imp__NtReadFile, rex::kernel::xboxkrnl::NtReadFile_entry)
REX_EXPORT(__imp__NtReadFileScatter, rex::kernel::xboxkrnl::NtReadFileScatter_entry)
REX_EXPORT(__imp__NtWriteFile, rex::kernel::xboxkrnl::NtWriteFile_entry)
REX_EXPORT(__imp__NtCreateIoCompletion, rex::kernel::xboxkrnl::NtCreateIoCompletion_entry)
REX_EXPORT(__imp__NtSetIoCompletion, rex::kernel::xboxkrnl::NtSetIoCompletion_entry)
REX_EXPORT(__imp__NtRemoveIoCompletion, rex::kernel::xboxkrnl::NtRemoveIoCompletion_entry)
REX_EXPORT(__imp__NtQueryFullAttributesFile, rex::kernel::xboxkrnl::NtQueryFullAttributesFile_entry)
REX_EXPORT(__imp__NtQueryDirectoryFile, rex::kernel::xboxkrnl::NtQueryDirectoryFile_entry)
REX_EXPORT(__imp__NtFlushBuffersFile, rex::kernel::xboxkrnl::NtFlushBuffersFile_entry)
REX_EXPORT(__imp__NtOpenSymbolicLinkObject, rex::kernel::xboxkrnl::NtOpenSymbolicLinkObject_entry)
REX_EXPORT(__imp__NtQuerySymbolicLinkObject, rex::kernel::xboxkrnl::NtQuerySymbolicLinkObject_entry)
REX_EXPORT(__imp__FscGetCacheElementCount, rex::kernel::xboxkrnl::FscGetCacheElementCount_entry)
REX_EXPORT(__imp__FscSetCacheElementCount, rex::kernel::xboxkrnl::FscSetCacheElementCount_entry)
REX_EXPORT(__imp__NtDeviceIoControlFile, rex::kernel::xboxkrnl::NtDeviceIoControlFile_entry)
REX_EXPORT(__imp__IoCreateDevice, rex::kernel::xboxkrnl::IoCreateDevice_entry)
REX_EXPORT(__imp__IoDismountVolumeByFileHandle,
           rex::kernel::xboxkrnl::IoDismountVolumeByFileHandle_entry)
REX_EXPORT(__imp__IoDismountVolumeByName, rex::kernel::xboxkrnl::IoDismountVolumeByName_entry)
REX_EXPORT(__imp__IoSynchronousDeviceIoControlRequest,
           rex::kernel::xboxkrnl::IoSynchronousDeviceIoControlRequest_entry)
REX_EXPORT(__imp__StfsCreateDevice, rex::kernel::xboxkrnl::StfsCreateDevice_entry)
REX_EXPORT(__imp__StfsControlDevice, rex::kernel::xboxkrnl::StfsControlDevice_entry)

REX_EXPORT_STUB(__imp__IoAcquireDeviceObjectLock);
REX_EXPORT_STUB(__imp__IoAllocateIrp);
REX_EXPORT_STUB(__imp__IoBuildAsynchronousFsdRequest);
REX_EXPORT_STUB(__imp__IoBuildDeviceIoControlRequest);
REX_EXPORT_STUB(__imp__IoBuildSynchronousFsdRequest);
REX_EXPORT_STUB(__imp__IoCallDriver);
REX_EXPORT_STUB(__imp__IoCheckShareAccess);
REX_EXPORT_STUB(__imp__IoCompleteRequest);
REX_EXPORT_STUB(__imp__IoCreateFile);
REX_EXPORT_STUB(__imp__IoDeleteDevice);
REX_EXPORT_STUB(__imp__IoDismountVolume);
REX_EXPORT_STUB(__imp__IoFreeIrp);
REX_EXPORT_STUB(__imp__IoInitializeIrp);
REX_EXPORT_STUB(__imp__IoInvalidDeviceRequest);
REX_EXPORT_STUB(__imp__IoQueueThreadIrp);
REX_EXPORT_STUB(__imp__IoReleaseDeviceObjectLock);
REX_EXPORT_STUB(__imp__IoRemoveShareAccess);
REX_EXPORT_STUB(__imp__IoSetIoCompletion);
REX_EXPORT_STUB(__imp__IoSetShareAccess);
REX_EXPORT_STUB(__imp__IoStartNextPacket);
REX_EXPORT_STUB(__imp__IoStartNextPacketByKey);
REX_EXPORT_STUB(__imp__IoStartPacket);
REX_EXPORT_STUB(__imp__IoSynchronousFsdRequest);
REX_EXPORT_STUB(__imp__NtDeleteFile);
REX_EXPORT_STUB(__imp__NtSetSystemTime);
REX_EXPORT_STUB(__imp__NtWriteFileGather);
REX_EXPORT_STUB(__imp__IoAcquireCancelSpinLock);
REX_EXPORT_STUB(__imp__IoReleaseCancelSpinLock);
REX_EXPORT_STUB(__imp__NtCancelIoFile);
REX_EXPORT_STUB(__imp__NtCancelIoFileEx);
REX_EXPORT_STUB(__imp__SvodCreateDevice);

REX_EXPORT_STUB(__imp__SataCdRomRecordReset);
