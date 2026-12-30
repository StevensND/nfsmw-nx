/**
 * @file        runtime/runtime.cpp
 * @brief       Runtime subsystem implementation
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <rex/chrono/clock.h>
#include <rex/cvar.h>
#include <rex/filesystem/device_path_rule.h>  // port 2072
#include <rex/filesystem/devices/host_path_device.h>
#include <rex/filesystem/devices/null_device.h>
#include <rex/filesystem/mods.h>  // port 1950
#include <rex/filesystem/no_throw.h>  // port 2071
#include <rex/filesystem/vfs.h>
#include <rex/logging.h>
#include <rex/perf/counter.h>
#include <rex/ppc/context.h>          // PPCFuncMapping
#include <rex/platform/exceptions.h>  // SEH exception support
#include <rex/kernel/crt/heap.h>
#include <rex/runtime.h>
#include <rex/system/export_resolver.h>
#include <rex/system/kernel_state.h>
#include <rex/system/function_dispatcher.h>
#include <rex/system/user_module.h>
#include <rex/system/xmemory.h>
#include <rex/system/xthread.h>
#include <rex/thread.h>

REXCVAR_DEFINE_STRING(game_data_root, "", "Runtime", "Override game data path");
REXCVAR_DEFINE_STRING(user_data_root, "", "Runtime", "Override user data path");
REXCVAR_DEFINE_STRING(update_data_root, "", "Runtime", "Override update data path");
REXCVAR_DEFINE_STRING(cache_root, "", "Runtime", "Override shader cache path");
REXCVAR_DEFINE_STRING(metadata_root, "", "Runtime", "Override metadata path");
// Port 1950 (rex/filesystem/mods.h).
REXCVAR_DEFINE_STRING(mods_folder, "mods", "Filesystem",
                      "The folder of the player's mods, beside the program unless it is a whole path. Each folder in it is a mod: its files are "
                      "used in place of the game's files with the same path, or the same name where the game has only one such file; the game's "
                      "folder is not changed. mods.log in it says what became of each. Empty: no mods. Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

constinit std::atomic<rex::system::IInputSystem*> rex::system::g_input_system{nullptr};  // port 1694

namespace rex {
#if defined(__SWITCH__)
namespace filesystem {
void SetReadOnlyGameRoot(const std::filesystem::path& root);  // core/filesystem_posix.cpp (port 203)
}  // namespace filesystem
#endif

// Static instance for global access
Runtime* Runtime::instance_ = nullptr;

Runtime* Runtime::instance() {
  return instance_;
}

Runtime::Runtime(const std::filesystem::path& game_data_root,
                 const std::filesystem::path& user_data_root,
                 const std::filesystem::path& update_data_root,
                 const std::filesystem::path& cache_root,
                 const std::filesystem::path& metadata_root)
    : game_data_root_(game_data_root),
      user_data_root_(user_data_root.empty() ? game_data_root : user_data_root),
      update_data_root_(update_data_root),
      cache_root_(cache_root),
      metadata_root_(metadata_root) {}

Runtime::~Runtime() {
  Shutdown();
}

// Port 1469 (host code round, 2026-12-27; idea 6673): one place after another, each path made when it is its turn (all three were
// made first).
[[gnu::noinline]] static bool ExistsUnder(std::filesystem::path& place, const std::filesystem::path& relative_path) {
  place /= relative_path;
  std::error_code ec;
  return std::filesystem::exists(place, ec);
}

std::optional<std::filesystem::path> Runtime::FindMetadataPath(
    const std::filesystem::path& relative_path) const {
  std::filesystem::path place;
  if (!metadata_root_.empty()) {
    place = metadata_root_;
    if (ExistsUnder(place, relative_path)) {
      return place;
    }
    return std::nullopt;
  }

  // <game>/metadata, <beside the game>/metadata, <game>
  for (int i = 0; i < 3; ++i) {
    place = game_data_root_;
    if (i == 1) {
      place = place.parent_path();
    }
    if (i != 2) {
      place /= "metadata";
    }
    if (ExistsUnder(place, relative_path)) {
      return place;
    }
  }
  return std::nullopt;
}

std::optional<EmbeddedMetadataAsset> Runtime::FindEmbeddedMetadata(
    const std::filesystem::path& relative_path) const {
  return FindEmbeddedMetadataAsset(relative_path);
}

X_STATUS Runtime::Setup(RuntimeConfig config) {
  if (instance_ != nullptr) {
    REXSYS_ERROR("Runtime::Setup() called but global instance already exists");
    return X_STATUS_UNSUCCESSFUL;
  }
  instance_ = this;

  auto fail = [this](X_STATUS status, std::string_view reason) {
    REXSYS_ERROR("Runtime::Setup failed: {}", reason);
    Shutdown();
    return status;
  };

  // Initialize SEH exception support for hardware exception handling
  rex::initialize_seh();

  // Initialize clock
  chrono::Clock::set_guest_tick_frequency(50000000);
  chrono::Clock::set_guest_system_time_base(chrono::Clock::QueryHostSystemTime());
  chrono::Clock::set_guest_time_scalar(1.0);

  // Enable threading affinity configuration
  thread::EnableAffinityConfiguration();

  tool_mode_ = config.tool_mode;

  // Create memory system first
  memory_ = std::make_unique<memory::Memory>();
  if (!memory_->Initialize()) {
    return fail(X_STATUS_UNSUCCESSFUL, "memory init failed");
  }

  export_resolver_ = std::make_unique<runtime::ExportResolver>();

  function_dispatcher_ =
      std::make_unique<runtime::FunctionDispatcher>(memory_.get(), export_resolver_.get());

  // Create virtual file system
  file_system_ = std::make_unique<rex::filesystem::VirtualFileSystem>();

  // Create kernel state - this sets the global singleton
  kernel_state_ = std::make_unique<system::KernelState>(this);

  // Initialize input from injected config
  if (config.input_factory) {
    input_system_ = config.input_factory(tool_mode_);
    if (input_system_) {
      X_STATUS input_status = input_system_->Setup();
      if (XFAILED(input_status)) {
        REXSYS_WARN("Failed to initialize input system (status {:08X}) - input disabled",
                    input_status);
        input_system_.reset();
      } else {
        system::g_input_system.store(input_system_.get(), std::memory_order_release);  // port 1694
        REXSYS_DEBUG("Input system initialized");
      }
    }
  }

  // HLE kernel modules and apps.
  if (config.kernel_init) {
    config.kernel_init(this, kernel_state_.get());
  }

  // Initialize the APU (Audio Processing Unit) from injected config
  if (config.audio_factory) {
    audio_system_ = config.audio_factory(function_dispatcher_.get());
    if (audio_system_) {
      X_STATUS audio_status = audio_system_->Setup(kernel_state_.get());
      if (XFAILED(audio_status)) {
        REXSYS_WARN("Failed to initialize audio system (status {:08X}) - audio disabled",
                    audio_status);
        audio_system_.reset();
      } else {
        REXSYS_DEBUG("Audio system initialized");
      }
    }
  }

  // Set up VFS: game_data_root as game:/d:, update_data_root as update:
  if (!SetupVfs()) {
    return fail(X_STATUS_UNSUCCESSFUL, "VFS setup failed");
  }

  // Skip GPU initialization in tool mode (for analysis tools like codegen)
  if (tool_mode_) {
    REXSYS_DEBUG("Runtime initialized in tool mode (no GPU)");
    setup_complete_ = true;
    return X_STATUS_SUCCESS;
  }

  // Initialize GPU from injected config
  if (config.graphics) {
    graphics_system_ = std::move(config.graphics);
    bool with_presentation = (app_context_ != nullptr);
    X_STATUS gpu_status = graphics_system_->Setup(function_dispatcher_.get(), kernel_state_.get(),
                                                  app_context_, with_presentation);
    if (XFAILED(gpu_status)) {
      return fail(gpu_status, "GPU setup failed");
    }
    REXSYS_DEBUG("GPU system initialized (presentation={})", with_presentation);
  } else {
    REXSYS_DEBUG("Runtime initialized without graphics system (native rendering mode)");
  }

  REXSYS_DEBUG("Runtime initialized successfully");
  setup_complete_ = true;
  return X_STATUS_SUCCESS;
}

X_STATUS Runtime::Setup(const rex::PPCImageInfo& image_info, RuntimeConfig config) {
  X_STATUS status = Setup(std::move(config));
  if (status != X_STATUS_SUCCESS) {
    return status;
  }

  codegen_flags_ = image_info.codegen_flags;

  if (!function_dispatcher_->InitializeFunctionTable(image_info.code_base, image_info.code_size,
                                                     image_info.image_base, image_info.image_size,
                                                     /*is_entrypoint=*/true,
                                                     image_info.function_table_base)) {
    REXSYS_ERROR("Failed to initialize function table");
    Shutdown();
    return X_STATUS_UNSUCCESSFUL;
  }

  if (image_info.func_mappings) {
    int count = 0;
    int duplicates = 0;
    int rejected = 0;
    for (int i = 0; image_info.func_mappings[i].guest != 0; ++i) {
      uint32_t guest = static_cast<uint32_t>(image_info.func_mappings[i].guest);
      auto* host = image_info.func_mappings[i].host;
      if (!host) {
        continue;
      }
      if (function_dispatcher_->GetFunction(guest)) {
        REXSYS_WARN("func_mappings: duplicate guest address {:08X}", guest);
        ++duplicates;
      }
      if (!function_dispatcher_->SetFunction(guest, host)) {
        ++rejected;
      } else {
        ++count;
      }
    }
    REXSYS_DEBUG("Registered {} recompiled functions ({} duplicates, {} rejected)", count,
                 duplicates, rejected);
    if (rejected > 0) {
      REXSYS_ERROR("PPCImageInfo registration: {} func_mappings entries rejected", rejected);
      Shutdown();
      return X_STATUS_UNSUCCESSFUL;
    }
  }

  REXSYS_DEBUG("Runtime setup complete (code: {:08X}-{:08X}, image: {:08X}-{:08X})",
               image_info.code_base, image_info.code_base + image_info.code_size,
               image_info.image_base, image_info.image_base + image_info.image_size);

  const auto& flags = image_info.codegen_flags;
  REXSYS_DEBUG(
      "Codegen config: skip_lr={} skip_msr={} ctr={} xer={} cr={} reserved={} "
      "non_argument={} non_volatile={}",
      flags.skip_lr, flags.skip_msr, flags.ctr_as_local, flags.xer_as_local, flags.cr_as_local,
      flags.reserved_as_local, flags.non_argument_as_local, flags.non_volatile_as_local);

  return X_STATUS_SUCCESS;
}

