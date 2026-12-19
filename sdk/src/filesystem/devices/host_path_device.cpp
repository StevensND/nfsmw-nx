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
#include "startup_trace.h"

#include <algorithm>
#include <atomic>
#include <chrono>

#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/filesystem/devices/host_path_device.h>
#include <rex/filesystem/lz4_blocks.h>  // rr6-nx (2026-11-10)
#include <rex/filesystem/opus_pcm.h>    // rr6-nx (2026-11-21)
#include <rex/filesystem/sfd_hevc.h>    // rr6-nx (2026-11-21)
#include <rex/filesystem/xmo.h>         // culdcept-nx / sasrt-nx (2026-11-21)
#include <rex/logging.h>
#include <rex/math.h>
#include <rex/string/utf8.h>

REXCVAR_DECLARE(bool, vfs_redo_index);
// deadpool-nx (v1.0.1, 25a2e309): the error_code forms (Horizon's file system throws on an I/O error, port 203).
REXCVAR_DEFINE_BOOL(deadpool_host_path_device_no_throw, true, "Filesystem",
                    "deadpool-nx: a host folder's device checks and makes its folder with the error_code forms, so an "
                    "I/O error is a missing folder, not an exception. false: the throwing forms, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace rex::filesystem {

namespace {
// How much SD work the path lookup is saving. The [io] summary in xboxkrnl_io.cpp writes it to
// the log. Relaxed on purpose: they are counters, they do not synchronize anything.
std::atomic<uint64_t> g_misses_in_dry{0};
std::atomic<uint64_t> g_stats_in_sd{0};
std::atomic<uint64_t> g_swept_in_sd{0};
std::atomic<uint64_t> g_inputs_in_tree{0};

// rr6-nx (2026-11-21): which of several files answering for the same game name wins: a re-encoded one
// (NAME.opcm, NAME.hevc, NAME.xmo, NAME.xmop, packed or not) first, then NAME itself, then NAME.lz4b. A newer
// install unzipped over an older one leaves the older NAME.lz4b beside the new NAME.hevc; the new one must be what
// the game reads. Entry::GetChild takes the first child whose name matches, so a directory's children are kept in
// this order.
int AnswerRank(const std::string& name) {
  std::string_view n = name;
  const bool packed = HasLz4BlocksSuffix(n);
  if (packed) n.remove_suffix(kLz4BlocksSuffix.size());
  if (HasOpusPcmSuffix(n) || HasXmoSuffix(n) || HasXmopSuffix(n) || HasSfdHevcSuffix(n)) {
    return 0;  // and NAME.hevc.lz4b, NAME.xmop.lz4b
  }
  return packed ? 2 : 1;
}
}  // namespace

StatsPaths ReadStatsPaths() {
  StatsPaths e;
  e.misses_in_dry = g_misses_in_dry.load(std::memory_order_relaxed);
  e.stats_in_sd = g_stats_in_sd.load(std::memory_order_relaxed);
  e.swept_in_sd = g_swept_in_sd.load(std::memory_order_relaxed);
  e.inputs_in_tree = g_inputs_in_tree.load(std::memory_order_relaxed);
  return e;
}

HostPathDevice::HostPathDevice(const std::string_view mount_path,
                               const std::filesystem::path& host_path, bool read_only,
                               bool allow_share_delete)
    : Device(mount_path),
      name_("STFS"),
      host_path_(host_path),
      read_only_(read_only),
      allow_share_delete_(allow_share_delete) {}

HostPathDevice::~HostPathDevice() = default;

bool HostPathDevice::Initialize() {
  static const bool no_throw = REXCVAR_GET(deadpool_host_path_device_no_throw);
  if (no_throw) {
    std::error_code ec;
    if (!std::filesystem::exists(host_path_, ec) || ec) {
      if (!read_only_) {
        // Create the path.
        ec.clear();
        std::filesystem::create_directories(host_path_, ec);
      } else {
        REXFS_ERROR("Host path does not exist");
        return false;
      }
    }
  } else if (!std::filesystem::exists(host_path_)) {
    if (!read_only_) {
      // Create the path.
      std::filesystem::create_directories(host_path_);
    } else {
      REXFS_ERROR("Host path does not exist");
      return false;
    }
  }

  auto root_entry = new HostPathEntry(this, nullptr, "", host_path_);
  root_entry->attributes_ = kFileAttributeDirectory;
  root_entry_ = std::unique_ptr<Entry>(root_entry);

  /*
   * This walks the whole tree with one stat per file. On the Switch SD that is not free, so it is
   * measured here; it is also the basis for everything else, because from here on a path that is not
   * in memory does not exist (see ResolvePath). If the entry count looks wrong or it takes long, it
   * shows here.
   */
  const auto before = std::chrono::steady_clock::now();
  const bool index = ActiveIndex();
  std::string report_index;
  if (index && !REXCVAR_GET(vfs_redo_index)) {
    uint64_t inputs = 0;
    if (LoadIndex(root_entry, &inputs, &report_index)) {
      g_inputs_in_tree.fetch_add(inputs, std::memory_order_relaxed);
      const double ms = std::chrono::duration<double, std::milli>(
                            std::chrono::steady_clock::now() - before)
                            .count();
      REXFS_INFO("[io] mounted '{}' at {}: {} entries in {:.1f} ms ({}, {})",
                 rex::path_to_utf8(host_path_), mount_path_, inputs, ms,
                 read_only_ ? "read-only" : "read-write", report_index);
      startup_trace::OnMount(this);
      return true;
    }
    REXFS_INFO("[io] VFS index not used, full scan: {}", report_index);
  } else if (index) {
    REXFS_INFO("[io] VFS index ignored (vfs_redo_index): full scan");
  }

  const uint64_t inputs_before = g_inputs_in_tree.load(std::memory_order_relaxed);
  PopulateEntry(root_entry);
  const uint64_t inputs = g_inputs_in_tree.load(std::memory_order_relaxed) - inputs_before;
  const double ms =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - before).count();
  REXFS_INFO("[io] mounted '{}' at {}: {} entries in {:.1f} ms ({})",
             rex::path_to_utf8(host_path_), mount_path_, inputs, ms,
             read_only_ ? "read-only" : "read-write");

  // The tree a full scan just built is what the next start will load (backlog U2).
  if (index) {
    const auto t = std::chrono::steady_clock::now();
    std::string reason;
    if (SaveIndex(root_entry, inputs, &reason)) {
      REXFS_INFO("[io] VFS index written to {} ({:.1f} ms)", rex::path_to_utf8(PathIndex()),
                 std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t)
                     .count());
    } else {
      REXFS_WARN("[io] VFS index not written: {}", reason);
    }
  }

  startup_trace::OnMount(this);
  return true;
}

