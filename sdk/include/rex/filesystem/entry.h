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

#pragma once

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include <rex/filesystem.h>
#include <rex/filesystem/fs_lock.h>  // port 1013
#include <rex/filesystem/wildcard.h>
#include <rex/memory/mapped_memory.h>
#include <rex/string/buffer.h>
#include <rex/system/xtypes.h>

namespace rex::system {
class KernelState;
class XFile;
}  // namespace rex::system

namespace rex::filesystem {

class Device;
class File;

// Matches https://source.winehq.org/source/include/winternl.h#1591.
enum class FileAction {
  kSuperseded = 0,
  kOpened = 1,
  kCreated = 2,
  kOverwritten = 3,
  kExists = 4,
  kDoesNotExist = 5,
};

enum class FileDisposition {
  // If exist replace, else create.
  kSuperscede = 0,
  // If exist open, else error.
  kOpen = 1,
  // If exist error, else create.
  kCreate = 2,
  // If exist open, else create.
  kOpenIf = 3,
  // If exist open and overwrite, else error.
  kOverwrite = 4,
  // If exist open and overwrite, else create.
  kOverwriteIf = 5,
};

// Reuse rex::filesystem definition.
using FileAccess = rex::filesystem::FileAccess;

enum FileAttributeFlags : uint32_t {
  kFileAttributeNone = 0x0000,
  kFileAttributeReadOnly = 0x0001,
  kFileAttributeHidden = 0x0002,
  kFileAttributeSystem = 0x0004,
  kFileAttributeDirectory = 0x0010,
  kFileAttributeArchive = 0x0020,
  kFileAttributeDevice = 0x0040,
  kFileAttributeNormal = 0x0080,
  kFileAttributeTemporary = 0x0100,
  kFileAttributeCompressed = 0x0800,
  kFileAttributeEncrypted = 0x4000,
};

class Entry {
 public:
  virtual ~Entry();

  void Dump(rex::string::StringBuffer* string_buffer, int indent);

  Device* device() const { return device_; }
  Entry* parent() const { return parent_; }
  const std::string& path() const { return path_; }
  const std::string& absolute_path() const { return absolute_path_; }
  const std::string& name() const { return name_; }
  uint32_t attributes() const { return attributes_; }
  size_t size() const { return size_; }
  size_t allocation_size() const { return allocation_size_; }
  // Port 548 (fnxf_xiii-2, 2026-11-18): an entry made from a quick listing (ListFilesQuick) gets its timestamps from the
  // disk the first time any of them is asked for (LoadTimes).
  uint64_t create_timestamp() const {
    if (times_pending_) const_cast<Entry*>(this)->LoadTimes();
    return create_timestamp_;
  }
  uint64_t access_timestamp() const {
    if (times_pending_) const_cast<Entry*>(this)->LoadTimes();
    return access_timestamp_;
  }
  uint64_t write_timestamp() const {
    if (times_pending_) const_cast<Entry*>(this)->LoadTimes();
    return write_timestamp_;
  }
  bool delete_on_close() const { return delete_on_close_; }

  virtual bool SetAttributes([[maybe_unused]] uint64_t attributes) { return false; }
  virtual bool SetCreateTimestamp([[maybe_unused]] uint64_t timestamp) { return false; }
  virtual bool SetAccessTimestamp([[maybe_unused]] uint64_t timestamp) { return false; }
  virtual bool SetWriteTimestamp([[maybe_unused]] uint64_t timestamp) { return false; }
  void SetForDeletion(bool delete_on_close) { delete_on_close_ = delete_on_close; }

  bool is_read_only() const;

  Entry* GetChild(const std::string_view name);
  /// Walks @p path component-by-component starting from this entry.
  /// Returns this entry when @p path is empty (i.e. zero path components),
  /// nullptr if any intermediate component does not exist.
  Entry* ResolvePath(const std::string_view path);

  const std::vector<std::unique_ptr<Entry>>& children() const { return children_; }
  size_t child_count() const { return children_.size(); }
  Entry* IterateChildren(const rex::filesystem::WildcardEngine& engine, size_t* current_index);

  Entry* CreateEntry(const std::string_view name, uint32_t attributes);
  bool Delete(Entry* entry);
  bool Delete();
  virtual bool Truncate() { return false; }
  // 'replace_existing': a file that has the new name is replaced (port 1015; false: a name collision).
  X_STATUS Rename(const std::filesystem::path& file_path, bool replace_existing);
  void Touch();

  // If successful, out_file points to a new file. When finished, call
  // file->Destroy()
  virtual X_STATUS Open(uint32_t desired_access, File** out_file) = 0;

  virtual bool can_map() const { return false; }
  virtual std::unique_ptr<memory::MappedMemory> OpenMapped(memory::MappedMemory::Mode mode,
                                                           size_t offset = 0, size_t length = 0) {
    (void)mode;
    (void)offset;
    (void)length;
    return nullptr;
  }
  virtual void update() { return; }
  virtual void LoadTimes() { times_pending_ = false; }  // port 548: HostPathEntry reads them from the disk

 protected:
  Entry(Device* device, Entry* parent, const std::string_view path);

  // Port 1015: a child out of the listing (null when it is none), and one that a rename replaced (replaced_children_).
  std::unique_ptr<Entry> TakeChild(const Entry* child);
  void RetireChild(Entry* child);

  virtual std::unique_ptr<Entry> CreateEntryInternal(const std::string_view name,
                                                     uint32_t attributes) {
    (void)name;
    (void)attributes;
    return nullptr;
  }
  virtual bool DeleteEntryInternal(Entry* entry) {
    (void)entry;
    return false;
  }
  virtual X_STATUS RenameEntryInternal(const std::vector<std::string_view>& path_parts, bool replace_existing) {
    (void)path_parts;
    (void)replace_existing;
    return X_STATUS_NOT_SUPPORTED;
  }

  fs_critical_region fs_region_;  // port 1013: the file system's own lock
  Device* device_;
  Entry* parent_;
  std::string path_;
  std::string absolute_path_;
  std::string name_;
  uint32_t attributes_;  // FileAttributeFlags
  size_t size_;
  size_t allocation_size_;
  uint64_t create_timestamp_;
  uint64_t access_timestamp_;
  uint64_t write_timestamp_;
  std::vector<std::unique_ptr<Entry>> children_;
  bool delete_on_close_ = false;
  // Port 1015: files a rename replaced or that moved away. Kept until their folder's entry goes: an open guest file may
  // still point at one. 'replaced_': it no longer owns a host file, so deleting it must not delete the new one.
  std::vector<std::unique_ptr<Entry>> replaced_children_;
  bool replaced_ = false;
  bool times_pending_ = false;  // port 548: made from a quick listing, LoadTimes not called yet
};

}  // namespace rex::filesystem
