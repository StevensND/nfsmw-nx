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

#include <algorithm>
#include <atomic>  // port 568
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>

#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/filesystem/devices/host_path_device.h>
#include <rex/filesystem/no_throw.h>  // port 2071
#include <rex/filesystem/vfs.h>
#include <rex/kernel/xam/content_create_rule.h>  // port 1763
#include <rex/kernel/xam/overlapped_rules.h>  // port 1010
#include <rex/kernel/xam/private.h>
#include <rex/logging.h>
#include <rex/math.h>
#include <rex/hook.h>
#include <rex/types.h>
#include <rex/string.h>
#include <rex/system/kernel_state.h>
#include <rex/system/thread_state.h>  // port 1010
#include <rex/system/xam/content_device.h>
#include <rex/system/xenumerator.h>
#include <rex/system/xthread.h>  // port 1010
#include <rex/system/xtypes.h>

REXCVAR_DEFINE_UINT32(license_mask, 0, "Kernel", "Set license mask for activated content");
// Port 912 (evil_within-nx dbd9f88a, 2d6dd2be): XamContentResolve answers with a path.
REXCVAR_DEFINE_BOOL(xam_content_resolve, false, "Kernel",
                    "XamContentResolve answers for content that exists in the content folder (the package's .header "
                    "file, or the first file in its folder) with a VFS path under \\Device\\ContentResolve (a "
                    "view of the content root, registered on first use) that the game can open. "
                    "false, or content not found: 'not found', as before (port 568). Off by default: a game that asks "
                    "for DLC it has installed takes its 'DLC present' path once this answers");
