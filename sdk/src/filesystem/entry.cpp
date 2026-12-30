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

#include <algorithm>

#include <rex/cvar.h>  // port 1013
#include <rex/filesystem.h>
#include <rex/filesystem/device.h>
#include <rex/filesystem/entry.h>
#include <rex/filesystem/file.h>
#include <rex/string.h>
#include <rex/thread/mutex.h>  // port 1013

#include "name_match.h"  // port 1479

// Port 1013 (tw2de_nx, mf2_nx): see rex/filesystem/fs_lock.h.
REXCVAR_DEFINE_BOOL(filesystem_own_lock, true, "Filesystem",
                    "The guest file system (paths, devices, their file trees) has a lock of its own: a path that has to "
                    "be looked up on the card no longer stops every thread that waits, signals an event or uses a "
                    "handle meanwhile (mf2_nx: the audio thread stood still 30-80 ms and the sound ran dry). false: the "
                    "kernel's global critical region, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// Port 1015 (torchlight-nx's nfsmw-sdk.patch, 2026-12-26; reworked): see rex/filesystem/rename_rule.h and Entry::Rename.
REXCVAR_DEFINE_BOOL(filesystem_rename_replace, true, "Filesystem",
                    "A guest rename onto a name that is taken does what the 360 does: with the caller's replace flag the "
                    "file there is replaced (Horizon's own rename refuses a taken name, so a save written as .tmp and "
                    "renamed over the old one was lost), without it the call fails with a name collision (Windows "
                    "replaced it). false: the host's rename decides, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace rex::filesystem {

std::recursive_mutex& fs_critical_region::mutex() {
  static std::recursive_mutex own;
  static std::recursive_mutex& chosen =
      REXCVAR_GET(filesystem_own_lock) ? own : rex::thread::global_critical_region::mutex();
  return chosen;
}

Entry::Entry(Device* device, Entry* parent, const std::string_view path)
    : device_(device),
      parent_(parent),
      path_(path),
      attributes_(0),
      size_(0),
      allocation_size_(0),
      create_timestamp_(0),
      access_timestamp_(0),
      write_timestamp_(0) {
  assert_not_null(device);
  absolute_path_ = rex::string::utf8_join_guest_paths(device->mount_path(), path);
  name_ = rex::string::utf8_find_name_from_guest_path(path);
}

Entry::~Entry() = default;

void Entry::Dump(rex::string::StringBuffer* string_buffer, int indent) {
  for (int i = 0; i < indent; ++i) {
    string_buffer->Append(' ');
  }
  string_buffer->Append(name());
  string_buffer->Append('\n');
  for (auto& child : children_) {
    child->Dump(string_buffer, indent + 2);
  }
}

bool Entry::is_read_only() const {
  return device_->is_read_only();
}

Entry* Entry::GetChild(const std::string_view name) {
  auto fs_lock = fs_region_.Acquire();
  // The size test is exact, not just a hint: the fold is ASCII-only, so any two
  // names it calls equal hold the same bytes per codepoint. A game directory can hold thousands
  // (port 1479: and names of one length, NAME_0001 on, so the rest is compared without the UTF-8 decode too).
  auto it = std::find_if(children_.cbegin(), children_.cend(), [&](const auto& child) {
    return SameName(child->name(), name);
  });
  if (it == children_.cend()) {
    return nullptr;
  }
  return (*it).get();
}

Entry* Entry::ResolvePath(const std::string_view path) {
  // Walk the path, one separator at a time.
  Entry* entry = this;
  for (auto& part : rex::string::utf8_split_path(path)) {
    entry = entry->GetChild(part);
    if (!entry) {
      // Not found.
      return nullptr;
    }
  }
  return entry;
}

Entry* Entry::IterateChildren(const rex::filesystem::WildcardEngine& engine,
                              size_t* current_index) {
  auto fs_lock = fs_region_.Acquire();
  while (*current_index < children_.size()) {
    auto& child = children_[*current_index];
    *current_index = *current_index + 1;
    if (engine.Match(child->name())) {
      return child.get();
    }
  }
  return nullptr;
}

Entry* Entry::CreateEntry(const std::string_view name, uint32_t attributes) {
  auto fs_lock = fs_region_.Acquire();
  if (is_read_only()) {
    return nullptr;
  }
  if (GetChild(name)) {
    // Already exists.
    return nullptr;
  }
  auto entry = CreateEntryInternal(name, attributes);
  if (!entry) {
    return nullptr;
  }
  children_.push_back(std::move(entry));
  // TODO(benvanik): resort? would break iteration?
  Touch();
  return children_.back().get();
}

bool Entry::Delete(Entry* entry) {
  auto fs_lock = fs_region_.Acquire();
  if (is_read_only()) {
    return false;
  }
  if (entry->parent() != this || entry->replaced_) {  // port 1015: a replaced file's host file is another's now
    return false;
  }
  if (!DeleteEntryInternal(entry)) {
    return false;
  }
  for (auto it = children_.begin(); it != children_.end(); ++it) {
    if (it->get() == entry) {
      children_.erase(it);
      break;
    }
  }
  Touch();
  return true;
}

bool Entry::Delete() {
  assert_not_null(parent_);
  return parent_->Delete(this);
}

X_STATUS File::Rename(const std::filesystem::path& file_path, bool replace_existing) {
  return entry()->Rename(file_path, replace_existing);
}

X_STATUS Entry::Rename(const std::filesystem::path& file_path, bool replace_existing) {
  auto fs_lock = fs_region_.Acquire();
  // Store the string so split path string_views remain valid.
  const std::string path_str = rex::path_to_utf8(file_path);
  std::vector<std::string_view> path_parts = rex::string::utf8_split_path(path_str);
  if (!path_parts.empty()) {
    // Drop root path (for example, "game:").
    path_parts.erase(path_parts.begin());
  }

  const std::string guest_path = rex::string::utf8_join_guest_paths(path_parts);
  // Port 1015: the folder the file goes to, and the entry that has the new name there now (only one already in memory
  // matters: no look at the card for it). Null with the key off.
  static const bool replace_on = REXCVAR_GET(filesystem_rename_replace);
  Entry* const folder =
      replace_on ? device_->ResolvePath(rex::string::utf8_find_base_guest_path(guest_path)) : nullptr;
  Entry* const target =
      folder ? folder->GetChild(rex::string::utf8_find_name_from_guest_path(guest_path)) : nullptr;

  X_STATUS status = RenameEntryInternal(path_parts, replace_existing);
  if (status != X_STATUS_SUCCESS) {
    return status;
  }
  if (replace_on) {
    // The replaced file's entry goes out of the tree (a lookup found the old one, with the old size, before the renamed
    // one), and the renamed one moves to the folder it is in now (it stayed in the listing of its old folder).
    if (target && target != this) {
      folder->RetireChild(target);
    }
    if (folder && parent_ && folder != parent_ && folder != this) {
      if (auto self = parent_->TakeChild(this)) {
        parent_ = folder;
        folder->children_.push_back(std::move(self));
      }
    }
  }
  absolute_path_ = rex::string::utf8_join_guest_paths(device_->mount_path(), guest_path);
  path_ = guest_path;
  name_ = rex::path_to_utf8(file_path.filename());
  return X_STATUS_SUCCESS;
}

std::unique_ptr<Entry> Entry::TakeChild(const Entry* child) {
  for (auto it = children_.begin(); it != children_.end(); ++it) {
    if (it->get() == child) {
      auto taken = std::move(*it);
      children_.erase(it);
      return taken;
    }
  }
  return nullptr;
}

void Entry::RetireChild(Entry* child) {
  if (auto taken = TakeChild(child)) {
    taken->replaced_ = true;
    taken->delete_on_close_ = false;
    replaced_children_.push_back(std::move(taken));
  }
}

void Entry::Touch() {
  // TODO(benvanik): update timestamps.
}

}  // namespace rex::filesystem
