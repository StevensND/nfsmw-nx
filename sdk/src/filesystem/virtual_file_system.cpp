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

#include <atomic>  // fable2-nx (2026-11-24; port 396)
#include <rex/filesystem/vfs.h>
#include <rex/logging.h>
#include <rex/string.h>

#include <rex/filesystem/devices/host_path_entry.h>
#include <rex/filesystem/guest_path_rules.h>  // port 562
#include <rex/filesystem/repeat_log.h>  // port 804

#include "name_match.h"  // port 1479

// Port 726 (upstream ReXGlue v0.14.0, its 4b75f4e, "resolve a path through the longest matching mount and link"):
// a path took the FIRST link (an unordered map: in no set order) and the first device (in mount order) whose name
// it starts with, letters only, so a device mounted inside another's path ("\\Device\\X" and "\\Device\\X\\DLC",
// or "\\Device\\Cdrom0" and "\\Device\\Cdrom01") could be shadowed by the shorter one. Now the longest match, at a
// component boundary (the next character a backslash, the path's end, or a name that ends in \\ or :). Where
// no two names overlap, the same answer as before. false: the first match by letters, as before.
REXCVAR_DEFINE_BOOL(vfs_longest_match, true, "Filesystem",
                    "A guest path resolves through the longest matching link and device name, at a component "
                    "boundary. false: the first one whose name the path starts with, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(vfs_relative_paths, true, "Filesystem",
                    "Port 562 (fnv-nx): a path with no drive and no root (\"Fallout - Textures.bsa\") opens from "
                    "game:\\, the title's current directory, as on the 360. false: such a path finds no device (as "
                    "before)");

REXCVAR_DEFINE_BOOL(allow_game_relative_writes, false, "Filesystem",
                    "Not useful to non-developers. Allows code to write to paths "
                    "relative to game://. Used for "
                    "generating test data to compare with original hardware.");

REXCVAR_DEFINE_BOOL(vfs_log_throttle, true, "Filesystem",
                    "tekken6-nx (port 804): a path that fails to resolve or open again and again is logged at its 1st, 2nd, "
                    "4th, 8th... failure only (a game that probes a missing drive every second filled the log, and the SD "
                    "card's writes held its thread). false: every failure is logged, as before");

// Port 895 (upstream rexglue-sdk 3dcc18b, via ncaa14-nx, 2026-12-07): OpenFile looks its path up in canonical form.
REXCVAR_DEFINE_BOOL(vfs_open_canonical_path, true, "Filesystem",
                    "OpenFile resolves '.' and '..' in a path before it looks anything up, as NT's object namespace does "
                    "(titles open a directory as \"dir\\.\"): the parent, the name and a created path use the canonical "
                    "form. false: the path as given (\"dir\\.\" names a child called '.', which no device has)");

// Port 911 (evil_within-nx dbd9f88a, 24a3b072 "save header VFS lookup"): a child the writable parent's cache does not list
// (a file another path made on the host, a content header written after the folder was read) is looked up by the whole path
// before OpenFile calls it missing.
REXCVAR_DEFINE_BOOL(vfs_open_miss_resolve, true, "Filesystem",
                    "OpenFile: when the parent folder of a writable device has no cached child of that name, the full "
                    "path is resolved once more (which asks the host) before the file counts as missing (a save or "
                    "content header made behind the cache). false: the cached listing alone, as before");