void HostPathDevice::Dump(string::StringBuffer* string_buffer) {
  auto global_lock = global_critical_region_.Acquire();
  root_entry_->Dump(string_buffer, 0);
}

/*
 * A failing open used to cost 32 ms.
 *
 * A console log had 148 lines "[NtCreateFile] FAILED ... 0xc000000f". In the bursts where the game
 * asks for files that do not exist, one after another with nothing in between, the gap between two
 * consecutive lines of the same thread is 32-33 ms exactly (see the D:\sound\IG_Global\*.abk block,
 * fourteen in a row). That time was not the game's: it was ours.
 *
 * Why. When the in-memory tree did not have the entry, this method went to the SD: first a stat of
 * the exact name and, if that failed, ListFiles() of the whole parent directory. And ListFiles does a
 * stat per entry (filesystem_posix.cpp). A directory with fifty files = fifty ioctls to the SD. Per
 * open. And without keeping anything: next time, start over.
 *
 * Worst of all: VirtualFileSystem::ResolvePath calls this with the global critical region held. That
 * is the one mutex.h itself describes as "disabling interrupts in the guest ... no IO!". So those
 * 32 ms did not stop only the thread opening the file: they stopped all of them. Hence the frames of
 * 200-850 ms that coincide with the bursts of failures.
 *
 * The fix. Initialize() already walks the game's whole tree with PopulateEntry, so for every
 * directory that exists all its children are known; and GetChild already compares case-insensitively.
 * If a directory is marked complete and GetChild fails, the file does not exist, full stop: no stat
 * and no enumeration.
 *
 * Only on read-only devices (the game data). Writable ones (saves and profiles) behave exactly as
 * before, because there the contents do change underneath us.
 */
