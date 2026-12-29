/**
 * @file        ui/rex_app.cpp
 * @brief       ReXApp implementation - compiled as part of the consumer executable
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <rex/rex_app.h>

#include <cstdlib>

#include <rex/assert.h>
#include <rex/cvar.h>
#include <rex/ui/flags.h>
#include <rex/kernel/crt/heap.h>
#include <rex/filesystem.h>
#include <rex/filesystem/no_throw.h>  // port 2071
#include <rex/filesystem/rename_rule.h>  // port 1574
#include <rex/logging/sink.h>
#include <rex/logging.h>
#include <rex/ui/overlay/achievement_toast.h>
#include <rex/ui/overlay/achievements_overlay.h>
#include <rex/ui/overlay/console_overlay.h>
#include <rex/ui/overlay/debug_overlay.h>
#include <rex/ui/overlay/settings_overlay.h>
#include <rex/audio/audio_system.h>
#if REX_PLATFORM_SWITCH
#include <rex/audio/switch/switch_audio_system.h>
#else
#include <rex/audio/sdl/sdl_audio_system.h>
#endif
#include <rex/input/input_system.h>
#include <rex/kernel/init.h>
#include <rex/string/numeric.h>
#include <rex/system.h>
#include <rex/system/achievement_manager.h>
#include <rex/system/gpu_plugin.h>
#include <rex/system/kernel_state.h>
#include <rex/system/user_module.h>  // port 1259
#include <rex/system/xthread.h>
#include <rex/ui/graphics_provider.h>
#include <rex/ui/keybinds.h>
#include <rex/version.h>

#if REX_PLATFORM_SWITCH
#include <cstdio>
#include <rex/ui/switch_imgui_input.h>
// Only the syscall header: switch.h drags typedefs that collide with rex.
extern "C" {
#include <switch/types.h>
// libnx runtime internals used by the Switch exit in OnClosing.
extern u32 __nx_applet_exit_mode;
NX_NORETURN void __libnx_exit(int rc);
void RexSwitchNeonProbe(void);
// Port 159 (from fnxf_xiii): the HOME menu's close is held (appletLockExit) until the app's shutdown has run.
Result appletLockExit(void);
Result appletUnlockExit(void);
}
#endif

#include <fmt/format.h>
#include <imgui.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string_view>
#include <thread>

#if REX_PLATFORM_SWITCH
// banjo-nx (2026-10-27): core/threading_switch.cpp (its header clashes with switch.h users).
extern "C" int RexSwitchInitSystemCore(void);
extern "C" int RexSwitchEnsureForwarderNpdm(void);
#endif

// Port 159 (from fnxf_xiii, its note of 2026-10-24): closing from the HOME menu runs the app's own shutdown
// (OnShutdown: the renderer stops its threads, waits for the GPU's queued work and saves its caches' last batch) on a
// thread of its own, waited for at most 3 s, before the hard exit. The close is held until then (appletLockExit after
// the config is read; Horizon still ends the process 15 s after the request). Off: the hard exit at once, as before.
// Port 559 (me2a-nx): the entry XEX looked for in the game's file system too (a stand-in such as default.xex.lz4b).
REXCVAR_DEFINE_BOOL(entry_xex_check_vfs, true, "Kernel",
                    "At start, default.xex is found when the game's file system has it (an installer's stand-in, such as "
                    "default.xex.lz4b, loads as the game reads it). false: only the plain file in game_data_root, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 565 (fnv-nx, CypherNoodle/FNV-NX at e9e53ce, its rex_app.cpp): the paths were taken from the keys before the
// config file was loaded, so a game_data_root or update_data_root set in the toml did nothing.
REXCVAR_DEFINE_BOOL(config_toml_data_roots, true, "Kernel",
                    "A game_data_root or update_data_root set in the config file is used (the command line's and the "
                    "application's own are read before the file is). false: the file's two are ignored, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_switch_close_shutdown, false, "GPU",
                    "Switch: closing from HOME runs the app's shutdown (at most 3 s: GPU work finished, caches "
                    "saved) before the process ends")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_STRING(gpu_plugin, "", "GPU",
                      "GPU emulation plugin to load at startup (e.g. 'xenos'); empty disables "
                      "GPU emulation")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_STRING(gpu_backend, "any", "GPU",
                      "Host API of the GPU emulation plugin: 'any' (D3D12 first where compiled), 'd3d12' or 'vulkan'")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// Port 193 (TFU-nx's): sdk/src/core/cvar.cpp, the last LoadConfig parse failure. Declared here, not in rex/cvar.h:
// that header is in every generated file's include chain, and changing it recompiles the whole game.
namespace rex::cvar {
const std::string& LastConfigError();
}  // namespace rex::cvar

namespace rex {

// --- ReXApp ---

ReXApp::~ReXApp() = default;

ReXApp::ReXApp(ui::WindowedAppContext& ctx, std::string_view name, PPCImageInfo ppc_info,
               std::string_view usage)
    : WindowedApp(ctx, name, usage), ppc_info_(ppc_info) {}

std::unique_ptr<ui::ImGuiDialog> ReXApp::CreateAchievementsOverlay() {
  if (!runtime_ || !runtime_->kernel_state() || !imgui_drawer_ || !immediate_drawer_) {
    return nullptr;
  }
  return std::make_unique<ui::AchievementsOverlayDialog>(
      imgui_drawer_.get(), immediate_drawer_.get(), runtime_.get(), &achievements());
}

std::unique_ptr<ui::AchievementNotificationDialog> ReXApp::CreateAchievementNotificationDialog() {
  if (!imgui_drawer_ || !immediate_drawer_ || !runtime_) {
    return nullptr;
  }
  return std::make_unique<ui::AchievementToastDialog>(imgui_drawer_.get(), immediate_drawer_.get(),
                                                      runtime_.get());
}

system::AchievementManager& ReXApp::achievements() const {
  assert_not_null(runtime_);
  assert_not_null(runtime_->kernel_state());
  return runtime_->kernel_state()->achievements();
}

// prototype-nx (2026-11-28): the start's stages in boot.txt beside the NRO (windowed_app_main_switch.cpp RexBootMark).
#if REX_PLATFORM_SWITCH
extern "C" void RexBootMark(const char* stage);
extern "C" void RexBootMarksDecideNow(void);  // windowed_app_main_switch.cpp: writes or drops the marks kept so far, by renut_boot_marks
#define REX_BOOT_MARK(s) RexBootMark(s)
#else
#define REX_BOOT_MARK(s) ((void)0)
#endif

bool ReXApp::OnInitialize() {
  REX_BOOT_MARK("SetupEnvironment");
  if (!SetupEnvironment())
    return false;
  REX_BOOT_MARK("SetupPresentation");
  if (!SetupPresentation())
    return false;

  REX_BOOT_MARK("OnFinalizePaths");
  auto paths = OnFinalizePaths(resolved_defaults_, MakeResumeCallback());
  if (!paths) {
    // Async: consumer will invoke resume when ready. OnInitialize returns
    // true so the event loop keeps pumping (wizard dialogs render).
    REX_BOOT_MARK("paths pending (async)");
    return true;
  }

  REX_BOOT_MARK("ConstructRuntime");
  if (!ConstructRuntime(*paths))
    return false;
  REX_BOOT_MARK("LaunchModule");
  LaunchModule();
  REX_BOOT_MARK("LaunchModule returned");
  return true;
}

bool ReXApp::SetupEnvironment() {
  auto exe_dir = rex::filesystem::GetExecutableFolder();

  std::filesystem::path game_dir;
  std::string game_data_cvar = REXCVAR_GET(game_data_root);
  if (!game_data_cvar.empty()) {
    game_dir = game_data_cvar;
  }

  // User data: cvar override, or platform user directory
  std::filesystem::path user_dir;
  std::string user_data_cvar = REXCVAR_GET(user_data_root);
  if (!user_data_cvar.empty()) {
    user_dir = user_data_cvar;
  } else {
    user_dir = rex::filesystem::GetUserFolder() / GetName();
  }

  // Update data: cvar override, or empty (opt-in)
  std::filesystem::path update_dir;
  std::string update_data_cvar = REXCVAR_GET(update_data_root);
  if (!update_data_cvar.empty()) {
    update_dir = update_data_cvar;
  }

  // Cache: cvar override, or user_dir/cache
  std::filesystem::path cache_dir;
  std::string cache_root_cvar = REXCVAR_GET(cache_root);
  if (!cache_root_cvar.empty()) {
    cache_dir = cache_root_cvar;
  } else {
    cache_dir = user_dir / "cache";
  }

  std::filesystem::path metadata_dir;
  std::string metadata_root_cvar = REXCVAR_GET(metadata_root);
  if (!metadata_root_cvar.empty()) {
    metadata_dir = metadata_root_cvar;
  }

  PathConfig path_config{game_dir,  user_dir,     update_dir,
                         cache_dir, metadata_dir, exe_dir / (std::string(GetName()) + ".toml")};
  OnConfigurePaths(path_config);
  game_data_root_ = path_config.game_data_root;
  user_data_root_ = path_config.user_data_root;
  update_data_root_ = path_config.update_data_root;
  cache_root_ = path_config.cache_root;
  metadata_root_ = path_config.metadata_root;
  config_path_ = path_config.config_path;
  resolved_defaults_ = std::move(path_config);

  // Load config FIRST so log cvars have final values. The application's built-in defaults go first; the config
  // file overrides them key by key. sa2-nx: without a config file, the application's default one is written first,
  // so the player has a file to edit.
  rex::filesystem::PutBackReplaced(config_path_);  // port 1574: the settings the game menu was writing when the power went
  if (const std::string_view default_file = DefaultConfigFile();
      !default_file.empty() && !config_path_.empty() && rex::filesystem::Missing(config_path_)) {
    std::ofstream out(config_path_, std::ios::binary);
    out.write(default_file.data(), std::streamsize(default_file.size()));
  }
  if (const std::string_view built_in = BuiltInConfig(); !built_in.empty())
    rex::cvar::LoadConfigString(built_in, "built-in defaults");
  if (!rex::filesystem::Missing(config_path_))
    rex::cvar::LoadConfig(config_path_);
#if REX_PLATFORM_SWITCH
  RexBootMarksDecideNow();  // port 682: the key as the toml sets it (main ran before the toml was loaded)
#endif
  // Port 565 (fnv-nx; config_toml_data_roots): a data root the config changed (only then: the command line's, or what
  // OnConfigurePaths made of it, stays otherwise) replaces the one taken above.
  std::string toml_roots_said;
  if (REXCVAR_GET(config_toml_data_roots)) {
    const std::string game_after = REXCVAR_GET(game_data_root);
    if (!game_after.empty() && game_after != game_data_cvar) {
      game_data_root_ = game_after;
      resolved_defaults_.game_data_root = game_data_root_;
      toml_roots_said += " game_data_root=" + game_after;
    }
    const std::string update_after = REXCVAR_GET(update_data_root);
    if (!update_after.empty() && update_after != update_data_cvar) {
      update_data_root_ = update_after;
      resolved_defaults_.update_data_root = update_data_root_;
      toml_roots_said += " update_data_root=" + update_after;
    }
  }
  OnPostConfig();
#if REX_PLATFORM_SWITCH
  // banjo-nx (2026-10-27): the four-core mode's keys as the toml sets them (main read them before the toml was loaded:
  // the command line's and the defaults only), and the forwarder's NPDM for the toml's program id.
  RexSwitchInitSystemCore();
  RexSwitchEnsureForwarderNpdm();
  // Port 159 (fnxf_xiii): HOME's close held until OnClosing has run the shutdown (banjo_switch_close_shutdown).
  if (REXCVAR_GET(banjo_switch_close_shutdown) && appletLockExit() != 0) {
    REXLOG_WARN("Switch: appletLockExit failed: closing from HOME ends the process without its shutdown");
  }
#endif

  // Late-phase logging
  std::string log_file_cvar = REXCVAR_GET(log_file);
#if REX_PLATFORM_SWITCH
  {
    std::error_code boot_ec;
    const std::string line =
        fmt::format("config '{}' exists {} | log_level '{}' log_file '{}'", config_path_.string(),
                    std::filesystem::exists(config_path_, boot_ec), REXCVAR_GET(log_level), log_file_cvar);
    REX_BOOT_MARK(line.c_str());
  }
#endif
  std::string log_level_str = REXCVAR_GET(log_level);
  if (REXCVAR_GET(log_verbose) && log_level_str == "info")
    log_level_str = "trace";

  auto category_levels = rex::ParseCategoryLevelsFromConfig(config_path_);
  auto log_config = rex::BuildLogConfig(log_file_cvar.empty() ? nullptr : log_file_cvar.c_str(),
                                        log_level_str, category_levels);
  if (log_file_cvar.empty()) {
    log_config.app_name = std::string(GetName());
    log_config.log_dir = (exe_dir / "logs").string();
  }

  rex::InitLogging(log_config);
  rex::RegisterLogLevelCallback();

  log_sink_ = std::make_shared<rex::LogCaptureSink>();
  rex::AddSink(log_sink_);

  OnPostInitLogging();

  // Port 193 (TFU-nx's): said at info level, and a parse failure as an error, so a log always shows which settings ran.
  if (!rex::cvar::LastConfigError().empty())
    REXLOG_ERROR("CONFIG NOT LOADED (every setting in it ignored): {}", rex::cvar::LastConfigError());
  else if (!rex::filesystem::Missing(config_path_))
    REXLOG_INFO("Loaded config: {}", config_path_.string());
  else  // port 1259 (kanelynch-nx, gracemeria-nx, BAO-NX): port 565's line stood between, and this was said on every run
    REXLOG_INFO("No config file at {}: defaults", config_path_.string());
  if (!toml_roots_said.empty())  // port 565
    REXLOG_INFO("Data roots from the config file (config_toml_data_roots):{}", toml_roots_said);

  REXLOG_DEBUG("{} starting", GetName());
  if (!game_data_root_.empty()) {
    REXLOG_DEBUG("  Game directory: {}", game_data_root_.string());
  }
  if (!user_data_root_.empty()) {
    REXLOG_DEBUG("  User data:      {}", user_data_root_.string());
  }
  if (!update_data_root_.empty()) {
    REXLOG_DEBUG("  Update data:    {}", update_data_root_.string());
  }
  REXLOG_DEBUG("  Cache root:     {}", cache_root_.string());
  if (!metadata_root_.empty()) {
    REXLOG_DEBUG("  Metadata root:  {}", metadata_root_.string());
  }

  return true;
}

bool ReXApp::ConstructRuntime(const PathConfig& paths) {
  PathConfig sanitized_paths = paths;
#if defined(__SWITCH__)
  auto strip_sdmc = [](std::filesystem::path& p) {
    std::string s = p.string();
    if (s.rfind("sdmc:/", 0) == 0) {
      p = s.substr(5);
    }
  };
  strip_sdmc(sanitized_paths.game_data_root);
  strip_sdmc(sanitized_paths.user_data_root);
  strip_sdmc(sanitized_paths.update_data_root);
  strip_sdmc(sanitized_paths.cache_root);
  strip_sdmc(sanitized_paths.metadata_root);
#endif
  if (sanitized_paths.game_data_root.empty()) {
    auto msg = std::string("--game_data_root was not provided.");
    REXLOG_ERROR("{}", msg);
    rex::ShowSimpleMessageBox(rex::SimpleMessageBoxType::Error, msg);
    return false;
  }
  std::error_code ec;
  if (!std::filesystem::is_directory(sanitized_paths.game_data_root, ec)) {
    auto msg = fmt::format("--game_data_root does not exist: {}", sanitized_paths.game_data_root.string());
    REXLOG_ERROR("{}", msg);
    rex::ShowSimpleMessageBox(rex::SimpleMessageBoxType::Error, msg);
    return false;
  }

  game_data_root_ = sanitized_paths.game_data_root;
  user_data_root_ = sanitized_paths.user_data_root;
  update_data_root_ = sanitized_paths.update_data_root;
  cache_root_ = sanitized_paths.cache_root;
  metadata_root_ = sanitized_paths.metadata_root;

  runtime_ =
      std::make_unique<rex::Runtime>(sanitized_paths.game_data_root, sanitized_paths.user_data_root,
                                     sanitized_paths.update_data_root, sanitized_paths.cache_root, sanitized_paths.metadata_root);
  runtime_->set_app_context(&app_context());

  // Window and ImGui drawer already exist from SetupPresentation; publish them
  // to the runtime before Setup so hooks and native rendering see them.
  if (window_) {
    runtime_->set_display_window(window_.get());
  }
  if (imgui_drawer_) {
    runtime_->set_imgui_drawer(imgui_drawer_.get());
  }

  REX_BOOT_MARK("runtime Setup");
  auto status = runtime_->Setup(ppc_info_, std::move(config_));
  REX_BOOT_MARK(XFAILED(status) ? "runtime Setup failed" : "runtime Setup done");
  if (XFAILED(status)) {
    REXLOG_ERROR("Runtime setup failed: {:08X}", status);
    return false;
  }

  if (window_ && runtime_->input_system()) {
    static_cast<rex::input::InputSystem*>(runtime_->input_system())->AttachWindow(window_.get());
  }

  if (ppc_info_.register_modules) {
    ppc_info_.register_modules(runtime_->kernel_state());
  }

  if (imgui_drawer_) {
    auto* input_sys = static_cast<rex::input::InputSystem*>(runtime_->input_system());
    if (input_sys) {
      input_sys->SetActiveCallback([this]() {
        // blur-nx (2026-11-18): an application's full-screen menu (the game menu) owns every button while it is up.
        if (rex::ui::GameInputBlocked())
          return false;
        if (!debug_overlay_ && !console_overlay_ && !settings_overlay_ && !achievements_overlay_)
          return true;
#if REX_PLATFORM_SWITCH
        // The menu and the game share the controller: while a menu window
        // has navigation focus, the buttons belong to the menu.
        return rex::ui::nx::GameReceivesGamepad(imgui_drawer_->GetIO());
#else
        return !imgui_drawer_->GetIO().WantCaptureMouse;
#endif
      });
    }
  }

  std::string xex_image = "game:\\default.xex";
  OnLoadXexImage(xex_image);

  // Mirrors the game:\ / d:\ -> game_data_root mapping in Runtime::SetupVfs.
  {
    constexpr std::string_view kGameDevice = "game:\\";
    constexpr std::string_view kDDevice = "d:\\";
    std::string_view tail = xex_image;
    if (tail.starts_with(kGameDevice)) {
      tail.remove_prefix(kGameDevice.size());
    } else if (tail.starts_with(kDDevice)) {
      tail.remove_prefix(kDDevice.size());
    }
    std::string host_tail{tail};
    std::replace(host_tail.begin(), host_tail.end(), '\\', '/');
    auto xex_host = paths.game_data_root / host_tail;
    // Port 559 (me2a-nx v1.0.2, JohnJames29/ME2A-NX's source of 2026-12-04): the game's file system answers too, as
    // LoadXexImage below reads the image through it: an installer's stand-in (default.xex.lz4b, rex/filesystem/
    // lz4_blocks.h) loads, but the host file alone was looked for and the start stopped here. entry_xex_check_vfs false:
    // the host file only, as before.
    std::error_code xex_ec;
    bool found = std::filesystem::is_regular_file(xex_host, xex_ec);
    if (!found && REXCVAR_GET(entry_xex_check_vfs) && runtime_ && runtime_->file_system()) {
      found = runtime_->file_system()->ResolvePath(xex_image) != nullptr;
      if (found) {
        REXLOG_INFO("Entrypoint XEX {}: no {} on the host, the game's file system has it (a stand-in)", xex_image,
                    xex_host.string());
      }
    }
    if (!found) {
      auto msg = fmt::format("Entrypoint XEX not found: {}", xex_host.string());
      REXLOG_ERROR("{}", msg);
      rex::ShowSimpleMessageBox(rex::SimpleMessageBoxType::Error, msg);
      return false;
    }
  }

  status = runtime_->LoadXexImage(xex_image);
  if (XFAILED(status)) {
    auto msg = fmt::format("Failed to load XEX ({}): {:08X}", xex_image, status);
    REXLOG_ERROR("{}", msg);
    rex::ShowSimpleMessageBox(rex::SimpleMessageBoxType::Error, msg);
    return false;
  }

  // Port 1259 (gracemeria-nx): a wrong XEX (a title update that is missing) is said, not run into.
  if (auto module = runtime_->kernel_state()->GetExecutableModule()) {
    if (const std::string wrong = ValidateXexEntryPoint(module->entry_point()); !wrong.empty()) {
      REXLOG_ERROR("{}", wrong);
      rex::ShowSimpleMessageBox(rex::SimpleMessageBoxType::Error, wrong);
      return false;
    }
  }

  OnPostLoadXexImage();

  if (ppc_info_.rexcrt_heap) {
    if (!rex::kernel::crt::InitHeap(REXCVAR_GET(rexcrt_heap_size_mb), runtime_->memory())) {
      REXLOG_ERROR("Failed to initialize rexcrt heap");
      return false;
    }
  }

  OnPostSetup();

#if REX_PLATFORM_SWITCH
  // Diagnostic only; does nothing unless neon_probe.flag is in the log folder.
  RexSwitchNeonProbe();
#endif

  return true;
}

bool ReXApp::SetupPresentation() {
  config_.gpu_plugin = REXCVAR_GET(gpu_plugin);
#if REX_PLATFORM_SWITCH
  config_.audio_factory = REX_AUDIO_BACKEND(rex::audio::nx::SwitchAudioSystem);
#else
  config_.audio_factory = REX_AUDIO_BACKEND(rex::audio::sdl::SDLAudioSystem);
#endif
  config_.input_factory = REX_INPUT_BACKEND(rex::input::CreateDefaultInputSystem);
  config_.kernel_init = rex::kernel::InitializeKernel;

  OnPreSetup(config_);

  if (!config_.graphics && !config_.gpu_plugin.empty()) {
    config_.graphics = rex::system::LoadGpuPlugin(config_.gpu_plugin, REXCVAR_GET(gpu_backend));
    if (!config_.graphics) {
      // Fatal by design: no silent headless fallback.
      auto msg =
          fmt::format("Failed to load GPU plugin '{}'. See log for details.", config_.gpu_plugin);
      REXLOG_ERROR("{}", msg);
      rex::ShowSimpleMessageBox(rex::SimpleMessageBoxType::Error, msg);
      return false;
    }
  }

  if (config_.graphics) {
    X_STATUS status = config_.graphics->SetupPresentation(&app_context());
    if (XFAILED(status)) {
      REXLOG_ERROR("Graphics presentation setup failed: {:08X}", status);
      return false;
    }
  }

  // Create window
  window_ = rex::ui::Window::Create(app_context(), GetName(), 1280, 720);
  if (!window_) {
    REXLOG_ERROR("Failed to create window");
    return false;
  }

  // Set window title with SDK build stamp
  std::string title = std::string(GetName()) + " " + REXGLUE_BUILD_TITLE;
  window_->SetTitle(title);

  window_->AddListener(this);
  window_->AddInputListener(this, 0);

  if (REXCVAR_GET(fullscreen)) {
    window_->SetFullscreen(true);
  }
  rex::cvar::RegisterChangeCallback("fullscreen", [this](std::string_view, std::string_view value) {
    if (window_) {
      window_->SetFullscreen(rex::string::from_string<bool>(value, false));
    }
  });
  window_->Open();

  auto* graphics_system = config_.graphics.get();
  if (graphics_system && graphics_system->presenter()) {
    // SDK mode: the emulated-Xenos presenter drives the overlays.
    auto* presenter = graphics_system->presenter();
    auto* provider = graphics_system->provider();
    if (provider) {
      immediate_drawer_ = provider->CreateImmediateDrawer();
      if (immediate_drawer_) {
        immediate_drawer_->SetPresenter(presenter);
        SetupOverlays(presenter, immediate_drawer_.get());
      }
    }
    window_->SetPresenter(presenter);
  } else if (!graphics_system || !graphics_system->presenter()) {
    // Port 1280 (nfsmw-nx): also a graphics system without a presenter (it only gives the guest its vblank).
    // Detached mode: the app brings its own renderer and drives its own paint
    // loop. ReXApp owns the returned drawer via immediate_drawer_.
    immediate_drawer_ = OnCreateImmediateDrawer();
    if (immediate_drawer_) {
      SetupOverlays(/*presenter=*/nullptr, immediate_drawer_.get());
      // No window_->SetPresenter, no drawer SetPresenter: the app owns the
      // surface and the present cadence.
    }
  }

  return true;
}

