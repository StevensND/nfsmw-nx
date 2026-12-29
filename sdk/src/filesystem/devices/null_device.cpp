/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2021 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#include <rex/filesystem/devices/null_entry.h>

#include <rex/filesystem.h>
#include <rex/cvar.h>
#include <rex/filesystem/devices/null_device.h>
#include <rex/logging.h>
#include <rex/math.h>
#include <rex/string.h>

// Port 1258 (tekken6-nx): its Cache1 check wants 0x40 (clusters of 0x8000 bytes); STFC's own code 0x10000.
REXCVAR_DEFINE_INT32(filesystem_null_device_sectors, 0x80, "Filesystem",
                     "Sectors of 512 bytes in a cluster of the raw disk partitions a game finds (Partition0, Cache0, Cache1; "
                     "they hold nothing). 128 as before; 64 for Tekken 6")
    .range(1, 0x8000)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace rex::filesystem {

uint32_t NullDevice::sectors_per_allocation_unit() const {
  return uint32_t(REXCVAR_GET(filesystem_null_device_sectors));
}

NullDevice::NullDevice(const std::string& mount_path,
                       const std::initializer_list<std::string>& null_paths)
    : Device(mount_path), null_paths_(null_paths), name_("NullDevice") {}

NullDevice::~NullDevice() = default;

bool NullDevice::Initialize() {
  auto root_entry = new NullEntry(this, nullptr, "");
  root_entry->attributes_ = kFileAttributeDirectory;
  root_entry_ = std::unique_ptr<Entry>(root_entry);

  for (auto path : null_paths_) {
    auto child = NullEntry::Create(this, root_entry, path);
    root_entry->children_.push_back(std::unique_ptr<Entry>(child));
  }
  return true;
}

void NullDevice::Dump(string::StringBuffer* string_buffer) {
  auto fs_lock = fs_region_.Acquire();
  root_entry_->Dump(string_buffer, 0);
}

Entry* NullDevice::ResolvePath(const std::string_view path) {
  REXFS_DEBUG("NullDevice::ResolvePath({})", path);

  auto root = root_entry_.get();
  if (path.empty()) {
    return root_entry_.get();
  }

  for (auto& child : root->children()) {
    if (!rex::string::compare_case(child->path().c_str(), path.data())) {
      return child.get();
    }
  }

  return nullptr;
}

}  // namespace rex::filesystem