Entry* HostPathDevice::ResolvePath(const std::string_view path) {
  // The filesystem will have stripped our prefix off already, so the path will
  // be in the form:
  // some\PATH.foo
  auto* resolved = root_entry_->ResolvePath(path);
  if (resolved) {
    return resolved;
  }

  // Fallback to a lazy case-insensitive host lookup when an entry is missing
  // from the in-memory tree (for example because casing differs on Linux).
  auto* current_entry = static_cast<HostPathEntry*>(root_entry_.get());
  for (const auto& part : rex::string::utf8_split_path(path)) {
    if (part.empty()) {
      continue;
    }

    auto* child = current_entry->GetChild(part);
    if (!child) {
      // The directory was already fully enumerated and the name is not there: it does not exist. No SD access.
      if (read_only_ && current_entry->children_complete()) {
        g_misses_in_dry.fetch_add(1, std::memory_order_relaxed);
        return nullptr;
      }

      // Stat the exact name first: enumerating a directory of hundreds of
      // archives costs milliseconds a walk. Only casing mismatch reaches
      // the scan below.
      const auto exact_path = current_entry->host_path() / rex::to_path(part);
      rex::filesystem::FileInfo exact_info;
      g_stats_in_sd.fetch_add(1, std::memory_order_relaxed);
      // rr6-nx (2026-11-21): in AnswerRank's order: NAME.opcm (rex/filesystem/opus_pcm.h, the music as Opus),
      // NAME.hevc (rex/filesystem/sfd_hevc.h, a movie as H.265), NAME.xmo / NAME.xmop (rex/filesystem/xmo.h, XMA as
      // Opus; sasrt-nx), each of those two also packed as .lz4b, NAME, then NAME.lz4b (2026-11-10,
      // rex/filesystem/lz4_blocks.h, the game's file packed).
      auto found_path = exact_path;
      bool found = false;
      for (const std::string_view suffix :
           {rex::filesystem::kOpusPcmSuffix, rex::filesystem::kSfdHevcSuffix, rex::filesystem::kPackedSfdHevcSuffix,
            rex::filesystem::kXmopSuffix, std::string_view(".xmop.lz4b"), rex::filesystem::kXmoSuffix,
            std::string_view(), rex::filesystem::kLz4BlocksSuffix}) {
        found_path = exact_path;
        found_path += std::string(suffix);
        if ((found = rex::filesystem::GetInfo(found_path, &exact_info))) {
          break;
        }
      }
      if (found) {
        auto* exact_child = HostPathEntry::Create(this, current_entry, found_path, exact_info);
        if (!exact_child) {
          return nullptr;
        }
        current_entry->children_.push_back(std::unique_ptr<Entry>(exact_child));
        current_entry = static_cast<HostPathEntry*>(exact_child);
        continue;
      }

      /*
       * Careful: the directory is not marked complete here even though it was just enumerated. This
       * path only adds the matching entry to children_, not the others, so children_ would still be
       * incomplete and marking it complete would make lookups of its siblings fail falsely. The mark
       * is set by PopulateEntry, which does add them all.
       */
      g_swept_in_sd.fetch_add(1, std::memory_order_relaxed);
      auto child_infos = rex::filesystem::ListFiles(current_entry->host_path());
      std::stable_sort(child_infos.begin(), child_infos.end(), [](const auto& a, const auto& b) {
        return AnswerRank(rex::path_to_utf8(a.name)) < AnswerRank(rex::path_to_utf8(b.name));
      });  // rr6-nx (2026-11-21): the first match is the one that answers
      auto match = std::find_if(child_infos.begin(), child_infos.end(), [&](const auto& info) {
        std::string name = rex::path_to_utf8(info.name);
        if (rex::filesystem::HasLz4BlocksSuffix(name)) {  // rr6-nx: NAME.lz4b answers for NAME
          name.resize(name.size() - rex::filesystem::kLz4BlocksSuffix.size());
        }
        if (rex::filesystem::HasOpusPcmSuffix(name)) {  // rr6-nx (2026-11-21): and NAME.opcm
          name.resize(name.size() - rex::filesystem::kOpusPcmSuffix.size());
        } else if (rex::filesystem::HasXmoSuffix(name)) {  // culdcept-nx: and NAME.xmo
          name.resize(name.size() - rex::filesystem::kXmoSuffix.size());
        } else if (rex::filesystem::HasXmopSuffix(name)) {  // sasrt-nx: and NAME.xmop[.lz4b]
          name.resize(name.size() - rex::filesystem::kXmopSuffix.size());
        } else if (rex::filesystem::HasSfdHevcSuffix(name)) {  // rr6-nx (2026-11-21): and NAME.hevc[.lz4b]
          name.resize(name.size() - rex::filesystem::kSfdHevcSuffix.size());
        }
        return rex::string::utf8_equal_case(name, part);
      });
      if (match == child_infos.end()) {
        return nullptr;
      }

      auto new_child = HostPathEntry::Create(this, current_entry,
                                             current_entry->host_path() / match->name, *match);
      if (!new_child) {
        return nullptr;
      }
      child = new_child;
      current_entry->children_.push_back(std::unique_ptr<Entry>(new_child));
    }

    current_entry = static_cast<HostPathEntry*>(child);
  }

  return current_entry;
}