// Port 1010 (kanelynch-nx 4cf8bd86, iqbalriz; spongebob-nx has it too, 2026-12-26): with an overlapped, the create or
// open ran on the dispatch thread and wrote the disposition and the license mask when it ended. Both may lie in the
// caller's own stack frame, and the caller may return at once (Kane & Lynch's DLC open, sub_8257DF98: r1+88 and r1+84):
// the late write then landed in whatever frame was there by then, and 3 of 6 console starts crashed (a call to 0, a
// stale list pointer). Now such an operation runs in the call, while that frame is live, and only the overlapped's
// completion (result, event, APC) is deferred. Unlike the peer's, only when an output is on the caller's stack (or the
// stack is unknown): every other caller keeps the deferred open, which does not hold up its thread.
REXCVAR_DEFINE_BOOL(xam_content_create_outputs_now, true, "Kernel",
                    "XamContentCreate with an overlapped whose disposition or license mask pointer is on the caller's "
                    "stack: the create or open is done in the call, so both are written while that frame is live; the "
                    "overlapped still completes later (kanelynch-nx: a late write into a frame the caller had left "
                    "crashed the game). false: always deferred, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1763 (svr2007-nx, seaman-271, who has them from WWE-SVR2007-RECOMP; 2026-12-27): three things SmackDown vs. Raw 2007 needs of its saves,
// each a key of its own and off: what the 360 does in the first two cases is not known from another source, and the third holds
// up the calling thread for the length of a create or an open.
REXCVAR_DEFINE_BOOL(xam_content_reopen_root, false, "Kernel",
                    "XamContentCreate closes a package still open under the same root name first, in every mode, as CREATE_ALWAYS "
                    "does (SmackDown vs. Raw 2007 opens its profile again without closing it). false: such a call fails with "
                    "ALREADY_EXISTS, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(xam_content_create_always_keeps, false, "Kernel",
                    "XamContentCreate with CREATE_ALWAYS opens a package that exists with the files it has (SmackDown vs. Raw 2007 "
                    "opens its save so every time and writes only what changed: a new package lost the rest). false: a new, "
                    "empty package, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(xam_content_create_in_call, false, "Kernel",
                    "XamContentCreate with an overlapped always does its work in the call, wherever its outputs lie (a game that "
                    "reads the disposition right after the call, before the overlapped is complete, found 0); the overlapped "
                    "still completes later. false: only as xam_content_create_outputs_now says")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace rex {
namespace kernel {
namespace xam {
using namespace rex::system;
using namespace rex::system::xam;

u32 XamContentGetLicenseMask_entry(mapped_u32 mask_ptr, mapped_void overlapped_ptr) {
  // Each bit in the mask represents a granted license. Available licenses
  // seems to vary from game to game, but most appear to use bit 0 to indicate
  // if the game is purchased or not.
  *mask_ptr = REXCVAR_GET(license_mask);

  if (overlapped_ptr) {
    REX_KERNEL_STATE()->CompleteOverlappedImmediate(overlapped_ptr.guest_address(),
                                                    X_ERROR_SUCCESS);
    return X_ERROR_IO_PENDING;
  } else {
    return X_ERROR_SUCCESS;
  }
}

// Port 912: the answer of XamContentResolve for content on the host, or X_ERROR_NOT_FOUND-like codes; 'path' is the VFS path.
static u32 ResolveContentPath(const XCONTENT_DATA& content, uint32_t buffer_size, char* out) {
  XCONTENT_AGGREGATE_DATA data(content);
  auto* state = REX_KERNEL_STATE();
  auto* content_manager = state ? state->content_manager() : nullptr;
  auto* fs = state ? state->file_system() : nullptr;
  if (!content_manager || !fs || !state->user_profile())
    return X_ERROR_NOT_FOUND;
  uint64_t xuid = (data.content_type == XContentType::kMarketplaceContent) ? 0 : state->user_profile()->xuid();
  if (!content_manager->ContentExists(xuid, data)) {
    if (xuid == 0 || !content_manager->ContentExists(0, data))
      return X_ERROR_FILE_NOT_FOUND;
    xuid = 0;
  }
  {
    static std::mutex s_mutex;
    static rex::filesystem::VirtualFileSystem* s_registered = nullptr;
    std::lock_guard lock(s_mutex);
    if (s_registered != fs) {
      auto dev = std::make_unique<rex::filesystem::HostPathDevice>(
          "\\Device\\ContentResolve", content_manager->root_path(), false, /*allow_share_delete=*/true);
      if (!dev->Initialize() || !fs->RegisterDevice(std::move(dev)))
        return X_ERROR_FILE_NOT_FOUND;
      s_registered = fs;
    }
  }
  std::error_code ec;
  std::filesystem::path host_file =
      content_manager->ResolvePackageHeaderPath(data.file_name(), xuid, data.title_id, data.content_type);
  if (!std::filesystem::is_regular_file(host_file, ec))
    content_manager->WriteContentHeaderFile(xuid, data);
  if (!std::filesystem::is_regular_file(host_file, ec)) {
    const auto pkg_dir = content_manager->ResolvePackagePath(xuid, data);
    std::error_code walk_error;
    rex::filesystem::WalkFolder(pkg_dir, walk_error, [&](const std::filesystem::directory_entry& entry) {
      if (!entry.is_regular_file(ec)) return true;
      host_file = entry.path();
      return false;
    });
  }
  if (!std::filesystem::is_regular_file(host_file, ec))
    return X_ERROR_FILE_NOT_FOUND;
  std::filesystem::path rel = std::filesystem::relative(host_file, content_manager->root_path(), ec);
  if (ec || rel.empty())
    return X_ERROR_FILE_NOT_FOUND;
  std::string rel_str = rex::path_to_utf8(rel);
  std::replace(rel_str.begin(), rel_str.end(), '/', '\\');
  const std::string vfs_path = "\\Device\\ContentResolve\\" + rel_str;
  if (vfs_path.size() + 1 > buffer_size)
    return X_ERROR_INSUFFICIENT_BUFFER;
  fs->ResolvePath(vfs_path);
  std::memcpy(out, vfs_path.c_str(), vfs_path.size() + 1);
  REXKRNL_DEBUG("XamContentResolve: '{}' -> '{}'", data.file_name(), vfs_path);
  return X_ERROR_SUCCESS;
}

u32 XamContentResolve_entry(u32 user_index, mapped_void content_data_ptr, mapped_void buffer_ptr,
                            u32 buffer_size, u32 unk1, u32 unk2, u32 unk3) {
  auto content_data = content_data_ptr.as<XCONTENT_DATA*>();
  // Port 912: with xam_content_resolve on, content that exists is answered with its VFS path; else (and when it does not
  // exist) the answer below, as before.
  static const bool resolve_on = REXCVAR_GET(xam_content_resolve);
  if (resolve_on && content_data && buffer_ptr && buffer_size != 0) {
    const u32 result = ResolveContentPath(*content_data, buffer_size, buffer_ptr.as<char*>());
    if (result == X_ERROR_SUCCESS || result == X_ERROR_INSUFFICIENT_BUFFER)
      return result;
  }

  // Result of buffer_ptr is sent to RtlInitAnsiString.
  // buffer_size is usually 260 (max path).
  // Games expect zero if resolve was successful.
  // Port 568 (fnv-nx): no assert (a debug build stopped here; Fallout: New Vegas calls it for its DLC), the content
  // named in the warning, the first 8 times.
  static std::atomic<uint32_t> told{0};
  if (told.fetch_add(1, std::memory_order_relaxed) < 8)
    REXKRNL_WARN("XamContentResolve unimplemented (user {}, '{}', type {:08X}): not found", uint32_t(user_index),
                 content_data ? content_data->file_name() : std::string("?"),
                 content_data ? uint32_t(content_data->content_type.get()) : 0u);
  return X_ERROR_NOT_FOUND;
}

// https://github.com/MrColdbird/gameservice/blob/master/ContentManager.cpp
// https://github.com/LestaD/SourceEngine2007/blob/master/se2007/engine/xboxsystem.cpp#L499
u32 XamContentCreateEnumerator_entry(u32 user_index, u32 device_id, u32 content_type,
                                     u32 content_flags, u32 items_per_enumerate,
                                     mapped_u32 buffer_size_ptr, mapped_u32 handle_out) {
  assert_not_null(handle_out);

  auto device_info = device_id == 0 ? nullptr : GetDummyDeviceInfo(device_id);
  if ((device_id && device_info == nullptr) || !handle_out) {
    if (buffer_size_ptr) {
      *buffer_size_ptr = 0;
    }
    return X_E_INVALIDARG;
  }

  if (buffer_size_ptr) {
    *buffer_size_ptr = sizeof(XCONTENT_DATA) * items_per_enumerate;
  }

  uint64_t xuid = REX_KERNEL_STATE()->user_profile()->xuid();

  auto e = make_object<XStaticEnumerator<XCONTENT_DATA>>(REX_KERNEL_STATE(), items_per_enumerate);
  auto result = e->Initialize(0xFF, 0xFE, 0x20005, 0x20007, 0);
  if (XFAILED(result)) {
    return result;
  }

  if (!device_info || device_info->device_id == DummyDeviceId::HDD) {
    // Enumerate user-specific content
    auto content_datas = REX_KERNEL_STATE()->content_manager()->ListContent(
        static_cast<uint32_t>(DummyDeviceId::HDD), xuid, XContentType(uint32_t(content_type)));
    for (const auto& content_data : content_datas) {
      auto item = e->AppendItem();
      *item = content_data;
    }

    // Also enumerate common content (xuid=0)
    if (xuid != 0) {
      auto common_datas = REX_KERNEL_STATE()->content_manager()->ListContent(
          static_cast<uint32_t>(DummyDeviceId::HDD), 0, XContentType(uint32_t(content_type)));
      for (const auto& content_data : common_datas) {
        auto item = e->AppendItem();
        *item = content_data;
      }
    }
  }

  if (!device_info || device_info->device_id == DummyDeviceId::ODD) {
    // TODO(gibbed): disc drive content
  }

  REXKRNL_DEBUG("XamContentCreateEnumerator: added {} items to enumerator", e->item_count());

  *handle_out = e->handle();
  return X_ERROR_SUCCESS;
}

enum class kDispositionState : uint32_t { Unknown = 0, Create = 1, Open = 2 };

// Port 1010: does this guest pointer point into the stack of the thread that makes the call?
static bool OnCallerStack(uint32_t output) {
  auto* thread = XThread::GetCurrentThread();
  auto* ts = rex::runtime::ThreadState::Get();
  if (!output || !thread || !thread->is_guest_thread() || !ts || !ts->context()) {
    return false;
  }
  const auto* kt = thread->guest_object<X_KTHREAD>();
  return OutputOnCallerStack(output, ts->context()->r1.u32, kt ? uint32_t(kt->stack_limit) : 0,
                             kt ? uint32_t(kt->stack_base) : 0);
}

u32 xeXamContentCreate(u32 user_index, mapped_string root_name, mapped_void content_data_ptr,
                       u32 content_data_size, u32 flags, mapped_u32 disposition_ptr,
                       mapped_u32 license_mask_ptr, u32 cache_size, u64 content_size,
                       mapped_void overlapped_ptr) {
  uint64_t xuid = REX_KERNEL_STATE()->user_profile()->xuid();

  XCONTENT_AGGREGATE_DATA content_data;
  if (content_data_size == sizeof(XCONTENT_DATA)) {
    content_data = *content_data_ptr.as<XCONTENT_DATA*>();
  } else if (content_data_size == sizeof(XCONTENT_AGGREGATE_DATA)) {
    content_data = *content_data_ptr.as<XCONTENT_AGGREGATE_DATA*>();
  } else {
    assert_always();
    return X_ERROR_INVALID_PARAMETER;
  }

  if (content_data.content_type == XContentType::kMarketplaceContent) {
    xuid = 0;
  }

  auto content_manager = REX_KERNEL_STATE()->content_manager();

  if (overlapped_ptr && disposition_ptr) {
    *disposition_ptr = 0;
  }

  auto run = [content_manager, xuid, root_name = std::string(root_name.value()), flags,
              content_data, disposition_ptr,
              license_mask_ptr](uint32_t& extended_error, uint32_t& length) -> X_RESULT {
    X_RESULT result = X_ERROR_INVALID_PARAMETER;
    kDispositionState disposition = kDispositionState::Unknown;
    const ContentCreateSteps steps = ContentCreateStepsFor(flags & 0xF, REXCVAR_GET(xam_content_reopen_root),
                                                           REXCVAR_GET(xam_content_create_always_keeps));  // port 1763
    if (steps.close_root && (flags & 0xF) != 5) {
      // Close any existing mount under this root name first.
      // Games may reuse the same root without explicitly closing.
      content_manager->CloseContent(root_name);
    }
    switch (flags & 0xF) {
      case 1:  // CREATE_NEW
               // Fail if exists.
        if (content_manager->ContentExists(xuid, content_data)) {
          result = X_ERROR_ALREADY_EXISTS;
        } else {
          disposition = kDispositionState::Create;
        }
        break;
      case 2:  // CREATE_ALWAYS
               // Overwrite existing, if any.
        // (The root was closed above.)
        if (steps.set_aside && content_manager->ContentExists(xuid, content_data)) {
          // blur-nx 1.0.2 (2026-11-26, GitHub issue #9): set aside until the new one is closed, not deleted (a game
          // closed while writing it left the save empty); ContentManager::SetAsideContent.
          content_manager->SetAsideContent(xuid, content_data);
        }
        // Check filesystem state after deletion attempt to decide
        // whether to create fresh or open existing.
        if (content_manager->ContentExists(xuid, content_data)) {
          disposition = kDispositionState::Open;
        } else {
          disposition = kDispositionState::Create;
        }
        break;
      case 3:  // OPEN_EXISTING
               // Open only if exists.
        if (!content_manager->ContentExists(xuid, content_data)) {
          result = X_ERROR_PATH_NOT_FOUND;
        } else {
          disposition = kDispositionState::Open;
        }
        break;
      case 4:  // OPEN_ALWAYS
               // Create if needed.
        if (!content_manager->ContentExists(xuid, content_data)) {
          disposition = kDispositionState::Create;
        } else {
          disposition = kDispositionState::Open;
        }
        break;
      case 5:  // TRUNCATE_EXISTING
               // Fail if doesn't exist, if does exist delete and recreate.
        if (!content_manager->ContentExists(xuid, content_data)) {
          result = X_ERROR_PATH_NOT_FOUND;
        } else {
          content_manager->CloseContent(root_name);
          content_manager->SetAsideContent(xuid, content_data);  // blur-nx 1.0.2 (issue #9), as CREATE_ALWAYS
          if (content_manager->ContentExists(xuid, content_data)) {
            disposition = kDispositionState::Open;
          } else {
            disposition = kDispositionState::Create;
          }
        }
        break;
      default:
        assert_unhandled_case(flags & 0xF);
        break;
    }

    uint32_t content_license = 0;
    if (disposition == kDispositionState::Create) {
      result = content_manager->CreateContent(root_name, xuid, content_data);
      // mk9-nx (2026-10-29; port 56): == X_ERROR_SUCCESS (CreateContent returns Win32 errors, which pass XSUCCEEDED):
      // a create that failed (ALREADY_EXISTS, ACCESS_DENIED) wrote the header anyway, over another package's or for none.
      if (result == X_ERROR_SUCCESS) {
        content_manager->WriteContentHeaderFile(xuid, content_data);
      }
    } else if (disposition == kDispositionState::Open) {
      result = content_manager->OpenContent(root_name, xuid, content_data, content_license);
    }

    if (license_mask_ptr && XSUCCEEDED(result)) {
      *license_mask_ptr = content_license;
    }

    if (disposition_ptr) {
      *disposition_ptr = static_cast<uint32_t>(disposition);
    }

    // What the game asks for and what we answer, in one line. It is the only place where both paths
    // are visible: the one that gets to create or open (which also leaves its own trace) and the one
    // cut short because the content "does not exist", which used to be silent.
    REXKRNL_INFO("[save] XamContentCreate root '{}' content '{}' type {:08X} mode {} -> {} (result {:08X})",
                 root_name, content_data.file_name(), static_cast<uint32_t>(content_data.content_type.get()), flags & 0xF,
                 disposition == kDispositionState::Create  ? "create"
                 : disposition == kDispositionState::Open  ? "open"
                                                           : "none",
                 uint32_t(result));

    extended_error = X_HRESULT_FROM_WIN32(result);
    length = static_cast<uint32_t>(disposition);
    return result;
  };

  if (!overlapped_ptr) {
    uint32_t extended_error, length;
    return run(extended_error, length);
  } else {
    // Port 1010: see xam_content_create_outputs_now.
    static const bool outputs_now = REXCVAR_GET(xam_content_create_outputs_now);
    static const bool in_call = REXCVAR_GET(xam_content_create_in_call);  // port 1763
    if (ContentCreateInCall(outputs_now,
                            outputs_now && !in_call &&
                                (OnCallerStack(disposition_ptr.guest_address()) ||
                                 OnCallerStack(license_mask_ptr.guest_address())),
                            in_call)) {
      uint32_t extended_error = 0, length = 0;
      const X_RESULT result = run(extended_error, length);
      REX_KERNEL_STATE()->CompleteOverlappedDeferredEx(
          [result, extended_error, length](uint32_t& out_extended_error, uint32_t& out_length) -> X_RESULT {
            out_extended_error = extended_error;
            out_length = length;
            return result;
          },
          overlapped_ptr.guest_address());
      return X_ERROR_IO_PENDING;
    }
    REX_KERNEL_STATE()->CompleteOverlappedDeferredEx(run, overlapped_ptr.guest_address());
    return X_ERROR_IO_PENDING;
  }
}

u32 XamContentCreateEx_entry(u32 user_index, mapped_string root_name, mapped_void content_data_ptr,
                             u32 flags, mapped_u32 disposition_ptr, mapped_u32 license_mask_ptr,
                             u32 cache_size, u64 content_size, mapped_void overlapped_ptr) {
  return xeXamContentCreate(user_index, root_name, content_data_ptr, sizeof(XCONTENT_DATA), flags,
                            disposition_ptr, license_mask_ptr, cache_size, content_size,
                            overlapped_ptr);
}

u32 XamContentCreate_entry(u32 user_index, mapped_string root_name, mapped_void content_data_ptr,
                           u32 flags, mapped_u32 disposition_ptr, mapped_u32 license_mask_ptr,
                           mapped_void overlapped_ptr) {
  return xeXamContentCreate(user_index, root_name, content_data_ptr, sizeof(XCONTENT_DATA), flags,
                            disposition_ptr, license_mask_ptr, 0, 0, overlapped_ptr);
}

u32 XamContentCreateInternal_entry(mapped_string root_name, mapped_void content_data_ptr, u32 flags,
                                   mapped_u32 disposition_ptr, mapped_u32 license_mask_ptr,
                                   u32 cache_size, u64 content_size, mapped_void overlapped_ptr) {
  return xeXamContentCreate(0xFE, root_name, content_data_ptr, sizeof(XCONTENT_AGGREGATE_DATA),
                            flags, disposition_ptr, license_mask_ptr, cache_size, content_size,
                            overlapped_ptr);
}

u32 XamContentOpenFile_entry(u32 user_index, mapped_string root_name, mapped_string path, u32 flags,
                             mapped_u32 disposition_ptr, mapped_u32 license_mask_ptr,
                             mapped_void overlapped_ptr) {
  // TODO(gibbed): arguments assumed based on XamContentCreate.
  return X_ERROR_FILE_NOT_FOUND;
}

u32 XamContentFlush_entry(mapped_string root_name, mapped_void overlapped_ptr) {
  X_RESULT result = X_ERROR_SUCCESS;
  if (overlapped_ptr) {
    REX_KERNEL_STATE()->CompleteOverlappedImmediate(overlapped_ptr.guest_address(), result);
    return X_ERROR_IO_PENDING;
  } else {
    return result;
  }
}

u32 XamContentClose_entry(mapped_string root_name, mapped_void overlapped_ptr) {
  // Closes a previously opened root from XamContentCreate*.
  auto result = REX_KERNEL_STATE()->content_manager()->CloseContent(root_name.value());
  if (result != X_ERROR_SUCCESS) {
    REXKRNL_WARN("[save] XamContentClose root '{}': was not open (result {:08X})",
                 root_name.value(), uint32_t(result));
  }

  if (overlapped_ptr) {
    REX_KERNEL_STATE()->CompleteOverlappedImmediate(overlapped_ptr.guest_address(), result);
    return X_ERROR_IO_PENDING;
  } else {
    return result;
  }
}

u32 XamContentGetCreator_entry(u32 user_index, mapped_void content_data_ptr,
                               mapped_u32 is_creator_ptr, mapped_u64 creator_xuid_ptr,
                               mapped_void overlapped_ptr) {
  auto result = X_ERROR_SUCCESS;

  uint64_t xuid = REX_KERNEL_STATE()->user_profile()->xuid();
  XCONTENT_AGGREGATE_DATA content_data = *content_data_ptr.as<XCONTENT_DATA*>();

  bool content_exists = REX_KERNEL_STATE()->content_manager()->ContentExists(xuid, content_data);

  if (content_exists) {
    if (content_data.content_type == XContentType::kSavedGame) {
      // User always creates saves.
      *is_creator_ptr = 1;
      if (creator_xuid_ptr) {
        *creator_xuid_ptr = xuid;
      }
    } else {
      *is_creator_ptr = 0;
      if (creator_xuid_ptr) {
        *creator_xuid_ptr = 0;
      }
    }
  } else {
    result = X_ERROR_PATH_NOT_FOUND;
  }

  if (overlapped_ptr) {
    REX_KERNEL_STATE()->CompleteOverlappedImmediate(overlapped_ptr.guest_address(), result);
    return X_ERROR_IO_PENDING;
  } else {
    return result;
  }
}

u32 XamContentGetThumbnail_entry(u32 user_index, mapped_void content_data_ptr,
                                 mapped_void buffer_ptr, mapped_u32 buffer_size_ptr,
                                 mapped_void overlapped_ptr) {
  assert_not_null(buffer_size_ptr);
  uint32_t buffer_size = *buffer_size_ptr;
  uint64_t xuid = REX_KERNEL_STATE()->user_profile()->xuid();
  XCONTENT_AGGREGATE_DATA content_data = *content_data_ptr.as<XCONTENT_DATA*>();

  // Get thumbnail (if it exists).
  std::vector<uint8_t> buffer;
  auto result =
      REX_KERNEL_STATE()->content_manager()->GetContentThumbnail(xuid, content_data, &buffer);

  *buffer_size_ptr = uint32_t(buffer.size());

  if (XSUCCEEDED(result)) {
    // Write data, if we were given a pointer.
    // This may have just been a size query.
    if (buffer_ptr) {
      if (buffer_size < buffer.size()) {
        // Dest buffer too small.
        result = X_ERROR_INSUFFICIENT_BUFFER;
      } else {
        // Copy data.
        std::memcpy((uint8_t*)buffer_ptr, buffer.data(), buffer.size());
      }
    }
  }

  if (overlapped_ptr) {
    REX_KERNEL_STATE()->CompleteOverlappedImmediate(overlapped_ptr.guest_address(), result);
    return X_ERROR_IO_PENDING;
  } else {
    return result;
  }
}

u32 XamContentSetThumbnail_entry(u32 user_index, mapped_void content_data_ptr,
                                 mapped_void buffer_ptr, u32 buffer_size,
                                 mapped_void overlapped_ptr) {
  uint64_t xuid = REX_KERNEL_STATE()->user_profile()->xuid();
  XCONTENT_AGGREGATE_DATA content_data = *content_data_ptr.as<XCONTENT_DATA*>();

  // Buffer is PNG data.
  auto buffer = std::vector<uint8_t>((uint8_t*)buffer_ptr, (uint8_t*)buffer_ptr + buffer_size);
  auto result = REX_KERNEL_STATE()->content_manager()->SetContentThumbnail(xuid, content_data,
                                                                           std::move(buffer));

  if (overlapped_ptr) {
    REX_KERNEL_STATE()->CompleteOverlappedImmediate(overlapped_ptr.guest_address(), result);
    return X_ERROR_IO_PENDING;
  } else {
    return result;
  }
}

u32 XamContentDelete_entry(u32 user_index, mapped_void content_data_ptr,
                           mapped_void overlapped_ptr) {
  uint64_t xuid = REX_KERNEL_STATE()->user_profile()->xuid();
  XCONTENT_AGGREGATE_DATA content_data = *content_data_ptr.as<XCONTENT_DATA*>();

  auto result = REX_KERNEL_STATE()->content_manager()->DeleteContent(xuid, content_data);

  if (overlapped_ptr) {
    REX_KERNEL_STATE()->CompleteOverlappedImmediate(overlapped_ptr.guest_address(), result);
    return X_ERROR_IO_PENDING;
  } else {
    return result;
  }
}

u32 XamContentDeleteInternal_entry(mapped_void content_data_ptr, mapped_void overlapped_ptr) {
  // INFO: Analysis of xam.xex shows that "internal" functions are wrappers with
  // 0xFE as user_index
  uint64_t xuid = REX_KERNEL_STATE()->user_profile()->xuid();
  XCONTENT_AGGREGATE_DATA content_data = *content_data_ptr.as<XCONTENT_AGGREGATE_DATA*>();

  auto result = REX_KERNEL_STATE()->content_manager()->DeleteContent(xuid, content_data);

  if (overlapped_ptr) {
    REX_KERNEL_STATE()->CompleteOverlappedImmediate(overlapped_ptr.guest_address(), result);
    return X_ERROR_IO_PENDING;
  } else {
    return result;
  }
}

}  // namespace xam
}  // namespace kernel
}  // namespace rex

REX_EXPORT(__imp__XamContentGetLicenseMask, rex::kernel::xam::XamContentGetLicenseMask_entry)
REX_EXPORT(__imp__XamContentResolve, rex::kernel::xam::XamContentResolve_entry)
REX_EXPORT(__imp__XamContentCreateEnumerator, rex::kernel::xam::XamContentCreateEnumerator_entry)
REX_EXPORT(__imp__XamContentCreateEx, rex::kernel::xam::XamContentCreateEx_entry)
REX_EXPORT(__imp__XamContentCreate, rex::kernel::xam::XamContentCreate_entry)
REX_EXPORT(__imp__XamContentCreateInternal, rex::kernel::xam::XamContentCreateInternal_entry)
REX_EXPORT(__imp__XamContentOpenFile, rex::kernel::xam::XamContentOpenFile_entry)
REX_EXPORT(__imp__XamContentFlush, rex::kernel::xam::XamContentFlush_entry)
REX_EXPORT(__imp__XamContentClose, rex::kernel::xam::XamContentClose_entry)
REX_EXPORT(__imp__XamContentGetCreator, rex::kernel::xam::XamContentGetCreator_entry)
REX_EXPORT(__imp__XamContentGetThumbnail, rex::kernel::xam::XamContentGetThumbnail_entry)
REX_EXPORT(__imp__XamContentSetThumbnail, rex::kernel::xam::XamContentSetThumbnail_entry)
REX_EXPORT(__imp__XamContentDelete, rex::kernel::xam::XamContentDelete_entry)
REX_EXPORT(__imp__XamContentDeleteInternal, rex::kernel::xam::XamContentDeleteInternal_entry)

REX_EXPORT_STUB(__imp__XamContentClosePackageFile);
REX_EXPORT_STUB(__imp__XamContentCopyInternal);
REX_EXPORT_STUB(__imp__XamContentCreateAndMountPackage);
REX_EXPORT_STUB(__imp__XamContentCreateEnumeratorInternal);
REX_EXPORT_STUB(__imp__XamContentDismountAndClosePackage);
REX_EXPORT_STUB(__imp__XamContentDuplicateFileHandle);
REX_EXPORT_STUB(__imp__XamContentExistsOnDeviceInternal);
REX_EXPORT_STUB(__imp__XamContentFlushPackage);
REX_EXPORT_STUB(__imp__XamContentGetAttributes);
REX_EXPORT_STUB(__imp__XamContentGetAttributesInternal);
REX_EXPORT_STUB(__imp__XamContentGetHeaderInternal);
REX_EXPORT_STUB(__imp__XamContentGetLocalizedString);
REX_EXPORT_STUB(__imp__XamContentGetMetaDataInternal);
REX_EXPORT_STUB(__imp__XamContentGetMountedPackageByRootName);
REX_EXPORT_STUB(__imp__XamContentGetOnlineCreator);
REX_EXPORT_STUB(__imp__XamContentInstall);
REX_EXPORT_STUB(__imp__XamContentInstallInternal);
REX_EXPORT_STUB(__imp__XamContentIsGameInstalledToHDD);
REX_EXPORT_STUB(__imp__XamContentLaunchImage);
REX_EXPORT_STUB(__imp__XamContentLaunchImageFromFileInternal);
REX_EXPORT_STUB(__imp__XamContentLaunchImageInternal);
REX_EXPORT_STUB(__imp__XamContentLaunchImageInternalEx);
REX_EXPORT_STUB(__imp__XamContentLockUnlockPackageHeaders);
REX_EXPORT_STUB(__imp__XamContentMountInstalledGame);
REX_EXPORT_STUB(__imp__XamContentMountPackage);
REX_EXPORT_STUB(__imp__XamContentMoveInternal);
REX_EXPORT_STUB(__imp__XamContentOpenFileInternal);
REX_EXPORT_STUB(__imp__XamContentOpenPackageFile);
REX_EXPORT_STUB(__imp__XamContentQueryLicenseInternal);
REX_EXPORT_STUB(__imp__XamContentRegisterChangeCallback);
REX_EXPORT_STUB(__imp__XamContentResolveInternal);
REX_EXPORT_STUB(__imp__XamContentSetAttributes);
REX_EXPORT_STUB(__imp__XamContentSetMediaMetaDataInternal);
REX_EXPORT_STUB(__imp__XamContentSetThumbnailInternal);
REX_EXPORT_STUB(__imp__XamContentWritePackageHeader);