void Runtime::Shutdown() {
  if (!instance_ && !setup_complete_ && !memory_) {
    return;
  }

  if (instance_ == this) {
    instance_ = nullptr;
  }

  if (graphics_system_) {
    graphics_system_->Shutdown();
    graphics_system_.reset();
  }
  if (audio_system_) {
    audio_system_->Shutdown();
    audio_system_.reset();
  }
  if (input_system_) {
    system::g_input_system.store(nullptr, std::memory_order_release);  // port 1694
    input_system_->Shutdown();
    input_system_.reset();
  }
  kernel_state_.reset();
  function_dispatcher_.reset();
  export_resolver_.reset();
  file_system_.reset();
  memory_.reset();

  rex::perf::Profiler::Shutdown();
  setup_complete_ = false;
}

uint8_t* Runtime::virtual_membase() const {
  return memory_ ? memory_->virtual_membase() : nullptr;
}

#if defined(__SWITCH__)
// "sdmc:/x" as "/x" (port 1469, idea 6673).
[[gnu::noinline]] static void DropCardPrefix(std::filesystem::path& root) {
  root = std::filesystem::path(rex::filesystem::WithoutCard(root.native()));
}
#endif

// Mounts the folder `root` at `mount_path`: 0 done, 1 the device cannot be made, 2 it cannot be registered (port 1469, idea
// 6673: the game's folder and the update's were two copies of this).
[[gnu::noinline]] static int MountHostFolder(rex::filesystem::VirtualFileSystem& file_system, const char* mount_path,
                                             const std::filesystem::path& root, bool read_only,
                                             rex::filesystem::mods::ModSet* mods, bool update) {
  auto device = std::make_unique<rex::filesystem::HostPathDevice>(mount_path, root, read_only);
  device->UseMods(mods, update);  // port 1950
  if (!device->Initialize()) {
    return 1;
  }
  return file_system.RegisterDevice(std::move(device)) ? 0 : 2;
}