void ReXApp::SetupOverlays(rex::ui::Presenter* presenter, rex::ui::ImmediateDrawer* drawer) {
  imgui_drawer_ = std::make_unique<rex::ui::ImGuiDrawer>(
      window_.get(), 64, [this](ImFontAtlas* atlas) { OnConfigureFonts(atlas); },
      [this](ImGuiStyle& imgui_style, rex::ui::Style& ui_style) {
        OnConfigureStyle(imgui_style, ui_style);
      });
  // presenter is nullptr in detached mode; ImGuiDrawer tolerates that and the
  // gated eager font upload in SetImmediateDrawer is skipped (font uploads
  // lazily on the first Draw instead).
  imgui_drawer_->SetPresenterAndImmediateDrawer(presenter, drawer);
  ui::RememberMenuWindow(window_.get());  // nfsmw-nx (its SDK of 04/11)
  rex::ui::RegisterBind("bind_debug_overlay", "F3", "Toggle debug overlay", [this] {
    // nfsmw-nx (its SDK of 04/11): the app's own overlay (RegisterOwnOverlay) in place of the debug overlay.
    if (own_overlay_) {
      own_overlay_.reset();
      return;
    }
    if (debug_overlay_) {
      debug_overlay_.reset();
    } else {
      if (ui::OwnOverlay()) {
        own_overlay_ = ui::OwnOverlay()(imgui_drawer_.get(), config_path_);
        if (own_overlay_) {
          return;
        }
      }
      debug_overlay_ =
          std::make_unique<ui::DebugOverlayDialog>(imgui_drawer_.get(), frame_stats_provider_);
#if REX_PLATFORM_SWITCH
      // The position set with L+R and the right stick, stored next to the configuration file.
      debug_overlay_->SetPositionFile(config_path_.parent_path() / "overlay_debug.txt");
#endif
    }
  }, rex::ui::BindOpens::kDeveloper);
  rex::ui::RegisterBind("bind_console", "Backtick", "Toggle console overlay", [this] {
    if (console_overlay_) {
      console_overlay_.reset();
    } else {
      console_overlay_ = std::make_unique<ui::ConsoleDialog>(imgui_drawer_.get(), log_sink_);
    }
  }, rex::ui::BindOpens::kDeveloper);
  rex::ui::RegisterBind("bind_settings", "F4", "Toggle settings overlay", [this] {
    if (settings_overlay_) {
      settings_overlay_.reset();
    } else {
      settings_overlay_ = std::make_unique<ui::SettingsDialog>(imgui_drawer_.get(), config_path_);
    }
  }, rex::ui::BindOpens::kDeveloper);
  rex::ui::RegisterBind("bind_achievements", "F7", "Toggle achievements overlay", [this] {
    if (achievements_overlay_) {
      achievements_overlay_.reset();
    } else {
      achievements_overlay_ = CreateAchievementsOverlay();
    }
  });

  OnCreateDialogs(imgui_drawer_.get());
}

