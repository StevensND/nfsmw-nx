/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2013 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#include <rex/filesystem/devices/host_path_device.h>
#include <rex/filesystem/devices/host_path_entry.h>
#include <rex/filesystem/devices/host_path_file.h>
#include <rex/filesystem/block_read_cache.h>  // port 1017 (tested)
#include <rex/filesystem/cache_id_rule.h>  // port 533 (tested)
#include "startup_trace.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <unordered_map>
#include <vector>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/platform.h>
#include <rex/string.h>
#include <rex/thread.h>  // port 1017

#if REX_PLATFORM_SWITCH
extern "C" void RexSwitchSetCurrentThreadPriority(int priority);  // core/threading_switch.cpp (port 1017)
#endif

/*
 * Size of the read-ahead window, in KB. 0 turns it off.
 *
 * 256 KB rather than 64 KB. With 64 KB the entry threshold was 16 KB (window/4), and the game does
 * not do a single read of 16 KB or less: its average is 375 KB and the smallest one it repeats in a
 * loop is 64 KB (measured with 64 KB: 5 hits out of 1,232 reads). With 256 KB the threshold lands
 * exactly on those 64 KB. The RAM ceiling goes down, not up: 16 windows x 256 KB = 4 MB, against
 * 128 x 64 KB = 8 MB.
 */
REXCVAR_DEFINE_INT32(masseffect_io_window_kb, 256, "Filesystem",
                     "Read-ahead per file, in KB (0 = off). Read-only data only.");
// Port 620 (FNV-NX's, by way of f3-nx v1.0.2, YottaImoto/F3NX 5c276b60, its host_path_file.cpp): a read-only Bink movie
// (.bik) reads ahead at least 512 KB (a movie streams a few hundred KB a second in reads of a frame or so). With the
// read-ahead off (masseffect_io_window_kb = 0) nothing changes. The same bytes; one window of 512 KB while a movie is open.
REXCVAR_DEFINE_BOOL(fnv_io_bink_read_ahead, true, "Filesystem",
                    "A read-only Bink movie (.bik) reads ahead at least 512 KB (masseffect_io_window_kb above 0; "
                    "FNV-NX / f3-nx). false: the window every file has");

// Port 894 (upstream rexglue-sdk 3dcc18b, via ncaa14-nx, 2026-12-07; NCAA's saves are read back by size): a write that
// grows a file updates the entry's cached size at once (a directory listing and NtQueryInformationFile report it).
REXCVAR_DEFINE_BOOL(host_file_size_update_on_write, true, "Filesystem",
                    "A write that grows a host file updates its entry's cached size at once, so a directory "
                    "enumeration or a size query sees the new size (a stat only when the write passes the cached "
                    "end). false: the size stays as it was when the entry was made or last updated");

// How many windows can exist at once. A hard cap so that opening many files does not eat the RAM.
// 128 was an arbitrary number; in a whole measured session there were never more than 10 live windows.
REXCVAR_DEFINE_INT32(masseffect_io_windows_max, 16, "Filesystem",
                     "Maximum number of files with read-ahead at the same time.");

/*
 * Split large direct reads into pieces of this many MB. 0 = a single call.
 *
 * The worst case measured is a pread of 19,932,032 bytes that takes 261.5 ms (there are 7 reads
 * over 8 MB, 169.2 ms on average). During those 261 ms the thread passes no point where the
 * scheduler can cleanly switch it out, and the per-file lock of XFile (file_lock_) stays held the
 * whole time.
 *
 * The cost of splitting can be bounded with the same data: fitting time = fixed + bytes/rate over
 * the 4.00 MB reads (59.8 ms on average, 21 samples) and the 19.01 MB reads (275.6 ms, 2 samples)
 * gives rate = 69.5 MB/s and fixed = 2.3 ms per call. So splitting 19 MB into 4 MB pieces is 4
 * extra calls = +9 ms over 275 (+3 %); 1 MB pieces would be 18 extra = +41 ms (+15 %). Hence 4
 * and not 1.
 *
 * In exchange, the worst pread drops from 261 ms to about 60, and short reads from the file system
 * are no longer visible: the loop keeps asking from where it stopped and only stops when a piece
 * returns 0 bytes (real end of file). The unsplit path returned the short read as it was.
 *
 * Measured: this does not raise FPS. Reads run on a thread other than the render thread, and outside
 * loading screens there is no correlation between slow reads and stutters. It is on because it
 * bounds the worst case and fixes short reads, not because a gain is expected.
 */
REXCVAR_DEFINE_INT32(masseffect_io_chunk_mb, 4, "Filesystem",
                     "Splits large direct reads into pieces of this many MB (0 = in a single call).");

/*
 * RAM read cache by blocks (masseffect_io_cache_mb, off). The game rereads the same data from the SD
 * every lap.
 *
 * Measured over 5 minutes of play (line `[io] ranges:`):
 *     from minute 2 on, between 79 % and 95 % of the bytes the game reads from disk had already
 *     been read before, and the sizes repeat with the lap period (20.9 MB three times, 13.0-13.6 MB
 *     twice...).
 * The game streaming works per zone pack: on leaving a zone it releases the whole
 * pack and on entering again it asks for it again. We evict nothing (`0 evictions` in every
 * report): the one releasing it is the game's memory manager, and it cannot be told no.
 *
 * What can be done is make the second time not cost a trip to the SD. In a race that is 441
 * reads, 181.5 MB and 4,447 ms inside read, with single reads of up to 132 ms: until the pack
 * arrives, the facade shows the fallback texture, which is the "finishes loading when I get
 * close" effect seen on the console.
 *
 * 256 KB blocks with LRU. Missing blocks are read grouped, in a single pread per contiguous range,
 * so the first read costs the same as without the cache (not 36 calls for one of 9 MB) and later
 * ones are memcpy. Only read-only devices and files opened without write access: the game data
 * never changes.
 *
 * Sized at 64 MB: the unique bytes of a whole race are ~36 MB (181 MB with 80 % rereads), so the
 * whole route fits. 0 turns it off.
 *
 * ================================================================================================
 *  Off: on the console it does the opposite of what it promises.
 *
 *  Its own report on the console:
 *      304.6 MB delivered, 318.3 read from the SD, 1,053 blocks evicted
 *  It reads more disk than it saves. On the PC it gave 254 delivered against 217 read, which was
 *  misleading. The difference: on the console the race asks for more unique data than fits, the LRU
 *  evicts nonstop, and each 256 KB block is brought in to serve a small request and thrown away
 *  before it is reused. The 256 KB amplification per request eats the savings and more.
 *
 *  It also blocked: a single mutex for all files was held during the disk read, and any other
 *  reading thread waited behind it. (Careful when measuring: that time does not show in
 *  `[io] 15 s`, which only times inside read(); that line showed 32 ms per 15 s while the game
 *  crawled.) Port 1017: not any more, and the block size can be chosen: for a game that reads
 *  one big archive in tiny scattered pieces (torchlight-nx: 157 MB read for 27.7 asked with the
 *  window, 17.3 with 64 KB blocks) it is worth a try.
 * ================================================================================================
 */