// Port 1950: null without a mods folder, or with nothing in it.
[[gnu::cold, gnu::noinline]] static std::unique_ptr<rex::filesystem::mods::ModSet> FindMods() {
  std::filesystem::path folder = rex::to_path(REXCVAR_GET(mods_folder));
  if (folder.empty()) {
    return nullptr;
  }
  folder = rex::filesystem::PathFrom(rex::filesystem::GetExecutableFolder(), folder);  // port 2072
#if defined(__SWITCH__)
  DropCardPrefix(folder);  // (a program's folder that could not be asked for without it)
#endif
  auto mods = rex::filesystem::mods::ModSet::Find(folder);
#if defined(__SWITCH__)
  if (mods) {
    rex::filesystem::SetReadOnlyGameRoot(folder);  // port 203: a descriptor for each handle, as the game's own files
  }
#endif
  return mods;
}

bool Runtime::SetupVfs() {
  if (game_data_root_.empty()) {
    REXSYS_WARN("Runtime::SetupVfs: No game_data_root specified, skipping VFS setup");
    return true;
  }
#if defined(__SWITCH__)
  DropCardPrefix(game_data_root_);
  DropCardPrefix(update_data_root_);
#endif

  auto abs_game_root = rex::filesystem::WholePath(game_data_root_);  // port 2072
  if (!rex::filesystem::Exists(abs_game_root)) {                     // port 2071
    REXSYS_ERROR("Runtime::SetupVfs: game_data_root does not exist: {}", abs_game_root.string());
    return false;
  }

  const auto mods = FindMods();  // port 1950: in front of the game's files, and of the title update's

  // Mount game_data_root as \Device\Harddisk0\Partition1
  auto mount_path = "\\Device\\Harddisk0\\Partition1";
  if (const int failed =
          MountHostFolder(*file_system_, mount_path, abs_game_root, !REXCVAR_GET(allow_game_relative_writes),
                          mods.get(), false)) {
    REXSYS_ERROR("Runtime::SetupVfs: Failed to {} host path device", failed == 1 ? "initialize" : "register");
    return false;
  }
  REXSYS_DEBUG("  Mounted {} at {}", abs_game_root.string(), mount_path);
#if defined(__SWITCH__)
  // Port 203: the game's own files keep a descriptor per read-only handle (filesystem_shared_handles).
  rex::filesystem::SetReadOnlyGameRoot(abs_game_root);
#endif

  // Register symbolic links for game: and D:
  file_system_->RegisterSymbolicLink("game:", mount_path);
  file_system_->RegisterSymbolicLink("d:", mount_path);
  REXSYS_DEBUG("  Registered symbolic links: game:, d:");

  // Mount update_data_root as update:\ if provided
  if (!update_data_root_.empty()) {
    auto abs_update_root = rex::filesystem::WholePath(update_data_root_);
    if (rex::filesystem::Exists(abs_update_root)) {
      auto update_mount = "\\Device\\Harddisk0\\PartitionUpdate";
      if (MountHostFolder(*file_system_, update_mount, abs_update_root, true, mods.get(), true) == 0) {
        file_system_->RegisterSymbolicLink("update:", update_mount);
#if defined(__SWITCH__)
        rex::filesystem::SetReadOnlyGameRoot(abs_update_root);  // port 203: a read-only device's files
#endif
        REXSYS_DEBUG("  Mounted {} at update:", abs_update_root.string());
      }
    }
  }

  if (mods) {
    mods->Report();
  }

  // Setup NullDevice for raw HDD partition accesses
  // Cache/STFC code baked into games tries reading/writing to these
  // Using a NullDevice returns success to all IO requests, allowing games
  // to believe cache/raw disk was accessed successfully.
  // NOTE: Must be registered AFTER Partition1 so Partition1 requests don't
  // go to NullDevice (VFS resolves devices in registration order)
  auto null_paths = {std::string("\\Partition0"), std::string("\\Cache0"), std::string("\\Cache1")};
  auto null_device =
      std::make_unique<rex::filesystem::NullDevice>("\\Device\\Harddisk0", null_paths);
  if (null_device->Initialize()) {
    file_system_->RegisterDevice(std::move(null_device));
    REXSYS_DEBUG("  Registered NullDevice for \\Device\\Harddisk0\\{{Partition0,Cache0,Cache1}}");
  }

  // NOTE: Do NOT register a device for cache: paths
  // Games handle "device not found" gracefully but don't handle actual device
  // errors (like NAME_COLLISION) well. Let cache: fail cleanly.

  return true;
}