void ReXApp::LaunchModule() {
  app_context().CallInUIThreadDeferred([this]() {
    // Register the achievement notification callback now that the runtime and
    // KernelState are guaranteed to exist. Done here (not OnCreateDialogs)
    // because KernelState is null during SetupPresentation.
    /*
     * The achievements notification is created when needed, not at startup.
     *
     * An ImGuiDialog registers itself in the ImGuiDrawer in its constructor and stays there for its
     * whole life. And as soon as the Presenter sees one UI drawer registered, it stops presenting from
     * the game thread and asks the UI thread to paint, which coalesces the requests: the mailbox ends
     * up discarding half of the frames with their GPU work already done.
     *
     * Measured on the console: this dialog (which draws nothing until an achievement pops) was created
     * 0.7 s after startup and dragged presentation down from ~18 to ~9 images per second for the whole
     * session. By creating it only when the first event arrives, the game presents every frame it
     * renders.
     */
    if (achievement_notification_listener_ == 0 && runtime_ && runtime_->kernel_state()) {
      achievement_notification_listener_ = achievements().RegisterNotificationCallback(
          [this](const rex::system::AchievementEvent& event) {
            rex::system::AchievementEvent copy = event;
            app_context().CallInUIThreadDeferred([this, copy]() {
              if (!achievement_notification_) {
                achievement_notification_ = std::shared_ptr<ui::AchievementNotificationDialog>(
                    CreateAchievementNotificationDialog());
              }
              if (achievement_notification_) {
                achievement_notification_->Push(copy);
              }
            });
          });
    }

    OnPreLaunchModule();

    auto main_thread = runtime_->PrepareModuleLaunch();
    if (!main_thread) {
      REXLOG_ERROR("Failed to launch module");
      app_context().QuitFromUIThread();
      return;
    }

    auto* graphics_system = runtime_->graphics_system();
    if (graphics_system && !runtime_->cache_root().empty()) {
      uint32_t title_id = runtime_->kernel_state()->title_id();
      if (title_id != 0) {
        REXLOG_INFO("Initializing shader storage for title {:08X}...", title_id);
        graphics_system->InitializeShaderStorage(runtime_->cache_root(), title_id, true);
      }
    }

    OnPostLaunchModule(main_thread.get());
    main_thread->Resume();

    module_thread_ = std::thread([this, main_thread = std::move(main_thread)]() mutable {
      main_thread->Wait(0, 0, 0, nullptr);
      OnGuestThreadExit(main_thread.get());
      REXLOG_INFO("Execution complete");
      if (!shutting_down_.load(std::memory_order_acquire)) {
        app_context().CallInUIThread([this]() { app_context().QuitFromUIThread(); });
      }
    });
  });
}