REXCVAR_DEFINE_INT32(masseffect_io_cache_mb, 0, "Filesystem",
                     "RAM cache of what was already read from disk, in MB (0 = off). Read-only data "
                     "only. The game rereads the same data over and over.");
// Port 1017 (torchlight-nx, 2026-12-26): both only with masseffect_io_cache_mb above 0, read at the first cached read.
REXCVAR_DEFINE_INT32(masseffect_io_cache_block_kb, 256, "Filesystem",
                     "Block size of masseffect_io_cache_mb, in KB (4-4096). Small ones (64) for a game that reads one big "
                     "archive in small scattered pieces; then with masseffect_io_window_kb 0, which comes first")
    .range(4, 4096);
REXCVAR_DEFINE_INT32(masseffect_io_cache_ahead, 0, "Filesystem",
                     "Blocks that masseffect_io_cache_mb reads ahead on a thread of its own after a block it had to read, "
                     "or a block read ahead that is used (0-8; 0 = none). Off: the card is shared with the game's own "
                     "reads, and only a trace of the game's reads tells whether they follow one another")
    .range(0, 8);

/*
 * Read cache by exact range. This is the second attempt, not the block cache above.
 *
 * What was measured. Across two different builds the per-lap stutter pattern is identical: a period
 * of 62-68 s, three or four fixed places, always in the same order and with the same size. In those
 * frames the breakdown says GPU 27-29 ms (normal) and the `record` stage 0.2-0.4 ms: the time is
 * neither in the GPU nor in recording. What does go together with the big stutters are `[io] SLOW`
 * reads of a large streaming archive marked (REREAD), of 11 to 20 ms, and the worst one of the session
 * blocks for 132 to 140 ms. They are rereads of the zone pack: the game releases the pack on
 * leaving and asks for it again on entering, with the same offset and the same size.
 *
 * Why by range and not by blocks. The block cache above (masseffect_io_cache_mb) failed on the console
 * because of the blocks: only 1 % of the offsets the game asks for are aligned to 256 KB, so it
 * brought 365 KB from the SD for every 110 KB requested (x3.3 amplification) and ended up reading
 * more disk than it saved. Storing the exact range (file, offset, bytes) makes the amplification
 * zero by construction: not a single byte the game did not ask for is read.
 *
 * 4 MB floor (first sizing; lowered below). Only requests of 4 MB or more got in. That leaves out
 * entirely the small requests, the ones that sank the previous attempt, and keeps exactly the
 * spikes the player notices.
 *
 * The numbers, simulated on the session logs: the slowest read of the race goes from 132.2 ms to
 * 29, and the 12 spikes of 80 ms or more go to 0. It costs 20.9 MB, 3 entries and 0 evictions.
 *
 * The cap cannot be lowered. With a 20 MB cap the result is zero spikes avoided: the three entries
 * do not fit, the LRU evicts them before they are reused and not a single hit is scored. It is a
 * cliff, not a slope, and it is exactly what sank the block cache. 32 MB and no less.
 *
 * Where that RAM comes from: the host heap (1,024 MB, runtime_switch.cpp), of which the guest
 * backing eats 506. Not the GPU budget, which is separate. That is why the first sizing stopped
 * at 32.
 *
 * The lock is not held across the disk read. The other failure of the block cache was that
 * g_cache_mutex, a single mutex for all files, stayed held inside the pread: any other reading
 * thread waited behind it, and that time did not show in `[io] 15 s` (which only times inside
 * read). Here the lock is taken to look up the table and released before going to disk; the
 * data lives in a shared_ptr, so copying it needs no lock either, and an eviction cannot free the
 * buffer another thread is reading.
 */
/*
 * Resized from the race logs. The first version (cap 32, floor 4 MB) hit 25 % and saved 10 ms
 * per race. Two misreadings of the data:
 *
 * 1. The 34 evictions were not race data: they were the sequential sweep of the level load
 *    (34 blocks of a large streaming file, 4 MB at a time, 154 MB, each read once). Raising the cap from 32
 *    to 128 did not buy a single hit. What is needed is not storing that sweep (see SaveRange).
 * 2. The 4 MB floor did not see what repeats during a race, which is small: 62 distinct requests
 *    of 0.14 to 2.0 MB (24.7 MB in total), repeated 2 to 10 times each, almost all from
 *    a large streaming file. Simulated on the real trace: floor 4 MB -> 16.6 % hits and 10 ms; floor
 *    256 KB -> 52.7 % and 1,132 ms saved per race. Footprint with that floor: 56.6 MB, so 64 MB
 *    is the first cap with 0 evictions, and above it nothing is gained.
 *
 * Memory: it comes from the host heap (1,024 MB), not from the GPU heap. With ~506 MB for the guest
 * and the thread stacks, 64 MB leaves margin; 128 would not in the pessimistic case.
 */
// Port 533 (wwe2k14-nx v1.0.1; rex/filesystem/cache_id_rule.h): the caches' file id by the absolute path, not the path
// within the device (two packages' same names shared one id, and one's bytes answered the other's read).
REXCVAR_DEFINE_BOOL(io_cache_id_absolute, true, "Filesystem",
                    "The read caches key a file by its absolute path (its device's mount path included), so the same "
                    "name in two devices (every DLC package's catalog files) is two files. false: the path within the "
                    "device, as before (a read could be answered with another package's bytes)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_INT32(masseffect_io_ranges_mb, 64, "Filesystem",
                     "Cache of reads by exact range, total cap in MB (0 = off). 64 = the measured "
                     "footprint of a session (56.6 MB) without evictions; more buys nothing.");

// Floor, in KB. At 4 MB it left out everything that is reread during a race (0.14-2.0 MB).
REXCVAR_DEFINE_INT32(masseffect_io_ranges_min_kb, 256, "Filesystem",
                     "Only reads of this many KB or more are cached. 256 = the point where the simulation "
                     "stops gaining (with 128 evictions go up and hits go down).");

// Compatibility: the old cvar in MB. If a toml sets it to a value > 0, it overrides the KB one.
REXCVAR_DEFINE_INT32(masseffect_io_ranges_min_mb, 0, "Filesystem",
                     "OBSOLETE (build 131): use masseffect_io_ranges_min_kb. If it is > 0 it takes precedence over the KB one.");

// sasrt-nx (2026-11-09 night; SASRT's docked run mem12: 0 hits in 106
// lookups over 15 minutes, 61 MB of heap held): with no hit once this many MB have gone in, the cache empties and stops
// (the game reads from the SD as it would without it).
REXCVAR_DEFINE_INT32(rex_io_ranges_auto_off_mb, 128, "Filesystem",
                     "The range cache switches itself off (and frees its memory) when this many MB have gone in without "
                     "a single hit; 0 never");