X_STATUS Runtime::LoadXexImage(const std::string_view module_path) {
  REXSYS_DEBUG("Loading XEX image: {}", std::string(module_path));

  auto module = system::object_ref<system::UserModule>(new system::UserModule(kernel_state_.get()));
  X_STATUS status = module->LoadFromFile(module_path);
  if (XFAILED(status)) {
    REXSYS_ERROR("Runtime::LoadXexImage: Failed to load module, status {:08X}", status);
    return status;
  }

  kernel_state_->SetExecutableModule(module);
  REXSYS_DEBUG("  XEX image loaded successfully");
  return X_STATUS_SUCCESS;
}

system::object_ref<system::XThread> Runtime::PrepareModuleLaunch() {
  auto executable = kernel_state_->GetExecutableModule();
  if (!executable) {
    REXSYS_ERROR("Runtime::PrepareModuleLaunch: No executable module loaded");
    return nullptr;
  }

  auto thread = kernel_state_->PrepareModuleLaunch(executable);
  if (!thread) {
    REXSYS_ERROR("Runtime::PrepareModuleLaunch: Failed to prepare module");
    return nullptr;
  }

  REXSYS_DEBUG("  Module prepared on thread '{}'", thread->name());
  return thread;
}

system::object_ref<system::XThread> Runtime::LaunchModule() {
  auto thread = PrepareModuleLaunch();
  if (thread) {
    thread->Resume();
    REXSYS_DEBUG("  Module launched on thread '{}'", thread->name());
  }
  return thread;
}

}  // namespace rex
