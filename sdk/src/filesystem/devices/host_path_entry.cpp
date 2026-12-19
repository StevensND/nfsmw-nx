/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2020 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#include <rex/filesystem/devices/host_path_entry.h>

#include <cctype>
#include <string>
#include <utility>
#include <vector>
#include <rex/filesystem/devices/host_path_file.h>
#include "startup_trace.h"

#include <rex/filesystem.h>
#include <rex/filesystem/device.h>
#include <rex/filesystem/devices/host_path_device.h>
#include <rex/filesystem/lz4_blocks.h>
#include <rex/filesystem/opus_pcm.h>
#include <rex/filesystem/sfd_hevc.h>
#include <rex/filesystem/xmo.h>  // culdcept-nx / sasrt-nx (2026-11-21)
#include <rex/logging.h>
#include <rex/math.h>
#include <rex/memory/mapped_memory.h>
#include <rex/string.h>
#include <rex/cvar.h>

#include <algorithm>
#include <atomic>
#include <list>
#include <mutex>

/*
 * culdcept-nx (2026-11-20): keep the game's data files open (HostPathEntry::Park). The console profile of a board
 * replay (out/console_runs/prof1) had 18 % of the game thread's slow frames in file-system requests: Culdcept Saga
 * reopens DATA00.RSP, its layout*.RSL and se_*.xma banks every few seconds, and each open on Horizon is _fsFsOpenCommon
 * plus fsFsGetFileTimeStampRaw (inside fsdev_open) and each close _fsObjectClose, 4-5 ms an open on average, the worst
 * over 100 ms. Only read-only opens of a read-only device are kept (the game data, never a save). A handle is just a
 * descriptor read with pread at an offset, so a reused one returns the same bytes as a fresh one.
 */
REXCVAR_DEFINE_BOOL(filesystem_keep_open, true, "Filesystem",
                    "Keep the host handles of read-only game files open after the guest closes them and reuse "
                    "them on the next open (no open, timestamp or close request to the file system).");
REXCVAR_DEFINE_INT32(filesystem_keep_open_max, 32, "Filesystem",
                     "How many closed read-only handles stay open at most (the oldest is closed beyond it).");

#if REX_PLATFORM_SWITCH
namespace rex::filesystem {
bool TruncateOpenFile(const std::filesystem::path& path);  // core/filesystem_posix.cpp (port 203)
}
#endif