// Per-entry ceiling: a single read cannot take more than this out of the total cap.
REXCVAR_DEFINE_INT32(masseffect_io_ranges_max_mb, 12, "Filesystem",
                     "No entry of the range cache exceeds this many MB.");

// nfsmw-nx (its SDK of 21-22/09, rebase 2026-12-02): this file came from NFSMW's SDK, where these were the nfsmw_io_*
// cvars; the base renamed them masseffect_io_*. The console toml still sets nfsmw_io_ventana_kb = 64 and
// nfsmw_io_ventanas_max = 128: each old name, when set (by the toml, the command line or at run time), overrides its
// masseffect_io_* one. Same defaults as the old SDK (and as the base's).
REXCVAR_DEFINE_INT32(nfsmw_io_ventana_kb, 256, "Filesystem",
                     "nfsmw-nx name of masseffect_io_window_kb, which it overrides when set: Read-ahead per file, in KB (0 = off).");
REXCVAR_DEFINE_INT32(nfsmw_io_ventanas_max, 16, "Filesystem",
                     "nfsmw-nx name of masseffect_io_windows_max, which it overrides when set: Maximum number of files with read-ahead at the same time.");
REXCVAR_DEFINE_INT32(nfsmw_io_trozo_mb, 4, "Filesystem",
                     "nfsmw-nx name of masseffect_io_chunk_mb, which it overrides when set: Splits large direct reads into pieces of this many MB (0 = in a single call).");
REXCVAR_DEFINE_INT32(nfsmw_io_cache_mb, 0, "Filesystem",
                     "nfsmw-nx name of masseffect_io_cache_mb, which it overrides when set: RAM cache of what was already read from disk, in MB (0 = off).");
REXCVAR_DEFINE_INT32(nfsmw_io_rangos_mb, 64, "Filesystem",
                     "nfsmw-nx name of masseffect_io_ranges_mb, which it overrides when set: Cache of reads by exact range, total cap in MB (0 = off).");
REXCVAR_DEFINE_INT32(nfsmw_io_rangos_min_kb, 256, "Filesystem",
                     "nfsmw-nx name of masseffect_io_ranges_min_kb, which it overrides when set: Only reads of this many KB or more are cached.");
REXCVAR_DEFINE_INT32(nfsmw_io_rangos_min_mb, 0, "Filesystem",
                     "nfsmw-nx name of masseffect_io_ranges_min_mb, which it overrides when set: OBSOLETE (build 131): use nfsmw_io_rangos_min_kb. If > 0 it takes precedence over the KB one.");
REXCVAR_DEFINE_INT32(nfsmw_io_rangos_max_mb, 12, "Filesystem",
                     "nfsmw-nx name of masseffect_io_ranges_max_mb, which it overrides when set: No entry of the range cache exceeds this many MB.");