namespace rex::filesystem {

bool RepeatedFailureLogged(std::string_view path) {
  static const bool on = REXCVAR_GET(vfs_log_throttle);
  if (!on) return true;
  static RepeatLogThrottle throttle;
  return throttle.Allow(path);
}

VirtualFileSystem::VirtualFileSystem() {}

VirtualFileSystem::~VirtualFileSystem() {
  // Delete all devices.
  // This will explode if anyone is still using data from them.
  devices_.clear();
  symlinks_.clear();
}

bool VirtualFileSystem::RegisterDevice(std::unique_ptr<Device> device) {
  auto fs_lock = fs_region_.Acquire();
  devices_.emplace_back(std::move(device));
  return true;
}

bool VirtualFileSystem::UnregisterDevice(const std::string_view path) {
  // Port 1013: taken out of the list under the lock, destroyed (its tree, its parked host handles: requests to the
  // card) after it. No lookup can reach it any more, and one in progress held the lock until here.
  std::unique_ptr<Device> removed;
  {
    auto fs_lock = fs_region_.Acquire();
    for (auto it = devices_.begin(); it != devices_.end(); ++it) {
      if ((*it)->mount_path() == path) {
        REXFS_DEBUG("Unregistered device: {}", (*it)->mount_path());
        removed = std::move(*it);
        devices_.erase(it);
        break;
      }
    }
  }
  return removed != nullptr;
}

bool VirtualFileSystem::RegisterSymbolicLink(const std::string_view path,
                                             const std::string_view target) {
  auto fs_lock = fs_region_.Acquire();
  symlinks_.insert({std::string(path), std::string(target)});
  REXFS_DEBUG("Registered symbolic link: {} => {}", path, target);

  return true;
}

bool VirtualFileSystem::UnregisterSymbolicLink(const std::string_view path) {
  auto fs_lock = fs_region_.Acquire();
  auto it = std::find_if(symlinks_.cbegin(), symlinks_.cend(), [&](const auto& s) {
    return rex::string::utf8_equal_case(path, s.first);
  });
  if (it == symlinks_.end()) {
    return false;
  }
  REXFS_DEBUG("Unregistered symbolic link: {} => {}", it->first, it->second);

  symlinks_.erase(it);
  return true;
}

namespace {
// Port 726: the name a path goes through, by vfs_longest_match (false: the first by letters, as std::find_if did).
bool MountNameMatches(std::string_view path, std::string_view name, bool components) {
  // (Port 1479: byte by byte, name_match.h; a name that ends with half a letter, which none does: as before.)
  if (name.empty() || uint8_t(name.back()) < 0x80 ? !StartsWithName(path, name) : !rex::string::utf8_starts_with_case(path, name)) {
    return false;
  }
  if (!components || name.empty() || path.size() == name.size()) {
    return true;
  }
  const char last = name.back();
  return last == '\\' || last == ':' || path[name.size()] == '\\';
}
template <typename It, typename Name>
It FindMountName(It first, It last, std::string_view path, Name name) {
  static const bool longest = REXCVAR_GET(vfs_longest_match);
  It best = last;
  size_t best_size = 0;
  for (It it = first; it != last; ++it) {
    const std::string_view candidate = name(*it);
    if (!MountNameMatches(path, candidate, longest)) {
      continue;
    }
    if (!longest) {
      return it;
    }
    if (best == last || candidate.size() > best_size) {
      best = it;
      best_size = candidate.size();
    }
  }
  return best;
}
const auto kLinkName = [](const auto& s) -> std::string_view { return s.first; };
const auto kDeviceName = [](const auto& d) -> std::string_view { return d->mount_path(); };

// Port 1479 (host code round, 2026-12-27): ResolvePath runs for every file a game opens. A link's target is put in the place of its name in
// the path itself (each link made four strings, and the path was copied twice more), and what happens seldom (a name with no
// device, the log's lines) is out of the way.
template <typename Links>
bool ResolveLinks(const Links& links, std::string& path) {
  bool was_resolved = false;
  while (true) {
    const auto it = FindMountName(links.cbegin(), links.cend(), path, kLinkName);  // port 726
    if (it == links.cend()) {
      return was_resolved;
    }
    path.replace(0, (*it).first.size(), (*it).second);
    was_resolved = true;
  }
}

// Port 562 (fnv-nx; rex/filesystem/guest_path_rules.h): a bare relative name, as game:\<name>. Only when no device
// takes the path as it is, and only through the game: link SetupVfs made (none: as before). Its device, `normalized` then the whole path.
template <typename Links, typename Devices>
[[gnu::cold, gnu::noinline]] Device* DeviceOfRelativePath(const Links& links, const Devices& devices, std::string_view path,
                                                          std::string& normalized) {
  if (IsBareRelativeGuestPath(normalized)) {
    static const bool relative_on = REXCVAR_GET(vfs_relative_paths);
    std::string rooted = "game:\\" + normalized;
    if (relative_on && ResolveLinks(links, rooted)) {
      const auto it = FindMountName(devices.cbegin(), devices.cend(), rooted, kDeviceName);  // port 726
      if (it != devices.cend()) {
        static std::atomic<uint32_t> told{0};
        if (told.fetch_add(1, std::memory_order_relaxed) < 8)
          REXFS_INFO("VFS: relative '{}' opened as game:\\{} (vfs_relative_paths)", path, normalized);
        normalized = std::move(rooted);
        return it->get();
      }
    }
  }
  if (RepeatedFailureLogged(path)) {  // port 804 (tekken6-nx)
    REXFS_WARN("VFS: '{}' -> [no device]", path);
    // Supress logging the error for ShaderDumpxe:\CompareBackEnds as this is
    // not an actual problem nor something we care about.
    if (path != "ShaderDumpxe:\\CompareBackEnds") {
      REXFS_ERROR("ResolvePath({}) failed - device not found", path);
    }
  }
  return nullptr;
}

[[gnu::cold, gnu::noinline]] void SayResolved(std::string_view path, const std::string& normalized_path, bool had_symlink,
                                              const Device& device, Entry* entry) {
  if (entry) {
    if (had_symlink) {
      REXFS_TRACE("VFS resolved '{}' via symlink '{}' on device '{}' -> '{}'", path,
                  normalized_path, device.mount_path(), entry->absolute_path());
    } else {
      REXFS_TRACE("VFS resolved '{}' on device '{}' -> '{}'", path, device.mount_path(),
                  entry->absolute_path());
    }
  } else {
    if (had_symlink) {
      REXFS_DEBUG("VFS: entry not found for '{}' (via symlink '{}') on device '{}'", path,
                  normalized_path, device.mount_path());
    } else {
      REXFS_DEBUG("VFS: entry not found for '{}' on device '{}'", path, device.mount_path());
    }
  }
}
}  // namespace

bool VirtualFileSystem::FindSymbolicLink(const std::string_view path, std::string& target) {
  auto it = FindMountName(symlinks_.cbegin(), symlinks_.cend(), path, kLinkName);  // port 726
  if (it == symlinks_.cend()) {
    return false;
  }
  target = (*it).second;
  return true;
}

bool VirtualFileSystem::ResolveSymbolicLink(const std::string_view path, std::string& result) {
  result = path;
  return ResolveLinks(symlinks_, result);
}

Entry* VirtualFileSystem::ResolvePath(const std::string_view path) {
  auto fs_lock = fs_region_.Acquire();

  // Resolve relative paths
  auto normalized_path(rex::string::utf8_canonicalize_guest_path(path));

  // Resolve symlinks.
  bool had_symlink = ResolveLinks(symlinks_, normalized_path);

  // Find the device.
  const auto it = FindMountName(devices_.cbegin(), devices_.cend(), normalized_path, kDeviceName);  // port 726
  Device* device;
  if (it != devices_.cend()) [[likely]] {
    device = it->get();
  } else {
    device = DeviceOfRelativePath(symlinks_, devices_, path, normalized_path);
    if (!device) {
      return nullptr;
    }
    had_symlink = true;
  }

  auto* entry = device->ResolvePath(std::string_view(normalized_path).substr(device->mount_path().size()));

  if (const auto* log = ::rex::GetLoggerRaw(::rex::log::fs());
      log && log->should_log(entry ? spdlog::level::trace : spdlog::level::debug)) [[unlikely]] {
    SayResolved(path, normalized_path, had_symlink, *device, entry);
  }
  return entry;
}

Entry* VirtualFileSystem::CreatePath(const std::string_view path, uint32_t attributes) {
  // Create all required directories recursively.
  auto path_parts = rex::string::utf8_split_path(path);
  if (path_parts.empty()) {
    return nullptr;
  }
  auto partial_path = std::string(path_parts[0]);
  auto partial_entry = ResolvePath(partial_path);
  if (!partial_entry) {
    return nullptr;
  }
  auto parent_entry = partial_entry;
  for (size_t i = 1; i < path_parts.size() - 1; ++i) {
    partial_path = rex::string::utf8_join_guest_paths(partial_path, path_parts[i]);
    auto child_entry = ResolvePath(partial_path);
    if (!child_entry) {
      child_entry = parent_entry->CreateEntry(path_parts[i], kFileAttributeDirectory);
    }
    if (!child_entry) {
      return nullptr;
    }
    parent_entry = child_entry;
  }
  return parent_entry->CreateEntry(path_parts[path_parts.size() - 1], attributes);
}

bool VirtualFileSystem::DeletePath(const std::string_view path) {
  auto entry = ResolvePath(path);
  if (!entry) {
    return false;
  }
  auto parent = entry->parent();
  if (!parent) {
    // Can't delete root.
    return false;
  }
  return parent->Delete(entry);
}

X_STATUS VirtualFileSystem::OpenFile(Entry* root_entry, const std::string_view path,
                                     FileDisposition creation_disposition, uint32_t desired_access,
                                     bool is_directory, bool is_non_directory, File** out_file,
                                     FileAction* out_action) {
  // TODO(gibbed): should 'is_directory' remain as a bool or should it be
  // flipped to a generic FileAttributeFlags?

  // Cleanup access.
  if (desired_access & FileAccess::kGenericRead) {
    desired_access |= FileAccess::kFileReadData;
  }
  if (desired_access & FileAccess::kGenericWrite) {
    desired_access |= FileAccess::kFileWriteData;
  }
  if (desired_access & FileAccess::kGenericAll) {
    desired_access |= FileAccess::kFileReadData | FileAccess::kFileWriteData;
  }

  // Lookup host device/parent path.
  // If no device or parent, fail.
  Entry* parent_entry = nullptr;
  Entry* entry = nullptr;

  // Port 895: the lookups and the create below use the canonical form ('path' stays the caller's, for the log lines).
  static const bool canonical_on = REXCVAR_GET(vfs_open_canonical_path);
  const std::string canonical_path = canonical_on ? rex::string::utf8_canonicalize_guest_path(path) : std::string();
  const std::string_view open_path = canonical_on ? std::string_view(canonical_path) : path;
  auto base_path = rex::string::utf8_find_base_guest_path(open_path);
  if (!base_path.empty()) {
    parent_entry = !root_entry ? ResolvePath(base_path) : root_entry->ResolvePath(base_path);
    if (!parent_entry) {
      // fable2-nx (2026-11-24): a folder that does not resolve (a device not mounted, a stale link) said nothing.
      static std::atomic<uint32_t> logged{0};
      if (logged.fetch_add(1, std::memory_order_relaxed) < 32)
        REXFS_WARN("[io] open '{}': its folder '{}' does not resolve (no device or link for it)", path, base_path);
      *out_action = FileAction::kDoesNotExist;
      return X_STATUS_NO_SUCH_FILE;
    }

    auto file_name = rex::string::utf8_find_name_from_guest_path(open_path);
    entry = parent_entry->GetChild(file_name);
    // Port 911: only with no root entry (a plain guest path), only below a writable parent (a read-only device's
    // listing is complete: its miss is final), and once.
    static const bool miss_resolve = REXCVAR_GET(vfs_open_miss_resolve);
    if (!entry && miss_resolve && !root_entry && !parent_entry->is_read_only() && !file_name.empty())
      entry = ResolvePath(open_path);
  } else {
    entry = !root_entry ? ResolvePath(open_path) : root_entry->GetChild(open_path);
  }

  if (entry) {
    if (entry->attributes() & kFileAttributeDirectory && is_non_directory) {
      return X_STATUS_FILE_IS_A_DIRECTORY;
    }

    /*
     * If the cached entry does not exist on host anymore, invalidate it.
     *
     * Only on writable devices. This was a stat to the SD on every successful open, and on a
     * read-only device (the game data) it can never say no: the file was there at mount time and
     * nobody deletes it during play. On writable devices (saves and profiles) it is needed, because
     * the game itself deletes and recreates files and the in-memory entry goes stale; that case is
     * unchanged.
     */
    if (parent_entry && !parent_entry->is_read_only()) {
      const auto* host_path_entry = dynamic_cast<const HostPathEntry*>(parent_entry);
      if (host_path_entry) {
        const auto file_path = host_path_entry->host_path() / rex::to_path(entry->name());
        // Port 203 (sims3-nx's): a file held open for writing can fail its status check with an I/O error on
        // Horizon; only a real "not found" clears the entry (the exception this threw ended the game).
        std::error_code exists_error;
        if (!std::filesystem::exists(file_path, exists_error) && !exists_error) {
          entry->Delete();
          entry = nullptr;
        }
      }
    }
  }

  // Check if exists (if we need it to), or that it doesn't (if it shouldn't).
  switch (creation_disposition) {
    case FileDisposition::kOpen:
    case FileDisposition::kOverwrite:
      // Must exist.
      if (!entry) {
        *out_action = FileAction::kDoesNotExist;
        return X_STATUS_NO_SUCH_FILE;
      }
      break;
    case FileDisposition::kCreate:
      // Must not exist.
      if (entry) {
        *out_action = FileAction::kExists;
        return X_STATUS_OBJECT_NAME_COLLISION;
      }
      break;
    default:
      // Either way, ok.
      break;
  }

  // Verify permissions.
  bool wants_write =
      desired_access & FileAccess::kFileWriteData || desired_access & FileAccess::kFileAppendData;
  if (wants_write &&
      ((parent_entry && parent_entry->is_read_only()) || (entry && entry->is_read_only()))) {
    // Match Xenia behavior: downgrade to read access instead of failing.
    REXFS_WARN("Attempted to open read-only file/dir for write: {}", path);
    desired_access = FileAccess::kGenericRead | FileAccess::kFileReadData;
  }

  bool created = false;
  if (!entry) {
    // Remember that we are creating this new, instead of replacing.
    created = true;
    *out_action = FileAction::kCreated;
  } else {
    // May need to delete, if it exists.
    switch (creation_disposition) {
      case FileDisposition::kCreate:
        // Shouldn't be possible to hit this.
        assert_always();
        return X_STATUS_ACCESS_DENIED;
      case FileDisposition::kSuperscede:
        // Replace (by delete + recreate). Port 203 (sims3-nx's): Horizon cannot delete an open file, so an open one
        // is truncated instead, as kOverwrite does.
        if (entry->Delete()) {
          entry = nullptr;
        } else if (!entry->Truncate()) {
          return X_STATUS_ACCESS_DENIED;
        }
        *out_action = FileAction::kSuperseded;
        break;
      case FileDisposition::kOpen:
      case FileDisposition::kOpenIf:
        // Normal open.
        *out_action = FileAction::kOpened;
        break;
      case FileDisposition::kOverwrite:
      case FileDisposition::kOverwriteIf:
        // Overwrite by delete + recreate, or truncate if delete fails
        // (host file may be briefly locked by cloud sync, AV, etc.).
        if (entry->Delete()) {
          entry = nullptr;
        } else if (!entry->Truncate()) {
          return X_STATUS_ACCESS_DENIED;
        }
        *out_action = FileAction::kOverwritten;
        break;
    }
  }
  if (!entry) {
    // Create if needed (either new or as a replacement).
    entry = CreatePath(open_path, !is_directory ? kFileAttributeNormal : kFileAttributeDirectory);
    if (!entry) {
      return X_STATUS_ACCESS_DENIED;
    }
  }

  // Open.
  auto result = entry->Open(desired_access, out_file);
  if (XFAILED(result)) {
    REXFS_WARN("Open of '{}' failed: access {:#x}, disposition {}", path, desired_access,
               uint32_t(creation_disposition));  // port 203 (sims3-nx's)
    *out_action = FileAction::kDoesNotExist;
  }
  return result;
}

}  // namespace rex::filesystem