std::function<void(PathConfig)> ReXApp::MakeResumeCallback() {
  return [this](PathConfig paths) {
    if (shutting_down_.load(std::memory_order_acquire))
      return;
    if (!ConstructRuntime(std::move(paths))) {
      app_context().QuitFromUIThread();
      return;
    }
    LaunchModule();
  };
}

void ReXApp::OnKeyDown(ui::KeyEvent& e) {
  rex::ui::ProcessKeyEvent(e);
}

void ReXApp::OnClosing(ui::UIEvent& e) {
  (void)e;
  REXLOG_INFO("Window closing, shutting down...");
  shutting_down_.store(true, std::memory_order_release);
  if (runtime_ && runtime_->kernel_state()) {
    runtime_->kernel_state()->TerminateTitle();
  }
  // Port 159 (from fnxf_xiii, banjo_switch_close_shutdown): the app's own shutdown first, which the hard exit below
  // skips (the process ended with GPU work in flight and the shader cache's last batch unwritten). On a thread of its
  // own, waited for at most 3 s: a shutdown that runs into the deadlock below is left behind.
  if (REXCVAR_GET(banjo_switch_close_shutdown)) {
    static std::atomic<bool> app_shutdown_done{false};
    auto* worker = new std::thread([this]() {
      OnShutdown();
      app_shutdown_done.store(true, std::memory_order_release);
    });
    const auto give_up = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!app_shutdown_done.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < give_up)
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    if (app_shutdown_done.load(std::memory_order_acquire)) {
      worker->join();
      delete worker;
      REXLOG_INFO("App shutdown done.");
    } else {
      REXLOG_WARN("App shutdown still running after 3 s: exiting without it.");  // the thread is left (never joined)
    }
  }
  // Hard-exit rather than run subsystem teardown, which can deadlock on a host
  // lock still held by a straggler TerminateTitle left running. Flush (not
  // ShutdownLogging, which frees loggers a straggler may still use); the OS
  // reclaims the rest.
  REXLOG_INFO("Title terminated; hard-exiting process.");
  rex::FlushLogging();