namespace rex::filesystem {

namespace {

struct ParkedHandle {
  const HostPathEntry* entry;
  std::unique_ptr<FileHandle> handle;
};

// Never destroyed: a device torn down during static destruction at exit still finds them.
struct Parked {
  std::mutex mutex;
  std::list<ParkedHandle> list;  // newest first
};
Parked& P() {
  static Parked* p = new Parked();
  return *p;
}
std::atomic<uint64_t> g_keep_reused{0};
std::atomic<uint64_t> g_keep_parked{0};
std::atomic<uint64_t> g_keep_evicted{0};
std::atomic<uint64_t> g_keep_restats_skipped{0};
std::atomic<uint64_t> g_keep_retries{0};

// Closes every parked handle; how many there were.
size_t DropAllParked() {
  std::list<ParkedHandle> all;  // closed after the lock is let go
  {
    std::lock_guard lock(P().mutex);
    all.swap(P().list);
  }
  return all.size();
}

}  // namespace

StatsKeepOpen ReadStatsKeepOpen() {
  StatsKeepOpen s;
  s.reused = g_keep_reused.load(std::memory_order_relaxed);
  s.parked = g_keep_parked.load(std::memory_order_relaxed);
  s.evicted = g_keep_evicted.load(std::memory_order_relaxed);
  s.restats_skipped = g_keep_restats_skipped.load(std::memory_order_relaxed);
  std::lock_guard lock(P().mutex);
  s.live = P().list.size();
  return s;
}

void NoteRestatSkipped() {
  g_keep_restats_skipped.fetch_add(1, std::memory_order_relaxed);
}

std::unique_ptr<FileHandle> HostPathEntry::TakeParked() {
  std::lock_guard lock(P().mutex);
  for (auto it = P().list.begin(); it != P().list.end(); ++it) {
    if (it->entry == this) {
      auto handle = std::move(it->handle);
      P().list.erase(it);
      g_keep_reused.fetch_add(1, std::memory_order_relaxed);
      return handle;
    }
  }
  return nullptr;
}

void HostPathEntry::Park(std::unique_ptr<FileHandle> handle) {
  static const bool keep = REXCVAR_GET(filesystem_keep_open);
  static const size_t keep_max = size_t(std::max(0, int(REXCVAR_GET(filesystem_keep_open_max))));
  if (!handle || !keep || !keep_max) {
    return;  // closed here
  }
  std::unique_ptr<FileHandle> evicted;  // closed after the lock is let go (declared first, destroyed last)
  std::lock_guard lock(P().mutex);
  P().list.push_front(ParkedHandle{this, std::move(handle)});
  g_keep_parked.fetch_add(1, std::memory_order_relaxed);
  if (P().list.size() > keep_max) {
    evicted = std::move(P().list.back().handle);
    P().list.pop_back();
    g_keep_evicted.fetch_add(1, std::memory_order_relaxed);
  }
}

HostPathEntry::HostPathEntry(Device* device, Entry* parent, const std::string_view path,
                             const std::filesystem::path& host_path)
    : Entry(device, parent, path), host_path_(host_path) {}

HostPathEntry::~HostPathEntry() {
  std::list<ParkedHandle> mine;  // closed after the lock is let go (declared first, destroyed last)
  std::lock_guard lock(P().mutex);
  for (auto it = P().list.begin(); it != P().list.end();) {
    auto next = std::next(it);
    if (it->entry == this) {
      mine.splice(mine.end(), P().list, it);
    }
    it = next;
  }
}

// Port 693 (Street12-NX v0.91.0, 2026-12-05; GPL-3.0): a game file served from another host file (the app's patched copy
// of it, made from the game's own: FIFA Street's text with the Switch's names). Set before the VFS is mounted, read when
// its entries are made (a later call changes only entries made after it). Nothing changes until an app sets one.
REXCVAR_DEFINE_BOOL(host_file_overrides, true, "Filesystem",
                    "A game file an app named in SetHostFileOverride is served from the replacement host file (the size "
                    "of the replacement, a plain file). false: every file is its own, as before. Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace {
std::vector<std::pair<std::string, std::filesystem::path>>& HostFileOverrides() {
  static std::vector<std::pair<std::string, std::filesystem::path>> overrides;
  return overrides;
}
}  // namespace

void SetHostFileOverride(const std::string& suffix, const std::filesystem::path& replacement) {
  // An empty suffix would match every file, an empty replacement none: both refused.
  if (suffix.empty() || replacement.empty()) {
    REXFS_WARN("SetHostFileOverride: an empty suffix or replacement; not set");
    return;
  }
  std::string key = suffix;
  for (char& c : key) c = char(std::tolower(static_cast<unsigned char>(c)));
  HostFileOverrides().emplace_back(std::move(key), replacement);
}

HostPathEntry* HostPathEntry::Create(Device* device, Entry* parent,
                                     const std::filesystem::path& full_path,
                                     rex::filesystem::FileInfo file_info, const IndexHint* hint) {
  std::string name = rex::path_to_utf8(file_info.name);
  // Port 264: from the VFS index, the full scan's decisions are taken as they are (below), with no SD access here.
  const bool scan = hint == nullptr;
  const uint64_t disk_size = file_info.total_size;
  /*
   * rr6-nx (2026-11-10): NAME.lz4b is the game's NAME (rex/filesystem/lz4_blocks.h), with the size of the file it
   * holds, unless a plain NAME lies next to it (an install extracted over an older one): the plain file wins and the
   * .lz4b stays an ordinary file the game never asks for.
   */
  bool lz4_blocks = false;
  uint64_t lz4_size = 0;
  // rr6-nx (2026-11-21): NAME.hevc.lz4b (rex/filesystem/sfd_hevc.h, a .hevc movie stored as ZXC blocks) is the game's
  // NAME as NAME.hevc is, unless a plain NAME lies next to it; OpenSfdHevc reads it through OpenLz4Blocks.
  const bool packed_hevc_name =
      scan && file_info.type == rex::filesystem::FileInfo::Type::kFile && HasLz4BlocksSuffix(name) &&
      HasSfdHevcSuffix(std::string_view(name).substr(0, name.size() - kLz4BlocksSuffix.size()));
  bool packed_hevc = false;
  uint64_t packed_hevc_size = 0;
  if (packed_hevc_name) {
    std::filesystem::path plain = full_path;
    plain.replace_extension();  // NAME.hevc
    plain.replace_extension();  // NAME
    rex::filesystem::FileInfo plain_info;
    if (rex::filesystem::GetInfo(plain, &plain_info)) {
      REXFS_WARN("{} and {} are both in the game folder: the plain file is used (delete one of them)",
                 rex::path_to_utf8(plain), rex::path_to_utf8(full_path));
    } else if (ReadSfdHevcSize(full_path, &packed_hevc_size)) {
      packed_hevc = true;
      name.resize(name.size() - kPackedSfdHevcSuffix.size());
    } else {
      REXFS_WARN("{} is not a valid packed .hevc movie: left as it is", rex::path_to_utf8(full_path));
    }
  }
  // sasrt-nx (2026-11-21): NAME.xmop.lz4b (rex/filesystem/xmo.h, a .xmop package stored as ZXC blocks) the same way.
  const bool packed_xmop_name =
      scan && file_info.type == rex::filesystem::FileInfo::Type::kFile && HasLz4BlocksSuffix(name) &&
      HasXmopSuffix(std::string_view(name).substr(0, name.size() - kLz4BlocksSuffix.size()));
  bool packed_xmop = false;
  uint64_t packed_xmop_size = 0;
  if (packed_xmop_name) {
    std::filesystem::path plain = full_path;
    plain.replace_extension();  // NAME.xmop
    plain.replace_extension();  // NAME
    rex::filesystem::FileInfo plain_info;
    if (rex::filesystem::GetInfo(plain, &plain_info)) {
      REXFS_WARN("{} and {} are both in the game folder: the plain file is used (delete one of them)",
                 rex::path_to_utf8(plain), rex::path_to_utf8(full_path));
    } else if (ReadXmopSize(full_path, &packed_xmop_size)) {
      packed_xmop = true;
      name.resize(name.size() - kXmopSuffix.size() - kLz4BlocksSuffix.size());
    } else {
      REXFS_WARN("{} is not a valid packed .xmop package: left as it is", rex::path_to_utf8(full_path));
    }
  }
  if (scan && !packed_hevc_name && !packed_xmop_name && file_info.type == rex::filesystem::FileInfo::Type::kFile &&
      HasLz4BlocksSuffix(name)) {
    std::filesystem::path plain = full_path;
    plain.replace_extension();
    rex::filesystem::FileInfo plain_info;
    if (rex::filesystem::GetInfo(plain, &plain_info)) {
      REXFS_WARN("{} and {} are both in the game folder: the plain file is used (delete one of them)",
                 rex::path_to_utf8(plain), rex::path_to_utf8(full_path));
    } else if (ReadLz4BlocksSize(full_path, &lz4_size)) {
      lz4_blocks = true;
      name.resize(name.size() - kLz4BlocksSuffix.size());
    } else {
      REXFS_WARN("{} is not a valid .lz4b file: left as it is", rex::path_to_utf8(full_path));
    }
  }
  // culdcept-nx (2026-11-20): NAME.xmo (rex/filesystem/xmo.h, an XMA file whose frames are Opus) the same way; sasrt-nx
  // (2026-11-21): and NAME.xmop (a Wwise package whose XMA2 sounds are Opus).
  bool xmo = false, xmop = false;
  if (scan && file_info.type == rex::filesystem::FileInfo::Type::kFile &&
      (HasXmoSuffix(name) || HasXmopSuffix(name))) {
    const bool pack = HasXmopSuffix(name);
    std::filesystem::path plain = full_path;
    plain.replace_extension();
    rex::filesystem::FileInfo plain_info;
    if (rex::filesystem::GetInfo(plain, &plain_info)) {
      REXFS_WARN("{} and {} are both in the game folder: the plain file is used (delete one of them)",
                 rex::path_to_utf8(plain), rex::path_to_utf8(full_path));
    } else if (pack ? ReadXmopSize(full_path, &lz4_size) : ReadXmoSize(full_path, &lz4_size)) {
      (pack ? xmop : xmo) = true;
      name.resize(name.size() - (pack ? kXmopSuffix : kXmoSuffix).size());
    } else {
      REXFS_WARN("{} is not a valid {} file: left as it is", rex::path_to_utf8(full_path), pack ? ".xmop" : ".xmo");
    }
  }
  // rr6-nx (2026-11-21): NAME.opcm (rex/filesystem/opus_pcm.h, the music as Opus) the same way.
  bool opus_pcm = false;
  if (scan && file_info.type == rex::filesystem::FileInfo::Type::kFile && HasOpusPcmSuffix(name)) {
    std::filesystem::path plain = full_path;
    plain.replace_extension();
    rex::filesystem::FileInfo plain_info;
    if (rex::filesystem::GetInfo(plain, &plain_info)) {
      REXFS_WARN("{} and {} are both in the game folder: the plain file is used (delete one of them)",
                 rex::path_to_utf8(plain), rex::path_to_utf8(full_path));
    } else if (ReadOpusPcmSize(full_path, &lz4_size)) {
      opus_pcm = true;
      name.resize(name.size() - kOpusPcmSuffix.size());
    } else {
      REXFS_WARN("{} is not a valid .opcm file: left as it is", rex::path_to_utf8(full_path));
    }
  }
  // rr6-nx (2026-11-21): NAME.hevc (rex/filesystem/sfd_hevc.h, a movie as H.265) the same way.
  bool sfd_hevc = false;
  if (scan && file_info.type == rex::filesystem::FileInfo::Type::kFile && HasSfdHevcSuffix(name)) {
    std::filesystem::path plain = full_path;
    plain.replace_extension();
    rex::filesystem::FileInfo plain_info;
    if (rex::filesystem::GetInfo(plain, &plain_info)) {
      REXFS_WARN("{} and {} are both in the game folder: the plain file is used (delete one of them)",
                 rex::path_to_utf8(plain), rex::path_to_utf8(full_path));
    } else if (ReadSfdHevcSize(full_path, &lz4_size)) {
      sfd_hevc = true;
      name.resize(name.size() - kSfdHevcSuffix.size());
    } else {
      REXFS_WARN("{} is not a valid .hevc movie: left as it is", rex::path_to_utf8(full_path));
    }
  }
  if (packed_hevc) {
    sfd_hevc = true;
    lz4_size = packed_hevc_size;
  }
  if (packed_xmop) {
    xmop = true;
    lz4_size = packed_xmop_size;
  }
  if (hint && hint->kinds && file_info.type == rex::filesystem::FileInfo::Type::kFile) {
    lz4_blocks = (hint->kinds & kIndexLz4Blocks) != 0;
    xmo = (hint->kinds & kIndexXmo) != 0;
    xmop = (hint->kinds & kIndexXmop) != 0;
    opus_pcm = (hint->kinds & kIndexOpusPcm) != 0;
    sfd_hevc = (hint->kinds & kIndexSfdHevc) != 0;
    lz4_size = hint->size;
    name = hint->guest_name;
  }
  std::filesystem::path host_path = full_path;
  static const bool overrides_on = REXCVAR_GET(host_file_overrides);
  if (overrides_on && !HostFileOverrides().empty() && file_info.type == rex::filesystem::FileInfo::Type::kFile) {
    std::string generic = full_path.generic_string();
    for (char& c : generic) c = char(std::tolower(static_cast<unsigned char>(c)));
    for (const auto& [suffix, replacement] : HostFileOverrides()) {
      rex::filesystem::FileInfo info;
      if (generic.size() < suffix.size() || generic.compare(generic.size() - suffix.size(), suffix.size(), suffix) != 0)
        continue;
      // Audit: a suffix that does not begin with '/' must start at a path component ("locale.big" is not "xlocale.big").
      if (suffix.front() != '/' && generic.size() > suffix.size() && generic[generic.size() - suffix.size() - 1] != '/')
        continue;
      if (!rex::filesystem::GetInfo(replacement, &info))
        continue;
      host_path = replacement;
      file_info.total_size = info.total_size;
      lz4_blocks = xmo = xmop = opus_pcm = sfd_hevc = false;
      REXFS_INFO("{} is served from {}", rex::path_to_utf8(full_path), rex::path_to_utf8(replacement));
      break;
    }
  }
  auto path = rex::string::utf8_join_guest_paths(parent->path(), name);
  auto entry = new HostPathEntry(device, parent, path, host_path);
  entry->lz4_blocks_ = lz4_blocks;
  entry->xmo_ = xmo;
  entry->xmop_ = xmop;
  entry->opus_pcm_ = opus_pcm;
  entry->sfd_hevc_ = sfd_hevc;
  entry->disk_size_ = disk_size;
  if (lz4_blocks || xmo || xmop || opus_pcm || sfd_hevc) {
    file_info.total_size = size_t(lz4_size);
  }

  entry->create_timestamp_ = file_info.create_timestamp;
  entry->access_timestamp_ = file_info.access_timestamp;
  entry->write_timestamp_ = file_info.write_timestamp;
  if (file_info.type == rex::filesystem::FileInfo::Type::kDirectory) {
    entry->attributes_ = kFileAttributeDirectory;
  } else {
    entry->attributes_ = kFileAttributeNormal;
    if (device->is_read_only()) {
      entry->attributes_ |= kFileAttributeReadOnly;
    }
    entry->size_ = file_info.total_size;
    entry->allocation_size_ = rex::round_up(file_info.total_size, device->bytes_per_sector());
  }
  return entry;
}

X_STATUS HostPathEntry::Open(uint32_t desired_access, File** out_file) {
  if (is_read_only() &&
      (desired_access & (FileAccess::kFileWriteData | FileAccess::kFileAppendData))) {
    REXFS_ERROR("Attempting to open file for write access on read-only device");
    return X_STATUS_ACCESS_DENIED;
  }
  /*
   * A folder is not opened as a file.
   *
   * On the Xbox 360, opening a directory is legal: games do it to enumerate it or just to check that
   * the drive is mounted. The game opens the root of its save container ("rmcsave:\") right after
   * mounting it, and this code used to try to open a FILE* on that folder. That always fails,
   * NO_SUCH_FILE was returned, and the game read it as "this save cannot be used": hence the
   * "damaged profile" on load. Creating a profile did not hit it, because then the game writes a
   * real file inside.
   *
   * A File without a handle is enough: what is done with a directory is enumerating it, and
   * XFile::QueryDirectory walks the entry tree without touching the disk. Reads and writes on it
   * are rejected further down.
   */
  if (attributes_ & kFileAttributeDirectory) {
    *out_file = new HostPathFile(desired_access, this, nullptr);
    return X_STATUS_SUCCESS;
  }

  // rr6-nx (2026-11-10): an .lz4b file is read only (2026-11-21: and the re-encoded ones: .opcm, .hevc, .xmo,
  // .xmop).
  if (packed() && (desired_access & (FileAccess::kGenericWrite | FileAccess::kFileWriteData |
                                        FileAccess::kFileAppendData | FileAccess::kGenericAll))) {
    return X_STATUS_ACCESS_DENIED;
  }

  // A read handle the startup preload thread opened ahead of the guest (read-only access only).
  std::unique_ptr<rex::filesystem::FileHandle> file_handle;
  if (is_read_only() && !(desired_access & (FileAccess::kGenericWrite | FileAccess::kFileWriteData |
                                            FileAccess::kFileAppendData | FileAccess::kGenericAll))) {
    // culdcept-nx (2026-11-20): or the one a previous open of this file left parked (already wrapped for an .lz4b).
    file_handle = TakeParked();
    if (file_handle) {
      *out_file = new HostPathFile(desired_access, this, std::move(file_handle));
      return X_STATUS_SUCCESS;
    }
    file_handle = startup_trace::TakePreopened(static_cast<HostPathDevice*>(device_), path());
  }
  if (!file_handle) {
    file_handle = rex::filesystem::FileHandle::OpenExisting(
        host_path_, desired_access, static_cast<HostPathDevice*>(device_)->allow_share_delete());
  }
  // culdcept-nx (2026-11-20, filesystem_keep_open): an open that fails while handles are parked gives them all up and is
  // tried once more, on any device (game data or saves): whatever limit the system puts on open files, the parked
  // handles never take a slot a real open needs.
  if (!file_handle) {
    if (const size_t dropped = DropAllParked()) {
      file_handle = rex::filesystem::FileHandle::OpenExisting(
          host_path_, desired_access, static_cast<HostPathDevice*>(device_)->allow_share_delete());
      if (g_keep_retries.fetch_add(1, std::memory_order_relaxed) < 20)
        REXFS_WARN("[io] keep-open: opening '{}' failed with {} handles parked; all closed, opened again: {}",
                   rex::path_to_utf8(host_path_), dropped, file_handle ? "opened" : "failed again");
    }
  }
  if (!file_handle) {
    // TODO(benvanik): pick correct response.
    return X_STATUS_NO_SUCH_FILE;
  }
  if (lz4_blocks_) {
    file_handle = OpenLz4Blocks(std::move(file_handle));  // logs why when it is not a valid .lz4b file
    if (!file_handle) {
      return X_STATUS_NO_SUCH_FILE;
    }
  } else if (xmo_) {
    file_handle = OpenXmo(std::move(file_handle));  // logs why when it is not a valid .xmo file
    if (!file_handle) {
      return X_STATUS_NO_SUCH_FILE;
    }
  } else if (xmop_) {
    file_handle = OpenXmop(std::move(file_handle));  // logs why (it unpacks NAME.xmop.lz4b itself)
    if (!file_handle) {
      return X_STATUS_NO_SUCH_FILE;
    }
  } else if (opus_pcm_) {
    file_handle = OpenOpusPcm(std::move(file_handle));  // logs why when it is not a valid .opcm file
    if (!file_handle) {
      return X_STATUS_NO_SUCH_FILE;
    }
  } else if (sfd_hevc_) {
    file_handle = OpenSfdHevc(std::move(file_handle));  // logs why when it is not a valid .hevc movie
    if (!file_handle) {
      return X_STATUS_NO_SUCH_FILE;
    }
  }
  *out_file = new HostPathFile(desired_access, this, std::move(file_handle));
  return X_STATUS_SUCCESS;
}

std::unique_ptr<memory::MappedMemory> HostPathEntry::OpenMapped(memory::MappedMemory::Mode mode,
                                                                size_t offset, size_t length) {
  if (packed()) {
    return nullptr;  // rr6-nx: the host file is the packed one
  }
  return memory::MappedMemory::Open(host_path_, mode, offset, length);
}

bool HostPathEntry::Truncate() {
  if (is_read_only() || (attributes_ & kFileAttributeDirectory)) {
    return false;
  }
#if REX_PLATFORM_SWITCH
  // Port 203 (sims3-nx's): a file that is already open is truncated through its one Horizon handle.
  if (rex::filesystem::TruncateOpenFile(host_path_)) {
    size_ = 0;
    allocation_size_ = 0;
    return true;
  }
#endif
  auto file_handle = rex::filesystem::FileHandle::OpenExisting(
      host_path_, FileAccess::kGenericWrite,
      static_cast<HostPathDevice*>(device_)->allow_share_delete());
  if (file_handle) {
    if (!file_handle->SetLength(0)) {
      return false;
    }
  } else {
    auto file = rex::filesystem::OpenFile(host_path_, "wb");
    if (!file) {
      return false;
    }
    fclose(file);
  }
  size_ = 0;
  allocation_size_ = 0;
  return true;
}

std::unique_ptr<Entry> HostPathEntry::CreateEntryInternal(const std::string_view name,
                                                          uint32_t attributes) {
  auto full_path = host_path_ / rex::to_path(name);
  if (attributes & kFileAttributeDirectory) {
    // sasrt-nx: the overload without an error code throws on an SD error, and nothing above catches it.
    std::error_code ec;
    std::filesystem::create_directories(full_path, ec);
    if (ec || !std::filesystem::is_directory(full_path, ec)) {
      return nullptr;
    }
  } else {
    auto file = rex::filesystem::OpenFile(full_path, "wb");
    if (!file) {
      return nullptr;
    }
    fclose(file);
  }
  rex::filesystem::FileInfo file_info;
  if (!rex::filesystem::GetInfo(full_path, &file_info)) {
    return nullptr;
  }
  return std::unique_ptr<Entry>(HostPathEntry::Create(device_, this, full_path, file_info));
}

bool HostPathEntry::DeleteEntryInternal(Entry* entry) {
  auto full_path = host_path_ / rex::to_path(entry->name());
  std::error_code ec;  // avoid exception on remove/remove_all failure
  if (entry->attributes() & kFileAttributeDirectory) {
    // Delete entire directory and contents.
    auto removed = std::filesystem::remove_all(full_path, ec);
    if (removed < 1 || removed == static_cast<std::uintmax_t>(-1)) {
      return false;
    }
  } else {
    // Delete file.
    if (std::filesystem::is_directory(full_path, ec) || !std::filesystem::remove(full_path, ec)) {
      return false;
    }
  }
  return std::filesystem::status(full_path, ec).type() == std::filesystem::file_type::not_found;
}

X_STATUS HostPathEntry::RenameEntryInternal(const std::vector<std::string_view>& path_parts) {
  auto new_host_path = static_cast<HostPathDevice*>(device_)->host_path();
  for (const auto& path_part : path_parts) {
    new_host_path /= rex::to_path(path_part);
  }

  std::error_code ec;
  std::filesystem::rename(host_path_, new_host_path, ec);
  if (ec) {
    REXFS_ERROR("RenameEntryInternal: failed to rename '{}' to '{}': {} ({})",
                rex::path_to_utf8(host_path_), rex::path_to_utf8(new_host_path), ec.message(),
                ec.value());
    return X_STATUS_ACCESS_DENIED;
  }

  host_path_ = new_host_path;
  return X_STATUS_SUCCESS;
}

void HostPathEntry::update() {
  rex::filesystem::FileInfo file_info;
  if (!rex::filesystem::GetInfo(host_path_, &file_info)) {
    return;
  }
  if (file_info.type == rex::filesystem::FileInfo::Type::kFile) {
    if (lz4_blocks_) {  // rr6-nx: the size of the file it holds
      uint64_t size = 0;
      if (!ReadLz4BlocksSize(host_path_, &size)) {
        return;
      }
      file_info.total_size = size_t(size);
    } else if (xmo_ || xmop_) {  // culdcept-nx / sasrt-nx: the same for an .xmo or .xmop
      uint64_t size = 0;
      if (!(xmop_ ? ReadXmopSize(host_path_, &size) : ReadXmoSize(host_path_, &size))) {
        return;
      }
      file_info.total_size = size_t(size);
    } else if (opus_pcm_) {  // rr6-nx (2026-11-21): the same for an .opcm
      uint64_t size = 0;
      if (!ReadOpusPcmSize(host_path_, &size)) {
        return;
      }
      file_info.total_size = size_t(size);
    } else if (sfd_hevc_) {  // and a .hevc movie
      uint64_t size = 0;
      if (!ReadSfdHevcSize(host_path_, &size)) {
        return;
      }
      file_info.total_size = size_t(size);
    }
    size_ = file_info.total_size;
    allocation_size_ = rex::round_up(file_info.total_size, device()->bytes_per_sector());
  }
}

bool HostPathEntry::SetAttributes(uint64_t attributes) {
  if (device_->is_read_only()) {
    return false;
  }
  attributes_ = static_cast<uint32_t>(attributes);
  return true;
}

// Port 548 (fnxf_xiii-2, 2026-11-18): the timestamps of an entry made from a quick listing (ListFilesQuick), from the
// disk; a stat that fails leaves them 0, as the quick listing gave them.
void HostPathEntry::LoadTimes() {
  times_pending_ = false;
  rex::filesystem::FileInfo info{};
  if (rex::filesystem::GetInfo(host_path_, &info)) {
    create_timestamp_ = info.create_timestamp;
    access_timestamp_ = info.access_timestamp;
    write_timestamp_ = info.write_timestamp;
  }
}

bool HostPathEntry::SetCreateTimestamp(uint64_t timestamp) {
  if (device_->is_read_only()) {
    return false;
  }
  if (times_pending_)
    LoadTimes();  // port 548: the others from the disk first
  create_timestamp_ = timestamp;
  return true;
}

bool HostPathEntry::SetAccessTimestamp(uint64_t timestamp) {
  if (device_->is_read_only()) {
    return false;
  }
  if (times_pending_)
    LoadTimes();  // port 548
  access_timestamp_ = timestamp;
  return true;
}

bool HostPathEntry::SetWriteTimestamp(uint64_t timestamp) {
  if (device_->is_read_only()) {
    return false;
  }
  if (times_pending_)
    LoadTimes();  // port 548
  write_timestamp_ = timestamp;
  return true;
}

}  // namespace rex::filesystem