void HostPathDevice::PopulateEntry(HostPathEntry* parent_entry) {
  // Port 548 (fnxf_xiii-2, 2026-11-18, its save menu: ~185 ms to mount each save's folder of 129 files): a writable
  // device (a save or profile container) is listed quickly (names, types and sizes in one directory read; each entry's
  // timestamps from the disk when they are first asked for); the game's own read-only files keep the full listing (and
  // their index).
  const bool quick = !read_only_;
  auto child_infos = quick ? rex::filesystem::ListFilesQuick(parent_entry->host_path())
                           : rex::filesystem::ListFiles(parent_entry->host_path());
  // rr6-nx (2026-11-21): children in AnswerRank's order, so Entry::GetChild finds a re-encoded file before
  // NAME.lz4b of the same game name (the VFS index keeps this order).
  std::stable_sort(child_infos.begin(), child_infos.end(), [](const auto& a, const auto& b) {
    return AnswerRank(rex::path_to_utf8(a.name)) < AnswerRank(rex::path_to_utf8(b.name));
  });
  for (auto& child_info : child_infos) {
    auto child = HostPathEntry::Create(this, parent_entry,
                                       parent_entry->host_path() / child_info.name, child_info);
    if (quick && child && !child_info.write_timestamp)
      child->MarkTimesPending();  // port 548: no times in a quick listing
    parent_entry->children_.push_back(std::unique_ptr<Entry>(child));
    g_inputs_in_tree.fetch_add(1, std::memory_order_relaxed);

    if (child_info.type == rex::filesystem::FileInfo::Type::kDirectory) {
      PopulateEntry(child);
    }
  }
  /*
   * This directory has been read in full: whatever is not in children_ does not exist on disk.
   *
   * Only if it returned something. ListFiles returns an empty list both when the directory is empty
   * and when opendir failed, and the two cannot be told apart from here. Marking a directory
   * complete after a failed opendir would make its files invisible forever, so in that case it is
   * left unmarked and that directory keeps the old slow lookup. An empty one has nothing inside to
   * look up, so it costs nothing.
   */
  if (!parent_entry->children_.empty()) {
    parent_entry->children_complete_ = true;
  }
}

}  // namespace rex::filesystem