namespace {
// The old name's value if anything set it, else the base one's. Once set, it stays the one read (no lookup).
int32_t NfsmwIoValue(int32_t base_value, int32_t old_value, const char* old_name, std::atomic<bool>& old_set) {
  if (old_set.load(std::memory_order_relaxed)) return old_value;
  if (rex::cvar::GetFlagSource(old_name) == rex::cvar::Source::kDefault) return base_value;
  old_set.store(true, std::memory_order_relaxed);
  return old_value;
}
}  // namespace
// One site's read: a static per site remembers that the old name was set.
#define NFSMW_IO_CVAR(base, old) \
  ([] { static std::atomic<bool> set{false}; return NfsmwIoValue(REXCVAR_GET(base), REXCVAR_GET(old), #old, set); }())

namespace rex::filesystem {

namespace {
std::atomic<uint64_t> g_hits{0};
std::atomic<uint64_t> g_filled{0};
std::atomic<uint64_t> g_direct{0};
std::atomic<uint64_t> g_bytes_ram{0};
std::atomic<int64_t> g_live_windows{0};

// Above this it does not pay off: the request is already large and the window would only add an extra copy.
constexpr size_t kSubmissionMaxFraction = 4;  // request <= window/4

/* The read cache by blocks (masseffect_io_cache_mb; rex/filesystem/block_read_cache.h, port 1017). */
std::mutex g_cache_ids_mutex;
std::unordered_map<std::string, uint32_t> g_cache_ids;  // path -> id, so the key is exact

// Stable id per path, assigned the first time it is opened. With it, the block key cannot
// collide between files (a 64-bit hash could, and a collision would serve another file's data).
uint32_t IdOfPath(const std::string& path) {
  std::lock_guard lock(g_cache_ids_mutex);
  const auto [it, new_value] = g_cache_ids.try_emplace(path, uint32_t(g_cache_ids.size() + 1));
  return it->second;
}

// Never destroyed: its thread may wait on it when the program ends.
BlockReadCache& Blocks() {
  static BlockReadCache* const cache = [] {
    auto* made = new BlockReadCache();
    made->Configure(size_t(std::max(0, int(NFSMW_IO_CVAR(masseffect_io_cache_mb, nfsmw_io_cache_mb)))) << 20,
                    size_t(std::clamp(int(REXCVAR_GET(masseffect_io_cache_block_kb)), 4, 4096)) << 10,
                    uint32_t(std::clamp(int(REXCVAR_GET(masseffect_io_cache_ahead)), 0, 8)));
    return made;
  }();
  return *cache;
}

// One piece of a read: at most masseffect_io_chunk_mb, as DirectRead.
bool ReadPiece(FileHandle* fh, uint64_t offset, uint8_t* out, size_t size, size_t* got) {
  const int32_t chunk_mb = NFSMW_IO_CVAR(masseffect_io_chunk_mb, nfsmw_io_trozo_mb);
  const size_t piece = chunk_mb > 0 ? std::min(size, size_t(chunk_mb) << 20) : size;
  return fh->Read(size_t(offset), out, piece, got);
}

// The thread that reads ahead (masseffect_io_cache_ahead), with handles of its own on the last files it read. Only files
// that are on the card as the game sees them: a packed one's own path holds other bytes (HostPathEntry::packed).
struct AheadFiles {
  std::mutex mutex;
  std::unordered_map<uint32_t, std::filesystem::path> paths;  // id -> host path
};
AheadFiles& AheadPaths() {
  static AheadFiles* const files = new AheadFiles();
  return *files;
}

void AheadThread() {
#if REX_PLATFORM_SWITCH
  RexSwitchSetCurrentThreadPriority(0x2C);  // before the game's own (0x3B): it waits for the card nearly all the time
#endif
  constexpr size_t kMostHandles = 4;
  std::vector<std::pair<uint32_t, std::unique_ptr<FileHandle>>> handles;  // the last used at the end
  std::vector<uint8_t> buffer;
  while (const auto next = Blocks().TakeAhead()) {
    auto it = std::find_if(handles.begin(), handles.end(), [&](const auto& h) { return h.first == next->id; });
    if (it != handles.end()) {
      std::rotate(it, it + 1, handles.end());
    } else {
      std::filesystem::path path;
      {
        std::lock_guard lock(AheadPaths().mutex);
        path = AheadPaths().paths[next->id];
      }
      if (handles.size() >= kMostHandles) {
        handles.erase(handles.begin());
      }
      handles.emplace_back(next->id, path.empty() ? nullptr : FileHandle::OpenExisting(path, FileAccess::kGenericRead));
    }
    FileHandle* const fh = handles.back().second.get();
    Blocks().ReadAhead(*next, buffer, [fh](uint64_t offset, uint8_t* out, size_t size, size_t* got) {
      return fh && ReadPiece(fh, offset, out, size, got);
    });
    if (!fh) {
      handles.pop_back();
    }
  }
}

bool StartAheadThread() {
  rex::thread::Thread::CreationParameters params;
  params.stack_size = 128 * 1024;
  static rex::thread::Thread* const thread = rex::thread::Thread::Create(params, AheadThread).release();  // never ends
  if (thread) {
    thread->set_name("rex io ahead");
  } else {
    REXFS_WARN("[io] no thread for the read-ahead (masseffect_io_cache_ahead): none");
  }
  return thread != nullptr;
}

/*
 * Serves the read from RAM, bringing from disk only the missing blocks (grouped, one read per
 * contiguous range). Returns false if it cannot: then the usual path answers and nothing that
 * matters has been touched.
 */
// (Port 1478: the caller asks masseffect_io_cache_mb, 0 by default, before the call.)
[[gnu::noinline]] bool ReadWithCache(FileHandle* fh, uint32_t id, bool ahead_ok, std::span<uint8_t> buffer, size_t byte_offset,
                                     size_t* out_bytes_read) {
  static const bool ahead = REXCVAR_GET(masseffect_io_cache_ahead) > 0 && StartAheadThread();
  if (ahead && ahead_ok) {
    std::lock_guard lock(AheadPaths().mutex);
    AheadPaths().paths.try_emplace(id, fh->path());
  }
  bool wants_ahead = false;
  if (!Blocks().Read(
          id, byte_offset, buffer, out_bytes_read,
          [fh](uint64_t offset, uint8_t* out, size_t size, size_t* got) { return ReadPiece(fh, offset, out, size, got); },
          ahead && ahead_ok, &wants_ahead)) {
    return false;
  }
  if (wants_ahead) {
    Blocks().WakeAhead();
  }
  static std::atomic<uint64_t> reads{0};
  if (reads.fetch_add(1, std::memory_order_relaxed) % 1000 == 999) {
    const auto s = Blocks().ReadStats();
    REXLOG_INFO("[io] RAM cache: {} blocks of {} KB ({} MB of {}), {} from RAM, {} reads of the card; {:.1f} MB served, "
                "{:.1f} read, {} blocks evicted; ahead: {} read, {} used, {} waited for, {} taken back{}",
                s.blocks, Blocks().block_bytes() >> 10, s.bytes >> 20, NFSMW_IO_CVAR(masseffect_io_cache_mb, nfsmw_io_cache_mb), s.hits,
                s.misses, double(s.bytes_served) / 1048576.0, double(s.bytes_read) / 1048576.0, s.evicted, s.ahead_stored,
                s.ahead_used, s.ahead_waited, s.ahead_taken_back, s.no_memory ? "; OUT OF MEMORY, off" : "");
  }
  return true;
}

/*
 * ================================================================================================
 * The exact-range cache. See masseffect_io_ranges_mb above.
 *
 * The table is a vector and is scanned in full. This is deliberate: it was sized for a 32 MB cap
 * and a 4 MB floor per entry, where at most eight entries fit and the linear search is eight
 * integer comparisons (the current 64 MB cap and 256 KB floor allow up to 256). A hash map would
 * only add a hash function, a rehash that invalidates references and a possible collision that
 * would serve another file's data.
 * ================================================================================================
 */
struct RangeEntry {
  uint32_t id = 0;               // file (stable id per path, the same as IdOfPath)
  uint64_t displacement = 0;   // where the read starts
  uint32_t request = 0;           // how much the game asked for: part of the key, not a detail
  // The bytes the disk returned. It can be shorter than `request` if the file ends earlier; it is
  // stored as is and returned as is, which is what the disk would have answered.
  std::shared_ptr<const std::vector<uint8_t>> data;
  uint64_t usage = 0;              // for the LRU
};

std::mutex g_ranges_mutex;
std::vector<RangeEntry> g_ranges;
uint64_t g_ranges_usage = 0;
uint64_t g_ranges_bytes = 0;
bool g_ranges_no_memory = false;  // turned itself off for lack of RAM: not retried
uint64_t g_ranges_stored = 0;     // sasrt-nx (2026-11-09 night): bytes that went in (rex_io_ranges_auto_off_mb)

// Counters. Atomic so the periodic summary can read them without taking the lock.
std::atomic<uint64_t> g_ranges_hits{0};
std::atomic<uint64_t> g_ranges_failures{0};
std::atomic<uint64_t> g_ranges_bytes_ram{0};
std::atomic<uint64_t> g_ranges_bytes_disk{0};
std::atomic<uint64_t> g_ranges_evictions{0};
std::atomic<uint64_t> g_ranges_inputs{0};
std::atomic<uint64_t> g_ranges_bytes_live{0};
// Why something is not cached. Without this the cache could not be tuned: the counter said how
// often it hit, but not whether the misses came from the floor, the ceiling or the load sweep.
std::atomic<uint64_t> g_low_ranges_floor{0};     // reads skipped for being too small
std::atomic<uint64_t> g_ranges_over_ceiling{0};    // skipped for being too large
std::atomic<uint64_t> g_sequential_ranges{0};   // rejected as part of the load sweep
std::atomic<uint64_t> g_sequential_ranges_mb{0};

// Last byte read for each file, to detect the sequential sweep. Guarded by g_ranges_mutex.
std::unordered_map<uint32_t, uint64_t> g_last_ranges_end;

// Port 1478 (host code round, 2026-12-27): what SaveRange (in two places) and TrimRangeCache each had a copy of. With g_ranges_mutex.
void NoteRangesHeld() {
  g_ranges_inputs.store(g_ranges.size(), std::memory_order_relaxed);
  g_ranges_bytes_live.store(g_ranges_bytes, std::memory_order_relaxed);
}
// The range cache emptied and off, for good; the MB it held.
[[gnu::cold, gnu::noinline]] uint64_t SwitchRangesOff() {
  const uint64_t had = g_ranges_bytes >> 20;
  g_ranges_no_memory = true;
  g_ranges.clear();
  g_ranges_bytes = 0;
  NoteRangesHeld();
  return had;
}
// The least recently used range taken out of the table (there is one; no two have the same `usage`, and the table has no order).
[[gnu::noinline]] std::shared_ptr<const std::vector<uint8_t>> TakeOldestRange() {
  RangeEntry* old = &g_ranges.front();
  for (RangeEntry& e : g_ranges) {
    if (e.usage < old->usage) old = &e;
  }
  std::shared_ptr<const std::vector<uint8_t>> data = std::move(old->data);
  g_ranges_bytes -= data->size();  // (an entry has its bytes from the lock it was made under)
  if (old != &g_ranges.back()) *old = std::move(g_ranges.back());
  g_ranges.pop_back();
  return data;
}

int64_t FloorBytes() {
  const int64_t old_mb = NFSMW_IO_CVAR(masseffect_io_ranges_min_mb, nfsmw_io_rangos_min_mb);
  if (old_mb > 0) {
    return old_mb * 1024 * 1024;  // an old toml sets it: honor it
  }
  return int64_t(NFSMW_IO_CVAR(masseffect_io_ranges_min_kb, nfsmw_io_rangos_min_kb)) * 1024;
}

// Does this read go into the cache? Only the size decides; the constructor already took care of
// the file being read-only when it gave (or did not give) it an id.
bool EligibleRange(size_t request) {
  const int64_t cap = int64_t(NFSMW_IO_CVAR(masseffect_io_ranges_mb, nfsmw_io_rangos_mb)) * 1024 * 1024;
  if (cap <= 0) {
    return false;
  }
  const int64_t ceiling = int64_t(NFSMW_IO_CVAR(masseffect_io_ranges_max_mb, nfsmw_io_rangos_max_mb)) * 1024 * 1024;
  if (int64_t(request) < FloorBytes()) {
    g_low_ranges_floor.fetch_add(1, std::memory_order_relaxed);
    return false;
  }
  if (int64_t(request) > ceiling || int64_t(request) > cap) {
    g_ranges_over_ceiling.fetch_add(1, std::memory_order_relaxed);
    return false;
  }
  return true;
}

/*
 * The level load sweep: large reads whose offset is exactly the end of the previous read of the
 * same file. Measured: 31 consecutive blocks of a large streaming file of exactly 4 MB, each read only once,
 * filled the LRU with garbage before the race started (the first hit came 100 s after the start).
 *
 * Bounded so as not to drop anything that is reread: it only counts as a sweep if the read is also
 * 4 MB or more. What the game rereads during a race is between 0.14 and 2.0 MB, so it never falls
 * here. The end of every eligible read is recorded (including the first read of the sweep, which
 * is stored: it is 1 block out of 31 and gets evicted on its own).
 */
constexpr uint64_t kMinSweep = uint64_t(4) << 20;

bool IsSweepAndNote(uint32_t id, uint64_t displacement, uint32_t request) {
  // Call with g_ranges_mutex held.
  auto it = g_last_ranges_end.find(id);
  const bool followed = it != g_last_ranges_end.end() && it->second == displacement;
  g_last_ranges_end[id] = displacement + request;
  return followed && request >= kMinSweep;
}

/*
 * Looks up the exact range. Returns the buffer, or nullptr if it was not there.
 *
 * It returns a shared_ptr on purpose: the caller releases the lock before copying the megabytes,
 * and while it copies another thread may evict this entry. With the shared_ptr that only removes
 * the entry from the table; the bytes stay alive until the last reader releases them.
 */
std::shared_ptr<const std::vector<uint8_t>> SearchRange(uint32_t id, uint64_t displacement,
                                                        uint32_t request) {
  std::lock_guard lock(g_ranges_mutex);
  for (auto& e : g_ranges) {
    if (e.id == id && e.displacement == displacement && e.request == request) {
      e.usage = ++g_ranges_usage;
      return e.data;
    }
  }
  return nullptr;
}

/*
 * Stores what the disk just returned. Called after the read, with the lock released for the whole
 * trip to the SD.
 *
 * The copy is done outside the lock: it is up to 12 MB of memcpy plus a heap allocation, and
 * neither has any reason to block another thread that only wants to look at the table.
 */
[[gnu::noinline]] void SaveRange(uint32_t id, uint64_t displacement, uint32_t request, const uint8_t* data,
                                 size_t bytes) {
  if (!bytes) {
    return;
  }
  {
    std::lock_guard lock(g_ranges_mutex);
    if (g_ranges_no_memory) {
      return;
    }
    // sasrt-nx (2026-11-09 night, rex_io_ranges_auto_off_mb): useless here: emptied and off (as for lack of RAM)
    static const uint64_t auto_off = uint64_t(std::max(0, int(REXCVAR_GET(rex_io_ranges_auto_off_mb)))) << 20;
    if (auto_off && g_ranges_stored >= auto_off && g_ranges_hits.load(std::memory_order_relaxed) == 0) {
      const uint64_t had = SwitchRangesOff();
      REXLOG_INFO("[io] range cache: no hit in {} MB stored, switched off ({} MB freed; rex_io_ranges_auto_off_mb)",
                  g_ranges_stored >> 20, had);
      return;
    }
    // The load sweep does not go in. Decided here, before copying the megabytes.
    if (IsSweepAndNote(id, displacement, request)) {
      g_sequential_ranges.fetch_add(1, std::memory_order_relaxed);
      g_sequential_ranges_mb.fetch_add(bytes, std::memory_order_relaxed);
      return;
    }
  }

  std::shared_ptr<std::vector<uint8_t>> copy;
  try {
    copy = std::make_shared<std::vector<uint8_t>>(data, data + bytes);
  } catch (const std::bad_alloc&) {
    // If the console does not have that RAM, the cache turns off and is not retried. The game keeps
    // reading from disk as usual: it can never bring the process down for lack of memory.
    uint64_t had = 0;
    {
      std::lock_guard lock(g_ranges_mutex);
      had = SwitchRangesOff();
    }
    REXLOG_WARN("[io] range cache: out of memory, switching it off (it was at {} MB). The game keeps reading "
                "from disk as before",
                had);
    return;
  }

  const size_t cap = size_t(NFSMW_IO_CVAR(masseffect_io_ranges_mb, nfsmw_io_rangos_mb)) * 1024u * 1024u;
  std::lock_guard lock(g_ranges_mutex);
  for (const auto& e : g_ranges) {
    if (e.id == id && e.displacement == displacement && e.request == request) {
      return;  // another thread asked for the same range and got there first: its copy is just as good
    }
  }
  RangeEntry& new_entry = g_ranges.emplace_back();
  new_entry.id = id;
  new_entry.displacement = displacement;
  new_entry.request = request;
  new_entry.data = std::move(copy);
  new_entry.usage = ++g_ranges_usage;
  g_ranges_bytes += bytes;
  g_ranges_stored += bytes;  // sasrt-nx (2026-11-09 night)

  // LRU: evict the oldest until it fits. The entry just added has the highest use count, so it is
  // never the one evicted.
  while (g_ranges_bytes > cap && g_ranges.size() > 1) {
    TakeOldestRange();
    g_ranges_evictions.fetch_add(1, std::memory_order_relaxed);
  }
  NoteRangesHeld();
}

// Port 1478: ReadSync's look into the range cache (SearchRange), for the large reads only.
[[gnu::noinline]] bool ReadFromRange(uint32_t id, size_t byte_offset, std::span<uint8_t> buffer, size_t* out_bytes_read) {
  // The lock only lasts as long as the table lookup; the memcpy happens outside it, and the
  // shared_ptr keeps the data alive even if another thread evicts this entry while we copy.
  const auto data = SearchRange(id, byte_offset, uint32_t(buffer.size()));
  if (!data) return false;
  const size_t n = std::min(data->size(), buffer.size());
  std::memcpy(buffer.data(), data->data(), n);
  *out_bytes_read = n;
  g_ranges_hits.fetch_add(1, std::memory_order_relaxed);
  g_ranges_bytes_ram.fetch_add(n, std::memory_order_relaxed);
  return true;
}

// masseffect_io_preload_verify: a read from the preload store compared with the card's bytes.
[[gnu::cold, gnu::noinline]] void VerifyRead(FileHandle* fh, uint32_t trace_tag, size_t byte_offset, std::span<const uint8_t> buffer,
                                             size_t bytes_read) {
  std::vector<uint8_t> check(buffer.size());
  size_t n = 0;
  const bool read = fh->Read(byte_offset, check.data(), buffer.size(), &n);
  startup_trace::ReportVerify(trace_tag, byte_offset, buffer.size(),
                              read && n == bytes_read && std::memcmp(check.data(), buffer.data(), n) == 0);
}
}  // namespace

uint64_t TrimRangeCache(uint64_t keep_bytes) {  // sasrt-nx (2026-11-09): host_path_file.h
  std::vector<std::shared_ptr<const std::vector<uint8_t>>> gone;  // freed outside the lock
  uint64_t freed = 0;
  {
    std::lock_guard lock(g_ranges_mutex);
    while (g_ranges_bytes > keep_bytes && !g_ranges.empty()) {
      gone.push_back(TakeOldestRange());
      freed += gone.back()->size();
    }
    NoteRangesHeld();
  }
  return freed;
}

StatsRanges ReadStatsRanges() {
  StatsRanges e;
  e.hits = g_ranges_hits.load(std::memory_order_relaxed);
  e.failures = g_ranges_failures.load(std::memory_order_relaxed);
  e.bytes_ram = g_ranges_bytes_ram.load(std::memory_order_relaxed);
  e.bytes_disk = g_ranges_bytes_disk.load(std::memory_order_relaxed);
  e.inputs = g_ranges_inputs.load(std::memory_order_relaxed);
  e.bytes_live = g_ranges_bytes_live.load(std::memory_order_relaxed);
  e.cap_drops = g_ranges_evictions.load(std::memory_order_relaxed);
  e.low_floor = g_low_ranges_floor.load(std::memory_order_relaxed);
  e.over_ceiling = g_ranges_over_ceiling.load(std::memory_order_relaxed);
  e.sequential = g_sequential_ranges.load(std::memory_order_relaxed);
  e.sequential_bytes = g_sequential_ranges_mb.load(std::memory_order_relaxed);
  e.floor_kb = uint64_t(FloorBytes() / 1024);
  const int32_t cap = NFSMW_IO_CVAR(masseffect_io_ranges_mb, nfsmw_io_rangos_mb);
  e.cap_mb = cap > 0 ? uint64_t(cap) : 0;
  {
    std::lock_guard lock(g_ranges_mutex);
    e.no_memory = g_ranges_no_memory;
  }
  return e;
}

StatsWindow ReadStatsWindow() {
  StatsWindow e;
  e.hits = g_hits.load(std::memory_order_relaxed);
  e.filled = g_filled.load(std::memory_order_relaxed);
  e.direct = g_direct.load(std::memory_order_relaxed);
  e.bytes_ram = g_bytes_ram.load(std::memory_order_relaxed);
  int64_t live = g_live_windows.load(std::memory_order_relaxed);
  e.live_windows = live > 0 ? static_cast<uint64_t>(live) : 0;
  return e;
}

HostPathFile::HostPathFile(uint32_t file_access, HostPathEntry* entry,
                           std::unique_ptr<rex::filesystem::FileHandle> file_handle)
    : File(file_access, entry), file_handle_(std::move(file_handle)) {
  // The window is decided once, at open time. Conditions: there is a handle (it is not a directory),
  // the device is read-only, the file was not opened for writing and the cvar allows it.
  int32_t kb = NFSMW_IO_CVAR(masseffect_io_window_kb, nfsmw_io_ventana_kb);
  const bool wants_write =
      (file_access & (FileAccess::kGenericWrite | FileAccess::kFileWriteData |
                      FileAccess::kFileAppendData | FileAccess::kGenericAll)) != 0;
  // Port 620 (fnv_io_bink_read_ahead): a Bink movie's window at least 512 KB.
  static const bool bink_read_ahead = REXCVAR_GET(fnv_io_bink_read_ahead);
  if (bink_read_ahead && kb > 0 && kb < 512 && file_handle_ && entry && entry->is_read_only() && !wants_write) {
    const auto& name = entry->name();
    if (name.size() >= 4 && rex::string::compare_case(name.c_str() + name.size() - 4, ".bik") == 0) {
      kb = 512;
    }
  }
  /*
   * The RAM cache, with the same conditions as the window except that it has its own cvar. The id
   * is requested once, at open time, so the path map is not touched on every read.
   *
   * The same id serves both caches, the block one (off) and the range one. That the device is
   * read-only and the file was not opened for writing is checked here and only here: that is why
   * neither cache can ever touch a save or a profile, where the bytes change underneath us and
   * serving a stale copy would mean a corrupt save.
   */
  if (file_handle_ && entry && entry->is_read_only() && !wants_write &&
      (NFSMW_IO_CVAR(masseffect_io_cache_mb, nfsmw_io_cache_mb) > 0 || NFSMW_IO_CVAR(masseffect_io_ranges_mb, nfsmw_io_rangos_mb) > 0)) {
    // Port 533 (wwe2k14-nx, 2026-11-20): the absolute path, mount path included (io_cache_id_absolute).
    static const bool absolute = REXCVAR_GET(io_cache_id_absolute);
    cache_id_ = IdOfPath(::rex::filesystem::CacheIdKey(absolute, entry->path(), entry->absolute_path()));
  }
  // Startup trace / preload (startup_trace.cpp): same read-only condition, so saves and profiles
  // are never recorded or served from the preload store.
  if (file_handle_ && entry && entry->is_read_only() && !wants_write) {
    trace_tag_ = startup_trace::OnOpen(static_cast<HostPathDevice*>(entry->device()), entry->path());
  }
  if (file_handle_ && kb > 0 && entry && entry->is_read_only() && !wants_write) {
    const int64_t max = NFSMW_IO_CVAR(masseffect_io_windows_max, nfsmw_io_ventanas_max);
    if (g_live_windows.fetch_add(1, std::memory_order_relaxed) < max) {
      window_size_ = static_cast<size_t>(kb) * 1024u;
      active_window_ = true;
      counted_window_ = true;
    } else {
      g_live_windows.fetch_sub(1, std::memory_order_relaxed);
    }
  }
}

HostPathFile::~HostPathFile() {
  if (counted_window_) {
    g_live_windows.fetch_sub(1, std::memory_order_relaxed);
  }
  // culdcept-nx (2026-11-20, filesystem_keep_open): a read-only open of a read-only device leaves its handle parked for
  // the next open of the same file (HostPathEntry::Park).
  const bool wants_write =
      (file_access() & (FileAccess::kGenericWrite | FileAccess::kFileWriteData |
                        FileAccess::kFileAppendData | FileAccess::kGenericAll)) != 0;
  if (file_handle_ && entry() && entry()->is_read_only() && !wants_write) {
    static_cast<HostPathEntry*>(entry())->Park(std::move(file_handle_));
  }
}

void HostPathFile::Destroy() {
  // renut-ultimate (2026-11-20, port 203): sims3-nx (github.com/Zumoly/sims3-nx, GPL-3.0, v0.1.1). Nothing acted on FileDispositionInformation's delete flag
  // (xboxkrnl_io_info.cpp records it on the entry), so a file a game marks for deletion stayed: The Sims 3 deletes a
  // marker when a save is complete, and every save loaded as corrupt. Horizon cannot delete an open file, so this
  // runs after the handle is closed; with another handle still open the delete fails, and that handle's close tries
  // again.
  rex::filesystem::Entry* const closing = entry();
  const bool remove = closing && closing->delete_on_close();
  delete this;
  if (remove) closing->Delete();
}

// fsync on POSIX, FlushFileBuffers on Windows. Called by NtFlushBuffersFile, which the game uses right
// after saving; without it, the save could be left half written on the SD if the game was closed
// right afterwards.
X_STATUS HostPathFile::Flush() {
  if (!file_handle_) {
    return X_STATUS_SUCCESS;
  }
  file_handle_->Flush();
  return X_STATUS_SUCCESS;
}

/*
 * Horizon's file system refuses to rename a file that is still open, and games rename through the
 * open handle: Mass Effect writes Save_GamerProfile_*.tmp and renames it to GamerProfile.sav before
 * closing it. Measured on the console: "RenameEntryInternal: failed to rename ... .tmp to
 * GamerProfile.sav", then the game deleted the .tmp and the profile was never saved. On Switch the
 * host handle is closed around the rename and reopened on the new path with the same access.
 */
X_STATUS HostPathFile::Rename(const std::filesystem::path& file_path, bool replace_existing) {
#if REX_PLATFORM_SWITCH
  if (file_handle_) {
    file_handle_.reset();
    const X_STATUS status = entry()->Rename(file_path, replace_existing);
    auto* host_entry = static_cast<HostPathEntry*>(entry());
    file_handle_ = rex::filesystem::FileHandle::OpenExisting(
        host_entry->host_path(), file_access(),
        static_cast<HostPathDevice*>(host_entry->device())->allow_share_delete());
    if (!file_handle_) {
      REXFS_ERROR("HostPathFile::Rename: could not reopen '{}' after rename",
                  rex::path_to_utf8(host_entry->host_path()));
    }
    return status;
  }
#endif
  return entry()->Rename(file_path, replace_existing);
}

[[gnu::cold, gnu::noinline]] void HostPathFile::DropWindow() {
  active_window_ = false;
  window_bytes_ = 0;
  window_.clear();
  window_.shrink_to_fit();
}

bool HostPathFile::FillWindow(size_t byte_offset, size_t request, std::span<uint8_t> buffer,
                                   size_t* out_bytes_read, X_STATUS* out_status) {
  if (window_.size() != window_size_) {
    window_.resize(window_size_);
  }

  size_t read = 0;
  ++filled_window_;
  g_filled.fetch_add(1, std::memory_order_relaxed);
  if (!file_handle_->Read(byte_offset, window_.data(), window_size_, &read)) {
    // Real error. The window is turned off and the normal path answers.
    DropWindow();
    return false;
  }

  // What was read is valid whether or not it covers the request: they are real bytes of the file and
  // the file is read-only.
  window_start_ = byte_offset;
  window_bytes_ = read;

  if (read < request) {
    /*
     * The window does not cover the request. It can be the end of the file (and then the direct read
     * will return the same) or a short read from the file system, which cannot be told apart here. In
     * both cases the answer that cannot be wrong is the usual one: reply with the direct read. If this
     * happens several times in a row, the file system is truncating large reads, and the window would
     * only add an extra trip per read: it is turned off for this file.
     */
    if (++short_window_ >= 4) {
      DropWindow();
    }
    return false;
  }
  short_window_ = 0;

  std::memcpy(buffer.data(), window_.data(), request);
  *out_bytes_read = request;
  *out_status = X_STATUS_SUCCESS;
  g_bytes_ram.fetch_add(request, std::memory_order_relaxed);
  return true;
}

/*
 * The direct read, split into pieces. See masseffect_io_chunk_mb above.
 *
 * It must return exactly the same as a single pread in every case the game can see: success with
 * whatever count results, and X_STATUS_END_OF_FILE only if the first call really fails.
 */
X_STATUS HostPathFile::DirectRead(std::span<uint8_t> buffer, size_t byte_offset,
                                   size_t* out_bytes_read) {
  const size_t request = buffer.size();
  const int32_t chunk_mb = NFSMW_IO_CVAR(masseffect_io_chunk_mb, nfsmw_io_trozo_mb);
  const size_t chunk = chunk_mb > 0 ? static_cast<size_t>(chunk_mb) * 1024u * 1024u : 0;

  if (!chunk || request <= chunk) {
    if (file_handle_->Read(byte_offset, buffer.data(), request, out_bytes_read)) {
      return X_STATUS_SUCCESS;
    }
    *out_bytes_read = 0;
    return X_STATUS_END_OF_FILE;
  }

  size_t total = 0;
  while (total < request) {
    const size_t n = std::min(chunk, request - total);
    size_t read = 0;
    if (!file_handle_->Read(byte_offset + total, buffer.data() + total, n, &read)) {
      // Real error. If there were already good bytes they are delivered; if not, it is the usual failure.
      if (total == 0) {
        *out_bytes_read = 0;
        return X_STATUS_END_OF_FILE;
      }
      break;
    }
    if (read == 0) {
      // End of file. A short but non-empty piece does not stop the loop: it asks again from where it
      // stopped, which is better than a single pread (that returned the short read and nothing more).
      break;
    }
    total += read;
  }

  *out_bytes_read = total;
  return X_STATUS_SUCCESS;
}

X_STATUS HostPathFile::ReadSync(std::span<uint8_t> buffer, size_t byte_offset,
                                size_t* out_bytes_read) {
  // No handle means a directory (see HostPathEntry::Open). A directory is enumerated, not read.
  if (!file_handle_) {
    return X_STATUS_FILE_IS_A_DIRECTORY;
  }
  if (!(file_access_ & (FileAccess::kGenericRead | FileAccess::kFileReadData))) {
    return X_STATUS_ACCESS_DENIED;
  }

  const size_t request = buffer.size();
  // Records the read (record mode) or serves it from the preload store (preload mode).
  if (trace_tag_ && startup_trace::OnRead(trace_tag_, byte_offset, buffer, out_bytes_read)) {
    if (startup_trace::VerifyEnabled()) [[unlikely]] VerifyRead(file_handle_.get(), trace_tag_, byte_offset, buffer, *out_bytes_read);
    return X_STATUS_SUCCESS;
  }
  if (active_window_ && request && request <= window_size_ / kSubmissionMaxFraction) {
    // The request falls entirely within what is already in RAM.
    if (window_bytes_ && byte_offset >= window_start_ &&
        byte_offset + request <= window_start_ + window_bytes_) {
      std::memcpy(buffer.data(), window_.data() + (byte_offset - window_start_), request);
      *out_bytes_read = request;
      ++window_hits_;
      g_hits.fetch_add(1, std::memory_order_relaxed);
      g_bytes_ram.fetch_add(request, std::memory_order_relaxed);
      return X_STATUS_SUCCESS;
    }

    X_STATUS state = X_STATUS_SUCCESS;
    const bool served = FillWindow(byte_offset, request, buffer, out_bytes_read, &state);

    /*
     * Audit. Each fill is a 256 KB read from the SD that only pays off if hits follow. If after
     * 8 fills this file has not given at least one hit per fill, the game is not reading it
     * sequentially and the window is pure cost: it is turned off for this file. This prevents a
     * repeat of the measured case where 4.1 MB of SD reads served 0.3 MB without anyone noticing.
     */
    if (active_window_ && filled_window_ >= 8 && window_hits_ < filled_window_) {
      DropWindow();
    }

    if (served) {
      return state;
    }
    // If it could not, it falls through to the usual path below.
  }

  /*
   * The exact-range cache, before going to disk. See masseffect_io_ranges_mb.
   *
   * It is the only thing between the game and the SD for large reads: the zone pack that the game
   * releases on leaving and asks for again on entering, byte for byte, at the same place and with
   * the same size. Those rereads are the ones that block for 11 to 140 ms in the middle of a lap.
   */
  const bool eligible_range = cache_id_ && EligibleRange(request);
  if (eligible_range && ReadFromRange(cache_id_, byte_offset, buffer, out_bytes_read)) {
    return X_STATUS_SUCCESS;
  }

  // The RAM cache, before going to disk. See masseffect_io_cache_mb: the game rereads the same data every
  // lap, and those reads are what make a facade take a while to get its proper texture.
  if (cache_id_ && request && NFSMW_IO_CVAR(masseffect_io_cache_mb, nfsmw_io_cache_mb) > 0) [[unlikely]] {
    size_t read = 0;
    const bool plain = !static_cast<HostPathEntry*>(entry())->packed();  // port 1017: only such a file is read ahead
    if (ReadWithCache(file_handle_.get(), cache_id_, plain, buffer, byte_offset, &read)) {
      *out_bytes_read = read;
      return X_STATUS_SUCCESS;
    }
  }

  g_direct.fetch_add(1, std::memory_order_relaxed);
  const X_STATUS state = DirectRead(buffer, byte_offset, out_bytes_read);

  /*
   * And here what just arrived is stored. None of this happens with a shared lock held: the read
   * above has already finished. That exact mistake (a mutex held inside the pread) is what
   * made the block cache block the other threads without showing in any counter (until port 1017).
   */
  if (eligible_range && state == X_STATUS_SUCCESS && *out_bytes_read) {
    g_ranges_failures.fetch_add(1, std::memory_order_relaxed);
    g_ranges_bytes_disk.fetch_add(*out_bytes_read, std::memory_order_relaxed);
    SaveRange(cache_id_, byte_offset, uint32_t(request), buffer.data(), *out_bytes_read);
  }
  return state;
}

X_STATUS HostPathFile::WriteSync(std::span<const uint8_t> buffer, size_t byte_offset,
                                 size_t* out_bytes_written) {
  if (!file_handle_) {
    return X_STATUS_FILE_IS_A_DIRECTORY;
  }
  if (!(file_access_ &
        (FileAccess::kGenericWrite | FileAccess::kFileWriteData | FileAccess::kFileAppendData))) {
    return X_STATUS_ACCESS_DENIED;
  }

  // Safety belt: a file being written cannot have a window. It should never get here with one (it is
  // only enabled on read-only devices and without write access), but if it did, the window is dropped.
  active_window_ = false;
  window_bytes_ = 0;

  if (file_handle_->Write(byte_offset, buffer.data(), buffer.size(), out_bytes_written)) {
    // Port 894: only a write that passes the cached end asks the disk (the entry's own stat; a rewrite in place costs
    // nothing); no entry or no byte count, nothing.
    if (entry_ && out_bytes_written && REXCVAR_GET(host_file_size_update_on_write) &&
        uint64_t(byte_offset) + uint64_t(*out_bytes_written) > uint64_t(entry_->size())) {
      entry_->update();
    }
    return X_STATUS_SUCCESS;
  } else {
    return X_STATUS_END_OF_FILE;
  }
}

X_STATUS HostPathFile::SetLength(size_t length) {
  if (!file_handle_) {
    return X_STATUS_FILE_IS_A_DIRECTORY;
  }
  if (!(file_access_ & (FileAccess::kGenericWrite | FileAccess::kFileWriteData))) {
    return X_STATUS_ACCESS_DENIED;
  }

  active_window_ = false;
  window_bytes_ = 0;

  if (file_handle_->SetLength(length)) {
    return X_STATUS_SUCCESS;
  } else {
    return X_STATUS_END_OF_FILE;
  }
}

}  // namespace rex::filesystem