#if REX_PLATFORM_SWITCH
  // std::_Exit returns the NRO to hbloader with every guest, GPU and audio
  // thread still alive, and hbmenu then crashes on heap pages those threads'
  // stacks keep aliased. The process must end, and an application has to ask
  // the system for it (svcExitProcess is reported as "closed because an error
  // occurred"): with __nx_applet_exit_mode = 1, libnx closes the services and
  // sends ISelfController::Exit. See windowed_app_main_switch.cpp.
  std::fflush(nullptr);
  if (REXCVAR_GET(banjo_switch_close_shutdown)) {
    appletUnlockExit();  // port 159: locked after the config was read
  }
  __nx_applet_exit_mode = 1;
  __libnx_exit(0);
#else
  std::_Exit(0);
#endif
}

bool ReXApp::OnCloseRequested(ui::UIEvent& e) {
  (void)e;
  return OnWindowCloseRequested();
}

void ReXApp::OnResize(ui::UISetupEvent& e) {
  (void)e;
  if (!window_) {
    return;
  }
  OnWindowPixelSizeChanged(window_->GetActualPhysicalWidth(), window_->GetActualPhysicalHeight());
  OnWindowResized(window_->GetActualLogicalWidth(), window_->GetActualLogicalHeight());
}

void ReXApp::OnDpiChanged(ui::UISetupEvent& e) {
  (void)e;
  if (!window_) {
    return;
  }
  OnDpiScaleChanged(float(window_->GetDpi()) / float(window_->GetMediumDpi()));
}

