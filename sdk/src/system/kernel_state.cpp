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

#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <string>

#include <fmt/format.h>
#include <rex/assert.h>
#include <rex/cvar.h>
#include <rex/filesystem/device_path_rule.h>  // port 2072
#include <rex/latched_switch.h>  // port 1178
#include <rex/image_info.h>
#include <rex/logging.h>
#include <rex/math.h>
#include <rex/ppc/function.h>
#include <rex/runtime.h>
#include <rex/stream.h>
#include <rex/thread/atomic.h>
#include <rex/string.h>
#include <rex/kernel/xboxkrnl/threading.h>
#include <rex/system/kernel_module.h>
#include <rex/system/kernel_state.h>
#include <rex/system/module_name_rule.h>  // port 547 (tested)
#include <rex/system/achievement_names_rule.h>  // port 553 (tested)
#include <fstream>  // port 553: names.toml
#include <rex/system/function_dispatcher.h>
#include <chrono>
#include <thread>

#include <rex/system/flags.h>
#include <rex/system/guest_path.h>
#include <rex/system/item_wait.h>  // port 2001 (tested)
#include <rex/system/user_module.h>
#include <rex/system/xevent.h>
#include <rex/system/xmodule.h>
#include <rex/system/xmutant.h>
#include <rex/system/xnotifylistener.h>
#include <rex/system/xobject.h>
#include <rex/system/xsemaphore.h>
#include <rex/system/xthread.h>
#include <rex/kernel/guest_block_hook.h>  // game-code batch 4, idea 256
#include <rex/system/xtimer.h>
#include <rex/sys_counters.h>

// blur-nx (2026-11-11): which notification listeners of the system area get the startup notifications
// (KernelState::RegisterNotifyListener).
REXCVAR_DEFINE_STRING(notify_startup_listeners, "first", "Kernel",
                      "Which XNotify listeners of the system area get the startup notifications (XN_SYS_UI, "
                      "SIGNINCHANGED, INPUTDEVICESCHANGED, INPUTDEVICECONFIGCHANGED): first = only the first made "
                      "(Xenia's rule; a race when a game makes several on different threads: Blur's boot then waits "
                      "forever under load), all = every one once when it is made, second = only the second (a test "
                      "that reproduces the bad order)")
    .allowed({"first", "all", "second"})
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);


// renut-ultimate (2026-11-16, port 143; tw2de_nx's kernel fixes, off by default: the user's word, "make sure its off by
// default"; the speed-up, the deferred delay of 0 with the event reset it needs, ON: "port the speed ups as on by
// default"). rex/ppc/function.h g_u64_args_whole.
REXCVAR_DEFINE_BOOL(kernel_u64_args_whole, false, "Kernel",
                    "tw2de_nx (exact): an export's 64-bit integer argument (u64) read whole, not only its low word "
                    "(XamFormatDateString / XamFormatTimeString's FILETIME, XamNotifyCreateListener's mask, an XUID). "
                    "false: the low word, as before");
// Port 553 (2026-12-04, GitHub issue 2 of renut_nx_ultimate_base: PortZone's names.toml; fnxf_xiii's form): the game's
// achievements, from its XDBF, written to <user data>/achievements/names.toml beside the unlock file at each start (only
// when the text differs: no SD write at an ordinary start). rex/system/achievement_names_rule.h.
REXCVAR_DEFINE_BOOL(achievements_names_file, true, "Kernel",
                    "Write the game's achievements (names, descriptions, locked texts and gamerscore in its languages, "
                    "from default.xex) to achievements/names.toml beside the unlock file at each start, for launchers "
                    "and stores (PortZone). false: not written (one already there is left as it is)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 547 (fnxf_xiii-2, 2026-11-10; rex/system/module_name_rule.h): a DLL asked for under another spelling of its path.
REXCVAR_DEFINE_BOOL(kernel_module_same_name, true, "Kernel",
                    "XexLoadImage of a DLL whose file name equals a loaded DLL's (another folder or case) gives that "
                    "module, as the console's loader does. false: only the same whole path (loading the file again "
                    "fails when it takes the first one's addresses)");
// tw2de_nx (2026-10-31): the overlapped's event reset as the deferred operation starts, as the console (and Windows) do.
// deadpool-nx (v1.0.1, 25a2e309).
REXCVAR_DEFINE_BOOL(deadpool_overlapped_result_last, true, "Kernel",
                    "deadpool-nx: a completed overlapped's extended error and length are stored before its result, with "
                    "a release fence between, so a guest that polls the result (XHasOverlappedIoCompleted) on another "
                    "core then reads the new length. false: the result first, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(kernel_overlapped_reset_event, true, "Kernel",
                    "tw2de_nx (exact): a deferred overlapped call (XamContentCreate, XamEnumerate, the XamShow* "
                    "dialogs) resets the overlapped's event as it starts, as the console does: a signal left from an "
                    "earlier operation on the same overlapped would end the caller's wait for this one at once, its "
                    "result still IO_PENDING (FINAL FANTASY XIII's save list showed 41 of 51 saves). On by default "
                    "with kernel_deferred_overlapped_delay_ms 0, which needs it. false: the event as it was, as before");
// tw2de_nx (2026-10-30): Xenia's fixed 100 ms before every deferred overlapped call completes; 0 (no wait) by default.
REXCVAR_DEFINE_INT32(kernel_deferred_overlapped_delay_ms, 0, "Kernel",
                     "tw2de_nx: milliseconds a deferred overlapped call (XamContentCreate, XamEnumerate, the XamShow* "
                     "dialogs) waits before it completes; 0 by default: completed as soon as the dispatch thread runs it "
                     "(still asynchronous), with kernel_overlapped_reset_event on. 100 is Xenia's and the value before "
                     "(a save list's load screen that opens 19 saves waited 1.9 s; each one's own work ~15 ms)");

// pokersmash-nx (2026-11-25): see PrepareModuleLaunch.
REXCVAR_DEFINE_BOOL(kernel_main_thread_cpu0, false, "Kernel",
                    "The title's main thread starts on hardware thread 0 (processor mask 1), as on the console: its "
                    "KeGetCurrentProcessorNumber is 0 (Poker Smash's main thread calls DbgBreakPoint otherwise). The "
                    "round-robin number it would have taken is skipped, so every later thread keeps the number it had. "
                    "On the PC (6 or more logical processors) the main thread's host affinity is then processor 0. "
                    "Off (the base's default): the main thread takes the next number of the round-robin every thread "
                    "without a mask takes, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace rex::ppc {
bool g_u64_args_whole = false;  // port 143: rex/ppc/function.h
}  // namespace rex::ppc

namespace rex::system {

// This is a global object initialized with the XboxkrnlModule.
// It references the current kernel state object that all kernel methods should
// be using to stash their variables.
KernelState* shared_kernel_state_ = nullptr;

#if defined(_WIN32)
KernelState* kernel_state() {
  REX_SYS_CENSUS(rex::syscount::kCensusKernelState, 1);
  return shared_kernel_state_;
}
#endif

KernelState::KernelState(Runtime* emulator)
    : emulator_(emulator),
      memory_(emulator->memory()),
      dispatch_thread_running_(false),
      dpc_list_(emulator->memory()) {
  function_dispatcher_ = emulator->function_dispatcher();
  file_system_ = emulator->file_system();
  rex::ppc::g_u64_args_whole = REXCVAR_GET(kernel_u64_args_whole);  // port 143

  app_manager_ = std::make_unique<xam::AppManager>();
  user_profile_ = std::make_unique<xam::UserProfile>();
  user_profile_->set_kernel_state(this);

  auto user_data_root = emulator_->user_data_root();
  if (!user_data_root.empty()) {
    user_data_root = rex::filesystem::WholePath(user_data_root);  // port 2072
  }
  content_manager_ = std::make_unique<xam::ContentManager>(this, user_data_root);

  if (shared_kernel_state_ != nullptr) {
    REXSYS_ERROR("KernelState constructed but shared_kernel_state_ already set");
    rex::FatalError("Double initialization of KernelState");
  }
  shared_kernel_state_ = this;

  // Allocate KernelGuestGlobals early so xboxkrnl module can wire exports.
  kernel_guest_globals_ = memory_->SystemHeapAlloc(sizeof(KernelGuestGlobals));
  auto globals = memory_->TranslateVirtual<KernelGuestGlobals*>(kernel_guest_globals_);
  std::memset(globals, 0, sizeof(KernelGuestGlobals));

  // Initialize object type pool tags
  globals->ExThreadObjectType.pool_tag = memory::make_fourcc('T', 'h', 'r', 'd');
  globals->ExEventObjectType.pool_tag = memory::make_fourcc('E', 'v', 'n', 't');
  globals->ExMutantObjectType.pool_tag = memory::make_fourcc('M', 'u', 't', 'a');
  globals->ExSemaphoreObjectType.pool_tag = memory::make_fourcc('S', 'e', 'm', 'a');
  globals->ExTimerObjectType.pool_tag = memory::make_fourcc('T', 'i', 'm', 'r');
  globals->IoCompletionObjectType.pool_tag = memory::make_fourcc('I', 'o', 'C', 'p');
  globals->IoDeviceObjectType.pool_tag = memory::make_fourcc('I', 'o', 'D', 'v');
  globals->IoFileObjectType.pool_tag = memory::make_fourcc('I', 'o', 'F', 'l');
  globals->ObDirectoryObjectType.pool_tag = memory::make_fourcc('O', 'b', 'D', 'r');
  globals->ObSymbolicLinkObjectType.pool_tag = memory::make_fourcc('O', 'b', 'S', 'l');

  // Initialize UsbdBootEnumerationDoneEvent as a signaled manual-reset event
  auto* usbd_event = reinterpret_cast<X_DISPATCH_HEADER*>(&globals->UsbdBootEnumerationDoneEvent);
  usbd_event->type = 1;  // NotificationEvent
  usbd_event->signal_state = 1;

  // Initialize OddObj self-referencing pointer
  uint32_t oddobject_offset = kernel_guest_globals_ + offsetof(KernelGuestGlobals, OddObj);
  globals->OddObj.field0 = 0x1000000;
  globals->OddObj.field4 = 1;
  globals->OddObj.points_to_self =
      oddobject_offset + offsetof(X_UNKNOWN_TYPE_REFED, points_to_self);
  globals->OddObj.points_to_prior = globals->OddObj.points_to_self;

  // Initialize process structs
  InitializeProcess(&globals->idle_process, X_PROCTYPE_IDLE, 0, 0, 0);
  globals->idle_process.quantum = 0x7F;

  InitializeProcess(&globals->system_process, X_PROCTYPE_SYSTEM, 2, 5, 9);
  SetProcessTLSVars(&globals->system_process, 32, 0, 0);

  // Title process needs minimal initialization here so threads created before
  // SetExecutableModule (e.g. XMA decoder) can link into its thread_list.
  // SetExecutableModule will re-initialize it fully with XEX header values.
  InitializeProcess(&globals->title_process, X_PROCTYPE_USER, 0, 0, 0);
}

void KernelState::InitializeProcess(X_KPROCESS* process, uint32_t process_type, uint8_t unk_18,
                                    uint8_t unk_19, uint8_t unk_1A) {
  process->unk_18 = unk_18;
  process->unk_19 = unk_19;
  process->unk_1A = unk_1A;
  process->unk_1B = 0x06;
  process->quantum = 60;
  process->clrdataa_masked_ptr = 0;
  process->thread_count = 0;
  process->kernel_stack_size = 16 * 1024;
  process->tls_slot_size = 0x80;
  process->process_type = static_cast<uint8_t>(process_type);
  util::XeInitializeListHead(&process->thread_list, memory_);
  util::XeInitializeListHead(&process->unk_54, memory_);
}

void KernelState::SetProcessTLSVars(X_KPROCESS* process, uint32_t num_slots, uint32_t tls_data_size,
                                    uint32_t tls_raw_data_address) {
  uint32_t slots_padded = (num_slots + 3) & ~uint32_t(3);
  process->tls_slot_size = static_cast<uint16_t>(4 * slots_padded);
  process->tls_static_data_address = tls_raw_data_address;

  // Initialize TLS bitmap - mark used slots with 1s in HIGH bits (matching xenia).
  // Xenia formula: bitmap[count_div32] = -1 << (32 - ((num_slots + 3) & 0x1C))
  uint32_t bitmap_slots = slots_padded / 32;
  for (uint32_t i = 0; i < 8; i++) {
    if (i < bitmap_slots) {
      process->tls_slot_bitmap[i] = 0xFFFFFFFF;
    } else if (i == bitmap_slots) {
      uint32_t remaining = slots_padded % 32;
      process->tls_slot_bitmap[i] = remaining ? ~0u << (32 - remaining) : 0;
    } else {
      process->tls_slot_bitmap[i] = 0;
    }
  }
}

KernelState::~KernelState() {
  app_manager_.reset();

  // Stop the dispatch thread before touching the object table
  if (dispatch_thread_running_) {
    {  // port 2001: under the wait's lock, or the thread may look at it just before and wait past the notify, for ever
      auto global_lock = global_critical_region_.Acquire();
      dispatch_thread_running_ = false;
    }
    dispatch_cond_.notify_all();
    dispatch_thread_->Wait(0, 0, 0, nullptr);
  }

  // Unload through UnloadUserModule so the recompiled-DLL teardown runs.
  // call_entry=false because guest DllMain is unsafe at shutdown.
  while (!user_modules_.empty()) {
    object_ref<UserModule> module = user_modules_.back();
    UnloadUserModule(module, /*call_entry=*/false);
  }
  executable_module_.reset();
  kernel_modules_.clear();
  if (!module_libraries_.empty()) {
    REXSYS_ERROR("~KernelState: {} recompiled libraries still loaded after module sweep",
                 module_libraries_.size());
    module_libraries_.clear();
  }

  // Unregister all notify listeners.
  notify_listeners_.clear();

  // Safe to reset now: Runtime::Shutdown has already stopped graphics,
  // audio, and input before destroying KernelState.
  object_table_.Reset();

  // Destroy any host fibers that were not explicitly cleaned up.
  for (auto& [guest_addr, info] : fiber_map_) {
    if (info.host_fiber) {
      info.host_fiber->Destroy();
    }
    if (!info.is_thread_fiber && info.guest_stack_bottom) {
      memory_->LookupHeap(0x70000000)->Release(info.guest_stack_bottom);
    }
    if (info.guest_context_addr) {
      memory_->SystemHeapFree(info.guest_context_addr);
    }
  }
  fiber_map_.clear();

  if (kernel_guest_globals_) {
    memory_->SystemHeapFree(kernel_guest_globals_);
    kernel_guest_globals_ = 0;
  }

  if (shared_kernel_state_ == this) {
    shared_kernel_state_ = nullptr;
  } else {
    REXSYS_ERROR("~KernelState: shared_kernel_state_ does not match this instance");
  }

  // Drain last: FreeLibrary runs the DLL's host static dtors.
  deferred_unload_libraries_.clear();
}

KernelState* KernelState::shared() {
  return shared_kernel_state_;
}

uint32_t KernelState::title_id() const {
  assert_not_null(executable_module_);

  xex2_opt_execution_info* exec_info = 0;
  executable_module_->GetOptHeader(XEX_HEADER_EXECUTION_INFO, &exec_info);

  if (exec_info) {
    return exec_info->title_id;
  }

  return 0;
}

util::XdbfGameData KernelState::title_xdbf() const {
  return module_xdbf(executable_module_);
}

util::XdbfGameData KernelState::module_xdbf(object_ref<UserModule> exec_module) const {
  assert_not_null(exec_module);

  uint32_t resource_data = 0;
  uint32_t resource_size = 0;
  if (XSUCCEEDED(exec_module->GetSection(fmt::format("{:08X}", exec_module->title_id()).c_str(),
                                         &resource_data, &resource_size))) {
    util::XdbfGameData db(memory()->TranslateVirtual(resource_data), resource_size);
    return db;
  }
  return util::XdbfGameData(nullptr, resource_size);
}

void KernelState::SetLoadedAchievements(std::vector<AchievementInfo> achievements) {
  achievement_manager_.ReplaceAchievements(std::move(achievements));
}

AchievementListenerHandle KernelState::RegisterAchievementUnlockCallback(
    AchievementUnlockCallback cb) {
  return achievement_manager_.RegisterUnlockCallback(
      [cb = std::move(cb)](const AchievementEvent& event) { cb(event.achievement); });
}

void KernelState::UnlockAchievement(uint32_t id) {
  (void)achievement_manager_.UnlockAchievement(id, AchievementNotification::kShow);
}

bool KernelState::IsAchievementUnlocked(uint32_t id) const {
  return achievement_manager_.IsUnlocked(id);
}

uint64_t KernelState::GetAchievementUnlockTime(uint32_t id) const {
  return achievement_manager_.GetUnlockTime(id);
}

std::vector<AchievementInfo> KernelState::loaded_achievements() const {
  return achievement_manager_.ListAchievements();
}

namespace {
// One text of the title's XDBF (port 1468, idea 6669).
[[gnu::noinline]] void ReadTitleText(const util::XdbfGameData& db, XLanguage language, uint16_t id, std::string& out) {
  out = db.GetStringTableEntry(language, id);
}

// Port 553: names.toml from the title's XDBF (achievements_names_file). Nothing is written when the XDBF has no
// achievements, when the text equals the file's, or when the folder cannot be made; a write goes through a .tmp file.
void WriteAchievementNames(const util::XdbfGameData& db, uint32_t title_id, const std::filesystem::path& path) {
  const auto raw = db.GetAchievements();
  if (raw.empty() || path.empty()) {
    return;
  }
  static constexpr XLanguage kLanguages[kAchievementNameLanguageCount] = {
      XLanguage::kEnglish, XLanguage::kGerman, XLanguage::kFrench, XLanguage::kSpanish, XLanguage::kItalian};
  bool present[kAchievementNameLanguageCount] = {};
  size_t languages = 0;
  for (size_t l = 0; l < kAchievementNameLanguageCount; ++l) {
    present[l] = !db.title(kLanguages[l]).empty();
    languages += present[l] ? 1 : 0;
  }
  std::vector<AchievementNameEntry> entries;
  entries.reserve(raw.size());
  for (const auto& a : raw) {
    AchievementNameEntry& e = entries.emplace_back();
    e.id = uint16_t(a.id);
    e.gamerscore = uint16_t(a.gamerscore);
    e.flags = uint32_t(a.flags);
    for (size_t l = 0; l < kAchievementNameLanguageCount; ++l) {
      if (!present[l]) {
        continue;
      }
      e.text[l].present = true;
      ReadTitleText(db, kLanguages[l], a.label_id, e.text[l].label);
      ReadTitleText(db, kLanguages[l], a.description_id, e.text[l].description);
      ReadTitleText(db, kLanguages[l], a.unachieved_id, e.text[l].locked);
    }
  }
  const std::string text = AchievementNamesToml(title_id, entries);
  // Port 1468 (idea 6669): one letter more than the text has is asked for, into one buffer; the file is written by the
  // function that writes the unlock file.
  if (std::ifstream in(path, std::ios::binary); in) {
    std::string old(text.size() + 1, 0);
    in.read(old.data(), std::streamsize(old.size()));
    old.resize(size_t(in.gcount()));
    if (old == text) {
      return;  // unchanged: no write
    }
  }
  if (!WriteTextFileByTmp(path, text, "[achievements] names.toml")) {
    return;
  }
  REXSYS_INFO("[achievements] {} achievements in {} of the five languages written to {}", entries.size(), languages,
              path.string());
}
}  // namespace

void KernelState::LoadAchievementsData() {
  std::vector<AchievementInfo> achievements;

  const util::XdbfGameData db = title_xdbf();
  if (db.is_valid()) {
    const XLanguage language =
        db.GetExistingLanguage(static_cast<XLanguage>(rex::system::EffectiveLanguage()));
    for (const auto& entry : db.GetAchievements()) {
      AchievementInfo& info = achievements.emplace_back();
      info.id = entry.id;
      ReadTitleText(db, language, entry.label_id, info.label);
      ReadTitleText(db, language, entry.description_id, info.description);
      ReadTitleText(db, language, entry.unachieved_id, info.unachieved_description);
      info.image_id = entry.image_id;
      info.gamerscore = entry.gamerscore;
      info.flags = entry.flags;
    }
  }

  SetLoadedAchievements(std::move(achievements));
  if (auto metadata_path = emulator_->FindMetadataPath("achievements.toml")) {
    achievement_manager_.LoadMetadataFile(*metadata_path);
  }

  // Set up the unlock save path and restore persisted state.
  const auto user_root = emulator_->user_data_root();
  if (!user_root.empty()) {
    const std::filesystem::path folder = user_root / "achievements";
    achievement_manager_.SetUnlockSavePath(folder / fmt::format("{:08X}.toml", title_id()));
    achievement_manager_.LoadUnlockState();
    // Port 553: names.toml beside the unlock file (achievements_names_file).
    if (db.is_valid() && REXCVAR_GET(achievements_names_file)) {
      WriteAchievementNames(db, title_id(), folder / "names.toml");
    }
  }
}

uint32_t KernelState::process_type() const {
  auto globals = memory_->TranslateVirtual<KernelGuestGlobals*>(kernel_guest_globals_);
  return globals->title_process.process_type;
}

void KernelState::set_process_type(uint32_t value) {
  auto globals = memory_->TranslateVirtual<KernelGuestGlobals*>(kernel_guest_globals_);
  globals->title_process.process_type = uint8_t(value);
}

uint32_t KernelState::AllocateTLS(PPCContext* context) {
  if (!context) {
    REXSYS_ERROR("AllocateTLS: null PPCContext");
    return X_TLS_OUT_OF_INDEXES;
  }

  auto globals = memory()->TranslateVirtual<KernelGuestGlobals*>(GetKernelGuestGlobals());
  auto tls_lock = &globals->tls_lock;
  auto old_irql = kernel::xboxkrnl::xeKeKfAcquireSpinLock(context, tls_lock);

  uint32_t result = X_TLS_OUT_OF_INDEXES;

  auto current_thread = XThread::GetCurrentThread();
  if (!current_thread) {
    REXSYS_ERROR("AllocateTLS: no current thread");
    kernel::xboxkrnl::xeKeKfReleaseSpinLock(context, tls_lock, old_irql);
    return X_TLS_OUT_OF_INDEXES;
  }

  auto process_ptr = memory()->TranslateVirtual<X_KPROCESS*>(
      static_cast<uint32_t>(current_thread->guest_object<X_KTHREAD>()->process));
  if (!process_ptr) {
    REXSYS_ERROR("AllocateTLS: failed to resolve current process");
    kernel::xboxkrnl::xeKeKfReleaseSpinLock(context, tls_lock, old_irql);
    return X_TLS_OUT_OF_INDEXES;
  }

  for (uint32_t bitmap_index = 0; bitmap_index < 8; ++bitmap_index) {
    uint32_t bitmap_value = static_cast<uint32_t>(process_ptr->tls_slot_bitmap[bitmap_index]);
    uint32_t leading_zeros = rex::lzcnt(bitmap_value);
    if (leading_zeros == 32) {
      continue;
    }

    uint32_t slot = bitmap_index * 32 + leading_zeros;
    if (slot >= 256) {
      continue;
    }

    uint32_t bit_index = 31 - leading_zeros;
    process_ptr->tls_slot_bitmap[bitmap_index] = bitmap_value & ~(1U << bit_index);
    result = slot;
    break;
  }

  kernel::xboxkrnl::xeKeKfReleaseSpinLock(context, tls_lock, old_irql);
  return result;
}

void KernelState::FreeTLS(PPCContext* context, uint32_t slot) {
  if (!context) {
    REXSYS_ERROR("FreeTLS: null PPCContext");
    return;
  }
  if (slot >= 256) {
    REXSYS_WARN("FreeTLS: invalid TLS slot {}", slot);
    return;
  }

  auto current_thread = XThread::GetCurrentThread();
  if (!current_thread) {
    REXSYS_ERROR("FreeTLS: no current thread");
    return;
  }

  auto current_kthread = current_thread->guest_object<X_KTHREAD>();
  if (!current_kthread) {
    REXSYS_ERROR("FreeTLS: failed to resolve current KTHREAD");
    return;
  }

  auto process_ptr =
      memory()->TranslateVirtual<X_KPROCESS*>(static_cast<uint32_t>(current_kthread->process));
  if (!process_ptr) {
    REXSYS_ERROR("FreeTLS: failed to resolve current process");
    return;
  }

  auto globals = memory()->TranslateVirtual<KernelGuestGlobals*>(GetKernelGuestGlobals());
  auto tls_lock = &globals->tls_lock;
  auto old_irql = kernel::xboxkrnl::xeKeKfAcquireSpinLock(context, tls_lock);

  uint32_t bitmap_index = slot / 32;
  uint32_t bit_mask = 1U << (31 - (slot % 32));
  uint32_t bitmap_value = static_cast<uint32_t>(process_ptr->tls_slot_bitmap[bitmap_index]);

  if (bitmap_value & bit_mask) {
    REXSYS_WARN("FreeTLS: slot {} already free", slot);
    kernel::xboxkrnl::xeKeKfReleaseSpinLock(context, tls_lock, old_irql);
    return;
  }

  const std::vector<object_ref<XThread>> threads = object_table()->GetObjectsByType<XThread>();
  uint32_t current_process_ptr = static_cast<uint32_t>(current_kthread->process);

  for (const object_ref<XThread>& thread : threads) {
    if (!thread || !thread->is_guest_thread()) {
      continue;
    }
    auto thread_kthread = thread->guest_object<X_KTHREAD>();
    if (thread_kthread && static_cast<uint32_t>(thread_kthread->process) == current_process_ptr) {
      thread->SetTLSValue(slot, 0);
    }
  }

  process_ptr->tls_slot_bitmap[bitmap_index] = bitmap_value | bit_mask;

  kernel::xboxkrnl::xeKeKfReleaseSpinLock(context, tls_lock, old_irql);
}

void KernelState::RegisterTitleTerminateNotification(uint32_t routine, uint32_t priority) {
  TerminateNotification notify;
  notify.guest_routine = routine;
  notify.priority = priority;

  terminate_notifications_.push_back(notify);
}

void KernelState::RemoveTitleTerminateNotification(uint32_t routine) {
  for (auto it = terminate_notifications_.begin(); it != terminate_notifications_.end(); it++) {
    if (it->guest_routine == routine) {
      terminate_notifications_.erase(it);
      break;
    }
  }
}

void KernelState::RegisterModule(XModule* module) {}

void KernelState::UnregisterModule(XModule* module) {}

bool KernelState::RegisterUserModule(object_ref<UserModule> module) {
  auto lock = global_critical_region_.Acquire();

  for (auto user_module : user_modules_) {
    if (user_module->path() == module->path()) {
      // Already loaded.
      return false;
    }
  }

  user_modules_.push_back(module);
  return true;
}

void KernelState::UnregisterUserModule(UserModule* module) {
  auto lock = global_critical_region_.Acquire();

  for (auto it = user_modules_.begin(); it != user_modules_.end(); it++) {
    if ((*it)->path() == module->path()) {
      user_modules_.erase(it);
      return;
    }
  }
}

bool KernelState::IsKernelModule(const std::string_view name) {
  if (name.empty()) {
    // Executing module isn't a kernel module.
    return false;
  }
  // NOTE: no global lock required as the kernel module list is static.
  for (auto kernel_module : kernel_modules_) {
    if (kernel_module->Matches(name)) {
      return true;
    }
  }
  return false;
}

object_ref<KernelModule> KernelState::GetKernelModule(const std::string_view name) {
  assert_true(IsKernelModule(name));

  for (auto kernel_module : kernel_modules_) {
    if (kernel_module->Matches(name)) {
      return retain_object(kernel_module.get());
    }
  }

  return nullptr;
}

object_ref<XModule> KernelState::GetModule(const std::string_view name, bool user_only) {
  return FindLoadedModule(name, ResolveModulePath(name), user_only);
}

std::string KernelState::ResolveModulePath(const std::string_view name) {
  // The names FindLoadedModule answers without a path.
  if (name.empty() || rex::string::utf8_equal_case(name, "kernel32.dll") || IsKernelModule(name)) {
    return std::string(name);
  }
  auto entry = file_system_->ResolvePath(name);
  return entry ? entry->absolute_path() : std::string(name);
}

object_ref<XModule> KernelState::FindLoadedModule(const std::string_view name, const std::string_view path,
                                                  bool user_only) {
  if (name.empty()) {
    // NULL name = self.
    // TODO(benvanik): lookup module from caller address.
    return GetExecutableModule();
  } else if (rex::string::utf8_equal_case(name, "kernel32.dll")) {
    // Some games request this, for some reason. wtf.
    return nullptr;
  }

  // Search kernel modules under lock
  if (!user_only) {
    auto global_lock = global_critical_region_.Acquire();
    for (auto kernel_module : kernel_modules_) {
      if (kernel_module->Matches(name)) {
        return retain_object(kernel_module.get());
      }
    }
  }

  // Search user modules under lock (the path resolved WITHOUT it: ResolveModulePath)
  {
    auto global_lock = global_critical_region_.Acquire();
    for (auto user_module : user_modules_) {
      if (user_module->Matches(path)) {
        return retain_object(user_module.get());
      }
    }
  }
  return nullptr;
}

object_ref<XThread> KernelState::PrepareModuleLaunch(object_ref<UserModule> module) {
  if (!module->is_executable()) {
    return nullptr;
  }

  SetExecutableModule(module);
  REXSYS_DEBUG("KernelState: Preparing module launch...");

  // Create a thread to run in.
  // We start suspended so the caller can inspect/attach before resume.
  // pokersmash-nx (2026-11-25, kernel_main_thread_cpu0): the title's main thread on hardware thread 0, as on the
  // console. Created without a processor mask it takes the next number of the round-robin (GetFakeCpuNumber), so its
  // processor depends on how many threads were made before it: Poker Smash's main thread checks
  // KeGetCurrentProcessorNumber == 0 and calls DbgBreakPoint otherwise (sub_821F63B0), which stopped the game 14 s in
  // on Renut (with the emulated GPU's threads made first the number happened to come out 0). The round-robin's number
  // is still taken (and dropped), so the threads made after this one get the numbers they had before.
  static std::atomic<int8_t> main_cpu0_slot{0};  // port 1178
  const bool main_cpu0 = ::rex::LatchedFlag(main_cpu0_slot, [] { return bool(REXCVAR_GET(kernel_main_thread_cpu0)); });
  uint32_t main_flags = X_CREATE_SUSPENDED;
  if (main_cpu0) {
    main_flags |= 0x01000000u;  // processor mask 1 (bits 24-31 of the creation flags): hardware thread 0
    XThread::SkipFakeCpuNumber();
  }
  auto thread = object_ref<XThread>(new XThread(
      this, module->stack_size(), 0, module->entry_point(), 0, main_flags, true, true));

  // We know this is the 'main thread'.
  thread->set_name("Main XThread");

  X_STATUS result = thread->Create();
  if (XFAILED(result)) {
    REXSYS_ERROR("Could not create launch thread: {:08X}", result);
    return nullptr;
  }

  return thread;
}

object_ref<XThread> KernelState::LaunchModule(object_ref<UserModule> module) {
  auto thread = PrepareModuleLaunch(std::move(module));
  if (thread) {
    thread->Resume();
  }
  return thread;
}

object_ref<UserModule> KernelState::GetExecutableModule() {
  if (!executable_module_) {
    return nullptr;
  }
  return executable_module_;
}

void KernelState::SetExecutableModule(object_ref<UserModule> module) {
  if (module.get() == executable_module_.get()) {
    return;
  }
  executable_module_ = std::move(module);
  if (!executable_module_) {
    return;
  }

  // Update title process fields from the executable module.
  // Do NOT call InitializeProcess again - it was already called in the
  // constructor, and threads (XMA decoder, dispatch) may already be linked
  // into the thread_list. Reinitializing would orphan them.
  auto globals = memory_->TranslateVirtual<KernelGuestGlobals*>(kernel_guest_globals_);
  auto* pib = &globals->title_process;
  pib->unk_18 = 10;
  pib->unk_19 = 13;
  pib->unk_1A = 17;

  // Read default stack size from XEX header, align to 4KB, clamp to min 16KB.
  uint32_t default_stack_size = 0;
  executable_module_->GetOptHeader(XEX_HEADER_DEFAULT_STACK_SIZE, &default_stack_size);
  if (default_stack_size) {
    default_stack_size = rex::round_up(default_stack_size, 4096u);
    if (default_stack_size < 16 * 1024) {
      default_stack_size = 16 * 1024;
    }
    pib->kernel_stack_size = default_stack_size;
  }

  // Update title process TLS info from the executable module.
  xex2_opt_tls_info* tls_header = nullptr;
  executable_module_->GetOptHeader(XEX_HEADER_TLS_INFO, &tls_header);
  if (tls_header) {
    pib->tls_data_size = tls_header->data_size;
    pib->tls_raw_data_size = tls_header->raw_data_size;
    SetProcessTLSVars(pib, tls_header->slot_count, tls_header->data_size,
                      tls_header->raw_data_address);
  }

  // Setup the kernel's XexExecutableModuleHandle field.
  auto export_entry = emulator_->function_dispatcher()->export_resolver()->GetExportByOrdinal(
      "xboxkrnl.exe", 0x0193 /* XexExecutableModuleHandle */);
  if (export_entry) {
    assert_not_zero(export_entry->variable_ptr);
    auto variable_ptr = memory_->TranslateVirtual<be<uint32_t>*>(export_entry->variable_ptr);
    *variable_ptr = executable_module_->hmodule_ptr();
  }

  // Setup the kernel's ExLoadedImageName field
  export_entry = emulator_->function_dispatcher()->export_resolver()->GetExportByOrdinal(
      "xboxkrnl.exe", 0x01AF /* ExLoadedImageName */);
  if (export_entry) {
    char* variable_ptr = memory_->TranslateVirtual<char*>(export_entry->variable_ptr);
    rex::string::copy_truncating(variable_ptr, executable_module_->path(), kExLoadedImageNameSize);
  }

  // Spin up deferred dispatch worker.
  // TODO(benvanik): move someplace more appropriate (out of ctor, but around
  // here).
  if (!dispatch_thread_running_) {
    dispatch_thread_running_ = true;
    dispatch_thread_ = object_ref<XHostThread>(new XHostThread(this, 128 * 1024, 0, [this]() {
      auto global_lock = global_critical_region_.AcquireDeferred();
      while (dispatch_thread_running_) {
        global_lock.lock();
        if (!WaitForItem(dispatch_queue_, dispatch_thread_running_, dispatch_cond_, global_lock)) {  // port 2001
          global_lock.unlock();
          break;
        }
        auto fn = std::move(dispatch_queue_.front());
        dispatch_queue_.pop_front();
        REXSYS_NOISY_DEBUG("Dispatch thread processing queued item ({} remaining)",
                           dispatch_queue_.size());
        global_lock.unlock();

        // Throws out of fn leave the originating overlapped uncompleted and
        // the waiting guest thread stuck; fail visibly rather than swallow.
        try {
          fn();
        } catch (const std::exception& e) {
          REX_FATAL("Dispatch thread: deferred completion threw '{}'", e.what());
        } catch (...) {
          REX_FATAL("Dispatch thread: deferred completion threw non-std exception");
        }
        REXSYS_NOISY_DEBUG("Dispatch thread completed item");
      }
      return 0;
    }));
    dispatch_thread_->set_name("Kernel Dispatch");
    X_STATUS create_status = dispatch_thread_->Create();
    if (XFAILED(create_status)) {
      dispatch_thread_running_ = false;
      dispatch_thread_.reset();
      REX_FATAL("Failed to create kernel dispatch thread (status {:#x})", create_status);
    }
  }

  LoadAchievementsData();
}

void KernelState::LoadKernelModule(object_ref<KernelModule> kernel_module) {
  auto global_lock = global_critical_region_.Acquire();
  kernel_modules_.push_back(std::move(kernel_module));
}

object_ref<UserModule> KernelState::LoadUserModule(const std::string_view raw_name,
                                                   bool call_entry) {
  // Some games try to load relative to launch module, others specify full path.
  auto name = rex::string::utf8_find_name_from_guest_path(raw_name);
  std::string path(raw_name);
  if (name == raw_name) {
    assert_not_null(executable_module_);
    path = rex::string::utf8_join_guest_paths(
        rex::string::utf8_find_base_guest_path(executable_module_->path()), name);
  }

  // loading_paths_ serializes concurrent loaders of the same path; we
  // can't hold the global lock across LoadFromFile or DllMain ATTACH.
  {
    auto global_lock = global_critical_region_.Acquire();
    for (auto& existing_module : user_modules_) {
      if (existing_module->path() == path) {
        return existing_module;
      }
    }
    // Port 547 (fnxf_xiii-2, 2026-11-10, kernel_module_same_name): a module loaded before under another spelling of its
    // path (FF XIII-2 loads its zone DLLs as "%s\z%04d.xex" from more than one place) is the same module, as the
    // console's loader finds it by its file name; loading it again failed (its address range taken by the first) and
    // the zone ran without its code. Never the executable.
    static std::atomic<int8_t> same_name_slot{0};  // port 1178
    const bool same_name =
        ::rex::LatchedFlag(same_name_slot, [] { return bool(REXCVAR_GET(kernel_module_same_name)); });
    if (same_name) {
      for (auto& existing_module : user_modules_) {
        if (!existing_module->is_executable() && rex::system::SameModuleFile(existing_module->path(), path)) {
          REXSYS_INFO("LoadUserModule: '{}' is the loaded '{}' (kernel_module_same_name)", path,
                      existing_module->path());
          return existing_module;
        }
      }
    }
    auto [it, inserted] = loading_paths_.emplace(path);
    (void)it;
    if (!inserted) {
      REXSYS_WARN("LoadUserModule: '{}' already being loaded by another thread", path);
      return nullptr;
    }
  }

  struct LoadingMarkerGuard {
    KernelState* ks;
    const std::string& key;
    ~LoadingMarkerGuard() {
      auto lock = ks->global_critical_region_.Acquire();
      ks->loading_paths_.erase(key);
    }
  } loading_guard{this, path};

  auto module = object_ref<UserModule>(new UserModule(this));
  X_STATUS status = module->LoadFromFile(path);
  if (XFAILED(status)) {
    auto global_lock = global_critical_region_.Acquire();
    object_table()->ReleaseHandle(module->handle());
    return nullptr;
  }

  module->Dump();

  // Wire recompiled code (if any) before publishing to user_modules_, so a
  // failure in this block leaves no half-loaded entry behind.
  auto recomp = FindRecompiledModule(path);
  if (!recomp) {
    // ds3-nx (2026-10-24, sdk-patches/0015; port 57)
    REXSYS_WARN("LoadUserModule: no recompiled code registered for '{}' (its functions will not run)", path);
  }
  bool wired_recomp = false;
  if (recomp && !recomp->shared_lib_name.empty()) {
    const std::string& lib_key = recomp->guest_path;

    {
      auto global_lock = global_critical_region_.Acquire();
      auto [lib_it, inserted] = module_libraries_.emplace(lib_key, rex::platform::DynamicLibrary{});
      if (!inserted) {
        REXSYS_ERROR("Recompiled module '{}' already loaded; refusing duplicate load", lib_key);
        object_table()->ReleaseHandle(module->handle());
        return nullptr;
      }
    }

    rex::platform::DynamicLibrary library_local;
    if (!library_local.Load(std::filesystem::path(recomp->shared_lib_name),
                            rex::platform::SymbolResolution::kImmediate)) {
      REXSYS_ERROR("Failed to load shared library for module '{}'", recomp->pe_name);
    } else {
      auto register_func = reinterpret_cast<runtime::FunctionDispatcher::RegisterFn>(
          library_local.GetRawSymbol("ReXModule_Register"));
      using GetImageInfoFn = const rex::PPCImageInfo* (*)();
      auto get_image_info =
          reinterpret_cast<GetImageInfoFn>(library_local.GetRawSymbol("ReXModule_GetImageInfo"));
      if (!register_func) {
        REXSYS_ERROR("ReXModule_Register not found in '{}'", recomp->shared_lib_name);
      } else if (!get_image_info) {
        REXSYS_ERROR("ReXModule_GetImageInfo not found in '{}'", recomp->shared_lib_name);
      } else {
        auto* xex = module->xex_module();
        const auto* image_info = get_image_info();
        if (!image_info) {
          REXSYS_ERROR("ReXModule_GetImageInfo returned null for '{}'", recomp->shared_lib_name);
        } else if (image_info->image_base != xex->base_address() ||
                   image_info->image_size != xex->image_size()) {
          REXSYS_ERROR(
              "Recompiled module '{}' layout does not match loaded XEX "
              "(DLL image={:08X}-{:08X}, XEX image={:08X}-{:08X})",
              recomp->pe_name, image_info->image_base,
              image_info->image_base + image_info->image_size, xex->base_address(),
              xex->base_address() + xex->image_size());
        } else if (!function_dispatcher_->InitializeFunctionTable(
                       image_info->code_base, image_info->code_size, image_info->image_base,
                       image_info->image_size, /*is_entrypoint=*/false,
                       image_info->function_table_base)) {
          REXSYS_ERROR("InitializeFunctionTable failed for module '{}'", recomp->pe_name);
        } else {
          function_dispatcher_->RegisterModule(lib_key, image_info->code_base, register_func);
          auto global_lock = global_critical_region_.Acquire();
          auto lib_it = module_libraries_.find(lib_key);
          assert_true(lib_it != module_libraries_.end());
          lib_it->second = std::move(library_local);
          wired_recomp = true;
        }
      }
    }

    if (!wired_recomp) {
      auto global_lock = global_critical_region_.Acquire();
      module_libraries_.erase(lib_key);
      object_table()->ReleaseHandle(module->handle());
      return nullptr;
    }
  }

  {
    auto global_lock = global_critical_region_.Acquire();
    user_modules_.push_back(module);
  }

  if (module->is_dll_module() && module->entry_point() && call_entry) {
    if (!XThread::IsInThread()) {
      REXSYS_WARN("DllMain(DLL_PROCESS_ATTACH) skipped for '{}': not on a guest thread",
                  module->name());
    } else {
      auto* thread = XThread::GetCurrentThread();
      uint64_t args[] = {module->hmodule_ptr(), 1 /* DLL_PROCESS_ATTACH */, 0};
      uint64_t dllmain_ret =
          function_dispatcher_->Execute(thread->thread_state(), module->entry_point(), args, 3);
      if (static_cast<uint32_t>(dllmain_ret) == 0) {
        REXSYS_ERROR("DllMain(DLL_PROCESS_ATTACH) returned FALSE for '{}'; rolling back load",
                     module->name());
        // call_entry=false: the guest already declined ATTACH, so don't run DETACH.
        UnloadUserModule(module, /*call_entry=*/false);
        return nullptr;
      }
    }
  }

  return module;
}

void KernelState::UnloadUserModule(const object_ref<UserModule>& module, bool call_entry) {
  // Run guest DllMain DETACH outside the global lock to avoid deadlock with
  // subsystem mutexes acquired from inside the guest callback.
  if (module->is_dll_module() && module->entry_point() && call_entry) {
    if (!XThread::IsInThread()) {
      REXSYS_WARN("DllMain(DLL_PROCESS_DETACH) skipped for '{}': not on a guest thread",
                  module->name());
    } else {
      auto* thread = XThread::GetCurrentThread();
      uint64_t args[] = {module->hmodule_ptr(), 0 /* DLL_PROCESS_DETACH */, 0};
      function_dispatcher_->Execute(thread->thread_state(), module->entry_point(), args, 3);
    }
  }

  bool found_module = false;
  {
    auto global_lock = global_critical_region_.Acquire();

    auto recomp = FindRecompiledModule(module->path());
    if (recomp) {
      const std::string& key = recomp->guest_path;
      auto cleared_range = function_dispatcher_->UnregisterModule(key);
      if (cleared_range) {
        for (auto& km : kernel_modules_) {
          km->InvalidateThunkCacheInRange(cleared_range->first, cleared_range->second);
        }
      }

      if (!recomp->shared_lib_name.empty()) {
        auto lib_it = module_libraries_.find(key);
        if (lib_it != module_libraries_.end()) {
          deferred_unload_libraries_.push_back(std::move(lib_it->second));
          module_libraries_.erase(lib_it);
        }
      }
    }

    auto iter = std::find_if(user_modules_.begin(), user_modules_.end(),
                             [&module](const auto& e) { return e->path() == module->path(); });
    if (iter != user_modules_.end()) {
      user_modules_.erase(iter);
      found_module = true;
    }

    if (found_module) {
      object_table()->ReleaseHandle(module->handle());
    }
  }

  if (!found_module) {
    REXSYS_ERROR("UnloadUserModule: module '{}' not found in user_modules_", module->path());
  }
}

void KernelState::RegisterRecompiledModule(const char* pe_name, const char* guest_path,
                                           const char* shared_lib_name) {
  auto global_lock = global_critical_region_.Acquire();
  RecompiledModuleInfo info;
  info.pe_name = pe_name ? pe_name : "";
  info.guest_path = guest_path ? NormalizeGuestPath(guest_path) : "";
  info.shared_lib_name = shared_lib_name ? shared_lib_name : "";

  for (const auto& existing : recompiled_modules_) {
    if (existing.guest_path == info.guest_path) {
      REXSYS_ERROR(
          "RegisterRecompiledModule: duplicate guest_path '{}' (existing pe='{}', new pe='{}')",
          info.guest_path, existing.pe_name, info.pe_name);
      return;
    }
  }

  REXSYS_DEBUG("Registered recompiled module: pe='{}' guest='{}' lib='{}'", info.pe_name,
               info.guest_path, info.shared_lib_name);
  recompiled_modules_.push_back(std::move(info));
}

std::optional<KernelState::RecompiledModuleInfo> KernelState::FindRecompiledModule(
    std::string_view guest_path) {
  auto global_lock = global_critical_region_.Acquire();
  auto normalized = NormalizeGuestPath(guest_path);
  for (const auto& info : recompiled_modules_) {
    if (info.guest_path == normalized)
      return info;
  }
  // ds3-nx (2026-10-24, sdk-patches/0015; port 57): a title may remap game: to a device of its own (a title update
  // folder, a disc), so the path the loader builds ("device/<name>/<file>") is not the one the manifest gave. Fall back
  // to the file name when exactly one module has it.
  auto file_name = [](std::string_view path) {
    auto slash = path.find_last_of('/');
    return slash == std::string_view::npos ? path : path.substr(slash + 1);
  };
  const KernelState::RecompiledModuleInfo* match = nullptr;
  for (const auto& info : recompiled_modules_) {
    if (file_name(info.guest_path) != file_name(normalized))
      continue;
    if (match)
      return std::nullopt;
    match = &info;
  }
  if (match)
    return *match;
  return std::nullopt;
}

void KernelState::SignalAllWaitableObjects() {
  auto global_lock = global_critical_region_.Acquire();
  auto objects = object_table_.GetAllObjects();
  for (auto& obj : objects) {
    switch (obj->type()) {
      case XObject::Type::Event: {
        auto* event = static_cast<XEvent*>(obj.get());
        event->Set(0, false);
        break;
      }
      case XObject::Type::Mutant: {
        // ReleaseMutant reads the current thread; skip on non-kernel threads
        // (host UI shutdown), where GetCurrentThread asserts.
        if (XThread::IsInThread()) {
          static_cast<XMutant*>(obj.get())->ReleaseMutant(0, false, false);
        }
        break;
      }
      case XObject::Type::Semaphore: {
        auto* sem = static_cast<XSemaphore*>(obj.get());
        (void)sem->ReleaseSemaphore(sem->maximum_count(), nullptr);
        break;
      }
      case XObject::Type::Timer: {
        auto* timer = static_cast<XTimer*>(obj.get());
        timer->Cancel();
        break;
      }
      default:
        break;
    }
  }
}

void KernelState::WaitForThreadsToExit(const std::vector<object_ref<XThread>>& threads,
                                       uint32_t timeout_ms) {
  using clock = std::chrono::steady_clock;
  auto deadline = clock::now() + std::chrono::milliseconds(timeout_ms);

  for (;;) {
    bool all_exited = true;
    for (auto& thread : threads) {
      if (thread->is_running()) {
        all_exited = false;
        break;
      }
    }
    if (all_exited || clock::now() >= deadline) {
      return;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}

void KernelState::TerminateTitle() {
  REXSYS_DEBUG("KernelState::TerminateTitle");

  constexpr uint32_t kCooperativeExitTimeoutMs = 200;

  // Guest threads poll this flag in the kernel wait primitives
  // (XThread::CheckTitleTermination) and self-exit.
  terminating_title_.store(true, std::memory_order_release);
  rex::kernel::SetWaitGate(rex::kernel::kWaitGateTerminate, true);  // game-code batch 4, idea 256

  // Retained so a thread that wakes and exits below can't be freed mid-drain.
  std::vector<object_ref<XThread>> target_threads;
  {
    auto global_lock = global_critical_region_.Acquire();
    for (auto& [id, thread] : threads_by_id_) {
      if (!XThread::IsInThread(thread) && thread->is_guest_thread() && thread->is_running()) {
        target_threads.push_back(retain_object(thread));
      }
    }
  }

  // Wake blocked waiters: signal objects (non-alertable waiters) and a bare user
  // callback per target (alertable waits/delays).
  SignalAllWaitableObjects();
  for (auto& thread : target_threads) {
    thread->thread()->QueueUserCallback([] {});
  }

  WaitForThreadsToExit(target_threads, kCooperativeExitTimeoutMs);

  // Stragglers are deliberately left running, never force-killed: TerminateThread
  // orphans whatever host lock the thread holds (CRT heap, mutexes) and deadlocks
  // teardown. Window close hard-exits and lets the OS reap them.

  // Drop guest threads from the map.
  {
    auto global_lock = global_critical_region_.Acquire();
    for (auto it = threads_by_id_.begin(); it != threads_by_id_.end();) {
      if (!XThread::IsInThread(it->second) && it->second->is_guest_thread()) {
        it = threads_by_id_.erase(it);
      } else {
        ++it;
      }
    }
  }

  // Drop refs before the self-terminate below (which does not return) so they
  // aren't leaked; reset the flag for relaunch.
  target_threads.clear();
  terminating_title_.store(false, std::memory_order_release);
  rex::kernel::SetWaitGate(rex::kernel::kWaitGateTerminate, false);  // game-code batch 4, idea 256

  // Self-terminate if called from a guest thread (e.g. XamLoaderTerminateTitle).
  if (XThread::IsInThread()) {
    {
      auto global_lock = global_critical_region_.Acquire();
      threads_by_id_.erase(XThread::GetCurrentThread()->thread_id());
    }
    XThread::GetCurrentThread()->Terminate(0);
  }
}

void KernelState::RegisterThread(XThread* thread) {
  auto global_lock = global_critical_region_.Acquire();
  threads_by_id_[thread->thread_id()] = thread;

  // Thread count is now managed via thread-process linking in
  // XThread::InitializeGuestObject and XThread::Exit.
}

void KernelState::UnregisterThread(XThread* thread) {
  auto global_lock = global_critical_region_.Acquire();
  auto it = threads_by_id_.find(thread->thread_id());
  if (it != threads_by_id_.end()) {
    threads_by_id_.erase(it);
  }
}

void KernelState::OnThreadExecute(XThread* thread) {
  auto global_lock = global_critical_region_.Acquire();

  // Must be called on executing thread.
  assert_true(XThread::GetCurrentThread() == thread);

  // TODO(tomc): Do we need this?
  //             Xenia would iterate user_modules_ and call function_dispatcher->Execute for
  //             each Note that this would require reimplementation of guest thread management
  (void)thread;
}

void KernelState::OnThreadExit(XThread* thread) {
  auto global_lock = global_critical_region_.Acquire();

  // Must be called on executing thread.
  assert_true(XThread::GetCurrentThread() == thread);

  // TODO(tomc): Do we need this? Same idea as OnThreadExecute
  (void)thread;
}

object_ref<XThread> KernelState::GetThreadByID(uint32_t thread_id) {
  auto global_lock = global_critical_region_.Acquire();
  XThread* thread = nullptr;
  auto it = threads_by_id_.find(thread_id);
  if (it != threads_by_id_.end()) {
    thread = it->second;
  }
  return retain_object(thread);
}

void KernelState::RegisterNotifyListener(XNotifyListener* listener) {
  auto global_lock = global_critical_region_.Acquire();
  notify_listeners_.push_back(retain_object(listener));

  // Games seem to expect a few notifications on startup, only for the first
  // listener.
  // https://cs.rin.ru/forum/viewtopic.php?f=38&t=60668&hilit=resident+evil+5&start=375
  // blur-nx (2026-11-11): "the first" is a race when a game makes its system listeners on several threads. Blur makes
  // two (mask 0x83 on one thread, at 5.6 s; mask 0x05 on another, at 12.4 s, in a PC run): the first gets the set and
  // the game goes on to its save; under load (the PC busy, the guard's slow verify runs) the second thread can come
  // first, the 0x83 listener never hears XN_SYS_SIGNINCHANGED and the boot's loading screen waits forever (4 of 8
  // guard runs on 2026-11-11, before any XMA kick or save access). notify_startup_listeners: "first" as before, "all"
  // (every listener of the system area gets the set once, when it is made), "second" (a test: only the second, which
  // reproduces the bad order on demand).
  if (!(listener->mask() & 0x00000001)) return;
  static const std::string mode = REXCVAR_GET(notify_startup_listeners);
  static uint32_t system_listeners = 0;  // counted under the global lock
  ++system_listeners;
  const bool give = mode == "all" ? true : mode == "second" ? system_listeners == 2 : !has_notified_startup_;
  REXSYS_INFO("notification listener of the system area #{} (mask {:#x}): {} (notify_startup_listeners {})",
              system_listeners, listener->mask(), give ? "given the startup notifications" : "no startup notifications",
              mode);
  if (give) {
    has_notified_startup_ = true;
    // XN_SYS_UI (on, off)
    listener->EnqueueNotification(0x00000009, 1);
    listener->EnqueueNotification(0x00000009, 0);
    // XN_SYS_SIGNINCHANGED x2
    listener->EnqueueNotification(0x0000000A, 1);
    listener->EnqueueNotification(0x0000000A, 1);
    // XN_SYS_INPUTDEVICESCHANGED x2
    listener->EnqueueNotification(0x00000012, 0);
    listener->EnqueueNotification(0x00000012, 0);
    // XN_SYS_INPUTDEVICECONFIGCHANGED x2
    listener->EnqueueNotification(0x00000013, 0);
    listener->EnqueueNotification(0x00000013, 0);
  }
}

void KernelState::UnregisterNotifyListener(XNotifyListener* listener) {
  auto global_lock = global_critical_region_.Acquire();
  for (auto it = notify_listeners_.begin(); it != notify_listeners_.end(); ++it) {
    if ((*it).get() == listener) {
      notify_listeners_.erase(it);
      break;
    }
  }
}

void KernelState::BroadcastNotification(XNotificationID id, uint32_t data) {
  std::vector<object_ref<XNotifyListener>> snapshot;
  {
    auto global_lock = global_critical_region_.Acquire();
    REXSYS_DEBUG("BroadcastNotification(id={:#x}, data={}) to {} listeners",
                 static_cast<uint32_t>(id), data, notify_listeners_.size());
    snapshot = notify_listeners_;
  }
  for (const auto& notify_listener : snapshot) {
    notify_listener->EnqueueNotification(id, data);
  }
}

void KernelState::CompleteOverlapped(uint32_t overlapped_ptr, X_RESULT result) {
  CompleteOverlappedEx(overlapped_ptr, result, result, 0);
}

void KernelState::CompleteOverlappedEx(uint32_t overlapped_ptr, X_RESULT result,
                                       uint32_t extended_error, uint32_t length) {
  auto ptr = memory()->TranslateVirtual(overlapped_ptr);
  static std::atomic<int8_t> result_last_slot{0};  // port 1178
  const bool result_last =
      ::rex::LatchedFlag(result_last_slot, [] { return bool(REXCVAR_GET(deadpool_overlapped_result_last)); });
  if (result_last) {
    XOverlappedSetExtendedError(ptr, extended_error);
    XOverlappedSetLength(ptr, length);
    std::atomic_thread_fence(std::memory_order_release);
    XOverlappedSetResult(ptr, result);
  } else {
    XOverlappedSetResult(ptr, result);
    XOverlappedSetExtendedError(ptr, extended_error);
    XOverlappedSetLength(ptr, length);
  }
  X_HANDLE event_handle = XOverlappedGetEvent(ptr);
  if (event_handle) {
    auto ev = object_table()->LookupObject<XEvent>(event_handle);
    assert_not_null(ev);
    if (ev) {
      ev->Set(0, false);
    }
  }
  if (XOverlappedGetCompletionRoutine(ptr)) {
    X_HANDLE thread_handle = XOverlappedGetContext(ptr);
    auto thread = object_table()->LookupObject<XThread>(thread_handle);
    if (thread) {
      // Queue APC on the thread that requested the overlapped operation.
      uint32_t routine = XOverlappedGetCompletionRoutine(ptr);
      thread->EnqueueApc(routine, result, length, overlapped_ptr);
    }
  }
}

void KernelState::CompleteOverlappedImmediate(uint32_t overlapped_ptr, X_RESULT result) {
  // TODO(gibbed): there are games that check 'length' of overlapped as
  // an indication of success. WTF?
  // Setting length to -1 when not success seems to be helping.
  uint32_t length = !result ? 0 : 0xFFFFFFFF;
  CompleteOverlappedImmediateEx(overlapped_ptr, result, result, length);
}

void KernelState::CompleteOverlappedImmediateEx(uint32_t overlapped_ptr, X_RESULT result,
                                                uint32_t extended_error, uint32_t length) {
  auto ptr = memory()->TranslateVirtual(overlapped_ptr);
  XOverlappedSetContext(ptr, XThread::GetCurrentThreadHandle());
  CompleteOverlappedEx(overlapped_ptr, result, extended_error, length);
}

void KernelState::CompleteOverlappedDeferred(std::function<void()> completion_callback,
                                             uint32_t overlapped_ptr, X_RESULT result,
                                             std::function<void()> pre_callback,
                                             std::function<void()> post_callback) {
  CompleteOverlappedDeferredEx(std::move(completion_callback), overlapped_ptr, result, result, 0,
                               pre_callback, post_callback);
}

void KernelState::CompleteOverlappedDeferredEx(std::function<void()> completion_callback,
                                               uint32_t overlapped_ptr, X_RESULT result,
                                               uint32_t extended_error, uint32_t length,
                                               std::function<void()> pre_callback,
                                               std::function<void()> post_callback) {
  CompleteOverlappedDeferredEx(
      [completion_callback, result, extended_error, length](uint32_t& cb_extended_error,
                                                            uint32_t& cb_length) -> X_RESULT {
        completion_callback();
        cb_extended_error = extended_error;
        cb_length = length;
        return result;
      },
      overlapped_ptr, pre_callback, post_callback);
}

void KernelState::CompleteOverlappedDeferred(std::function<X_RESULT()> completion_callback,
                                             uint32_t overlapped_ptr,
                                             std::function<void()> pre_callback,
                                             std::function<void()> post_callback) {
  CompleteOverlappedDeferredEx(
      [completion_callback](uint32_t& extended_error, uint32_t& length) -> X_RESULT {
        auto result = completion_callback();
        extended_error = static_cast<uint32_t>(result);
        length = 0;
        return result;
      },
      overlapped_ptr, pre_callback, post_callback);
}

void KernelState::CompleteOverlappedDeferredEx(
    std::function<X_RESULT(uint32_t&, uint32_t&)> completion_callback, uint32_t overlapped_ptr,
    std::function<void()> pre_callback, std::function<void()> post_callback) {
  REXSYS_DEBUG("CompleteOverlappedDeferredEx: queuing for overlapped {:08X}", overlapped_ptr);
  auto ptr = memory()->TranslateVirtual(overlapped_ptr);
  XOverlappedSetResult(ptr, X_ERROR_IO_PENDING);
  XOverlappedSetContext(ptr, XThread::GetCurrentThreadHandle());
  // Port 143 (tw2de_nx, kernel_overlapped_reset_event): the event reset as the operation starts. FINAL FANTASY XIII's
  // save list (XamEnumerate an item at a time, then XGetOverlappedResult with wait) read 997 as the end of the list
  // when a signal from the item before was still set; the 100 ms delay hid it (every caller waited, and so consumed
  // the event).
  static std::atomic<int8_t> reset_event_slot{0};  // port 1178
  const bool reset_event =
      ::rex::LatchedFlag(reset_event_slot, [] { return bool(REXCVAR_GET(kernel_overlapped_reset_event)); });
  if (reset_event) {
    if (X_HANDLE event_handle = XOverlappedGetEvent(ptr)) {
      if (auto ev = object_table()->LookupObject<XEvent>(event_handle)) {
        ev->Reset();
      }
    }
  }
  auto global_lock = global_critical_region_.Acquire();
  dispatch_queue_.push_back(
      [this, completion_callback, overlapped_ptr, pre_callback, post_callback]() {
        REXSYS_DEBUG("Deferred overlapped {:08X}: running pre_callback", overlapped_ptr);
        if (pre_callback) {
          pre_callback();
        }
        // Port 143: kernel_deferred_overlapped_delay_ms (100, Xenia's, by default).
        static std::atomic<int64_t> delay_ms_slot{std::numeric_limits<int64_t>::min()};  // port 1178
        const int32_t delay_ms =
            ::rex::LatchedInt(delay_ms_slot, [] { return REXCVAR_GET(kernel_deferred_overlapped_delay_ms); });
        if (delay_ms > 0) {
          REXSYS_DEBUG("Deferred overlapped {:08X}: sleeping {}ms", overlapped_ptr, delay_ms);
          rex::thread::Sleep(std::chrono::milliseconds(delay_ms));
        }
        uint32_t extended_error, length;
        REXSYS_DEBUG("Deferred overlapped {:08X}: running completion", overlapped_ptr);
        auto result = completion_callback(extended_error, length);
        REXSYS_DEBUG("Deferred overlapped {:08X}: completing with result {:08X}", overlapped_ptr,
                     result);
        CompleteOverlappedEx(overlapped_ptr, result, extended_error, length);
        if (post_callback) {
          REXSYS_DEBUG("Deferred overlapped {:08X}: running post_callback", overlapped_ptr);
          post_callback();
        }
      });
  dispatch_cond_.notify_all();
}

DPCImpersonationScope KernelState::BeginDPCImpersonation() {
  auto* thread = XThread::GetCurrentThread();
  auto* ctx = thread->thread_state()->context();
  auto pcr = memory_->TranslateVirtual<X_KPCR*>(static_cast<uint32_t>(ctx->r13.u64));
  DPCImpersonationScope scope;
  scope.previous_irql_ = pcr->current_irql;
  pcr->current_irql = IRQL_DISPATCH;
  pcr->prcb_data.dpc_active = 1;
  return scope;
}

void KernelState::EndDPCImpersonation(const DPCImpersonationScope& scope) {
  auto* thread = XThread::GetCurrentThread();
  auto* ctx = thread->thread_state()->context();
  auto pcr = memory_->TranslateVirtual<X_KPCR*>(static_cast<uint32_t>(ctx->r13.u64));
  pcr->prcb_data.dpc_active = 0;
  pcr->current_irql = scope.previous_irql_;
}

bool KernelState::Save(stream::ByteStream* stream) {
  REXSYS_DEBUG("Serializing the kernel...");
  stream->Write(kKernelSaveSignature);

  // Save the object table
  object_table_.Save(stream);

  // Legacy save-state field (global TLS bitmap) no longer used.
  stream->Write(uint32_t(0));

  // We save XThreads absolutely first, as they will execute code upon save
  // (which could modify the kernel state)
  auto threads = object_table_.GetObjectsByType<XThread>();
  uint32_t* num_threads_ptr = reinterpret_cast<uint32_t*>(stream->data() + stream->offset());
  stream->Write(static_cast<uint32_t>(threads.size()));

  size_t num_threads = threads.size();
  REXSYS_DEBUG("Serializing {} threads...", threads.size());
  for (auto thread : threads) {
    if (!thread->is_guest_thread()) {
      // Don't save host threads. They can be reconstructed on startup.
      num_threads--;
      continue;
    }

    if (!thread->Save(stream)) {
      REXSYS_DEBUG("Failed to save thread \"{}\"", thread->name());
      num_threads--;
    }
  }

  *num_threads_ptr = static_cast<uint32_t>(num_threads);

  // Save all other objects
  auto objects = object_table_.GetAllObjects();
  uint32_t* num_objects_ptr = reinterpret_cast<uint32_t*>(stream->data() + stream->offset());
  stream->Write(static_cast<uint32_t>(objects.size()));

  size_t num_objects = objects.size();
  REXSYS_DEBUG("Serializing {} objects...", num_objects);
  for (auto object : objects) {
    auto prev_offset = stream->offset();

    if (object->is_host_object() || object->type() == XObject::Type::Thread) {
      // Don't save host objects or save XThreads again
      num_objects--;
      continue;
    }

    stream->Write<uint32_t>(static_cast<uint32_t>(object->type()));
    if (!object->Save(stream)) {
      REXSYS_DEBUG("Did not save object of type {}", object->type());
      assert_always();

      // Revert backwards and overwrite if a save failed.
      stream->set_offset(prev_offset);
      num_objects--;
    }
  }

  *num_objects_ptr = static_cast<uint32_t>(num_objects);
  return true;
}

bool KernelState::Restore(stream::ByteStream* stream) {
  // Check the magic value.
  if (stream->Read<uint32_t>() != kKernelSaveSignature) {
    return false;
  }

  // Restore the object table
  object_table_.Restore(stream);

  // Global TLS bitmap field is kept for old save-state compatibility.
  auto num_bitmap_entries = stream->Read<uint32_t>();
  for (uint32_t i = 0; i < num_bitmap_entries; i++) {
    stream->Read<uint64_t>();
  }

  uint32_t num_threads = stream->Read<uint32_t>();
  REXSYS_DEBUG("Loading {} threads...", num_threads);
  for (uint32_t i = 0; i < num_threads; i++) {
    auto thread = XObject::Restore(this, XObject::Type::Thread, stream);
    if (!thread) {
      // Can't continue the restore or we risk misalignment.
      assert_always();
      return false;
    }
  }

  uint32_t num_objects = stream->Read<uint32_t>();
  REXSYS_DEBUG("Loading {} objects...", num_objects);
  for (uint32_t i = 0; i < num_objects; i++) {
    uint32_t type = stream->Read<uint32_t>();

    auto obj = XObject::Restore(this, XObject::Type(type), stream);
    if (!obj) {
      // Can't continue the restore or we risk misalignment.
      assert_always();
      return false;
    }
  }

  return true;
}

FiberInfo* KernelState::LookupFiber(uint32_t guest_addr) {
  auto lock = global_critical_region_.Acquire();
  auto it = fiber_map_.find(guest_addr);
  return it != fiber_map_.end() ? &it->second : nullptr;
}

void KernelState::RegisterFiber(uint32_t guest_addr, const FiberInfo& info) {
  auto lock = global_critical_region_.Acquire();
  fiber_map_[guest_addr] = info;
}

void KernelState::UnregisterFiber(uint32_t guest_addr) {
  auto lock = global_critical_region_.Acquire();
  fiber_map_.erase(guest_addr);
}

const char* KernelState::GetOrCreateFiberName(uint32_t guest_addr, const char* thread_name) {
  std::lock_guard lock(fiber_name_pool_mutex_);
  auto it = fiber_name_pool_.find(guest_addr);
  if (it != fiber_name_pool_.end()) {
    return it->second.get();
  }
  auto name = fmt::format("Fiber {:08X} ({})", guest_addr, thread_name);
  auto buf = std::make_unique<char[]>(name.size() + 1);
  std::memcpy(buf.get(), name.c_str(), name.size() + 1);
  const char* ptr = buf.get();
  fiber_name_pool_.emplace(guest_addr, std::move(buf));
  return ptr;
}

}  // namespace rex::system