void ReXApp::OnGotFocus(ui::UISetupEvent& e) {
  (void)e;
  OnWindowFocusChanged(true);
}

void ReXApp::OnLostFocus(ui::UISetupEvent& e) {
  (void)e;
  OnWindowFocusChanged(false);
}

void ReXApp::OnMinimized(ui::UIEvent& e) {
  (void)e;
  OnWindowMinimized();
}

void ReXApp::OnRestored(ui::UIEvent& e) {
  (void)e;
  OnWindowRestored();
}

void ReXApp::OnDestroy() {
  // Notify subclass before cleanup
  OnShutdown();

  // Unregister overlay keybinds before destroying dialogs
  rex::ui::UnregisterBind("bind_debug_overlay");
  rex::ui::UnregisterBind("bind_console");
  rex::ui::UnregisterBind("bind_settings");
  rex::ui::UnregisterBind("bind_achievements");

  // ImGui cleanup (reverse of setup)
  if (achievement_notification_listener_ != 0) {
    if (runtime_ && runtime_->kernel_state()) {
      achievements().UnregisterCallback(achievement_notification_listener_);
    }
    achievement_notification_listener_ = 0;
  }
  achievement_notification_.reset();
  achievements_overlay_.reset();
  settings_overlay_.reset();
  console_overlay_.reset();
  debug_overlay_.reset();
  own_overlay_.reset();
  if (imgui_drawer_) {
    imgui_drawer_->SetPresenterAndImmediateDrawer(nullptr, nullptr);
    imgui_drawer_.reset();
  }
  // immediate_drawer_ was already unlinked from imgui_drawer_ above. Detach it
  // from its presenter so SDK mode runs OnLeavePresenter before disposal; in
  // detached mode the drawer never had a presenter, so SetPresenter(nullptr) is
  // a no-op.
  if (immediate_drawer_) {
    immediate_drawer_->SetPresenter(nullptr);
    immediate_drawer_.reset();
  }
  if (runtime_) {
    runtime_->set_display_window(nullptr);
    runtime_->set_imgui_drawer(nullptr);
  }
  // Window/runtime cleanup
  if (window_) {
    window_->SetPresenter(nullptr);
  }
  if (module_thread_.joinable()) {
    module_thread_.join();
  }
  if (window_) {
    window_->RemoveInputListener(this);
    window_->RemoveListener(this);
  }
  // peggle1-nx (2026-10-21): the runtime first, while the window is still alive. Its input system's keyboard/mouse
  // driver detaches from the window in its destructor (MnkInputDriver::DetachFromWindow); with the window gone first
  // that touched a destroyed window and threw std::system_error ("Invalid argument") out of a destructor: a
  // std::terminate crash log at every exit on the console.
  runtime_.reset();
  window_.reset();
}

void ReXApp::SetGuestFrameStats(ui::DebugOverlayDialog::FrameStatsProvider provider) {
  frame_stats_provider_ = provider;
  if (debug_overlay_) {
    debug_overlay_->SetStatsProvider(provider);
  }
}

}  // namespace rex
