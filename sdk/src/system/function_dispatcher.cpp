/**
 * @file        system/function_dispatcher.cpp
 * @brief       Guest function dispatch coordinator for recompiled code
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 *
 * @remarks     Derived from Xenia's runtime::Processor (Ben Vanik, 2020).
 *              Stripped of emulation-era dead code and renamed to reflect its
 *              role as a function dispatch table rather than a CPU emulator.
 */

#include <rex/assert.h>
#include <rex/cvar.h>
#include <rex/dbg.h>
#include <rex/logging.h>
#include <rex/perf/counter.h>
#include <rex/memory.h>
#include <rex/ppc/context.h>
#include <rex/runtime.h>
#include <rex/system/bad_call_sites.h>  // port 2049 (tested)
#include <rex/system/function_dispatcher.h>
#include <rex/system/guest_back_chain.h>  // port 1303 (tested)
#include <rex/system/guest_thunk.h>  // port 1005 (tested)
#include <rex/system/thread_state.h>

#include <array>
#include <atomic>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace rex::runtime {

namespace {

FunctionDispatcher* GetBoundFunctionDispatcher() {
  Runtime* runtime = Runtime::instance();
  return runtime ? runtime->function_dispatcher() : nullptr;
}

}  // namespace

// S4ep2-XBLA-nx (github.com/FurryLilManChild/S4ep2-XBLA-nx, GPL-3.0, 0.5.0; its c81b202b and 25c48cea): "Mark's first
// boot stopped right after the device was created on a call to 0x80C10054 (an instruction word, not a function) with
// no sign of the caller." The registers the context holds at the bad call go to the log before the stop; that line
// placed the caller (a device setter table filled from the other episode's address). Log only: the stop is the same.
// The generated code keeps some registers in locals, so a few can be stale. (Its stack walk read past the stack's top and
// was left out; port 1303 below has one that stays inside the thread's stack.)
REXCVAR_DEFINE_BOOL(s4ep2_bad_call_registers, true, "Kernel",
                    "A call to an invalid or unregistered guest function logs the target, lr, ctr and r1, r3-r5, r9-r12, "
                    "r30, r31 as the context holds them before the stop (S4ep2-XBLA-nx). false: the stop alone, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// Port 2049 (brazuca-nx, xsaja, 2026-12-28; its console run 30): a game that calls a method of a null object at one place, once in a long
// while (a race the 360 never showed: its caller tests the same pointer, it does not). For a port that has found the place: the call does nothing
// and the game goes on. A stopgap; a hook that tests the pointer as the game's own code does is better.
REXCVAR_DEFINE_STRING(bad_call_skip_sites, "", "Kernel",
                      "Return addresses (hex, commas between) of calls that are passed over when their target is null (below 0x10000), as if the function "
                      "called had returned at once; the first eight and then each thousandth are logged. Empty: every bad call stops the game")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

static void InvalidFunctionTrap(PPCContext& ctx, uint8_t* base) {
  static const std::vector<uint32_t> skipped_sites = rex::system::BadCallSites(REXCVAR_GET(bad_call_skip_sites));
  if (rex::system::SkipBadCall(skipped_sites, ctx.last_indirect_target, uint32_t(ctx.lr))) {
    static std::atomic<uint32_t> skipped{0};
    if (const uint32_t n = skipped.fetch_add(1, std::memory_order_relaxed) + 1; n <= 8 || n % 1000 == 0)
      REXLOG_WARN("[bad call] passed over, the {}. time: target {:08X} lr {:08X} r3 {:08X} r30 {:08X} r31 {:08X} (bad_call_skip_sites)", n,
                  ctx.last_indirect_target, uint32_t(ctx.lr), ctx.r3.u32, ctx.r30.u32, ctx.r31.u32);
    return;
  }
  static const bool registers = REXCVAR_GET(s4ep2_bad_call_registers);
  if (registers && base) {
    REXLOG_ERROR("[bad call] target {:08X} lr {:08X} ctr {:08X} r1 {:08X} r3 {:08X} r4 {:08X} r5 {:08X} r9 {:08X} "
                 "r10 {:08X} r11 {:08X} r12 {:08X} r30 {:08X} r31 {:08X}",
                 ctx.last_indirect_target, uint32_t(ctx.lr), ctx.ctr.u32, ctx.r1.u32, ctx.r3.u32, ctx.r4.u32,
                 ctx.r5.u32, ctx.r9.u32, ctx.r10.u32, ctx.r11.u32, ctx.r12.u32, ctx.r30.u32, ctx.r31.u32);
    // Port 1303 (PES18-NX, JohnJames29, 2026-12-27): the callers, by the stack's back chain (guest_back_chain.h). The
    // KPCR's words are the thread's stack; without them, or with r1 elsewhere, nothing is read. A build whose frames keep
    // no back chain (REX_BACK_CHAIN_ELIDE) shows none.
    if (const uint32_t pcr = ctx.r13.u32) {
      const auto read = [base](uint32_t address) {
        return uint32_t(rex::memory::load_and_swap<uint32_t>(rex::memory::GuestPtr<const uint8_t*>(base, address)));
      };
      const uint32_t top = read(pcr + 0x70), end = read(pcr + 0x74);
      uint32_t callers[16];
      const size_t count = rex::system::WalkGuestBackChain(ctx.r1.u32, end, top, read, callers, 16);
      std::string line;
      for (size_t i = 0; i < count; ++i) line += fmt::format(" {:08X}", callers[i]);
      REXLOG_ERROR("[bad call] stack {:08X}-{:08X}, the callers' return addresses by its back chain:{}", end, top,
                   count ? line : std::string(" none"));
    }
  }
  REX_FATAL("Call to invalid or unregistered function at guest address 0x{:08X}",
            ctx.last_indirect_target);
}

// Port 1005 (Transformers3DOTM-NX, mzy1996, 2026-12-26): see rex/system/guest_thunk.h.
REXCVAR_DEFINE_BOOL(guest_thunk_fallback, true, "Kernel",
                    "Transformers3DOTM-NX: a call to an address the code generator has no function for, where the game's code "
                    "holds a short thunk (at most 12 instructions that load, add, move and end in blr, b or bctr), does what "
                    "the thunk does; each such address is logged once ([guest thunk]): give it to the generator, it is slower "
                    "this way. false: the stop with \"invalid or unregistered function\", as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace {

// Each thunk found gets one of these host functions, which knows its number: a caller need not say which address it calls
// (ctx.last_indirect_target is set by the generated code only), and an entry is never changed once it is given out.
constexpr size_t kMostGuestThunks = 256;
struct GuestThunkEntry {
  uint32_t address = 0;
  rex::system::GuestThunk thunk;
};
std::array<GuestThunkEntry, kMostGuestThunks> g_guest_thunks;
size_t g_guest_thunk_count = 0;                                // under g_guest_thunk_mutex
std::unordered_map<uint32_t, uint32_t> g_guest_thunk_at;       // address -> entry, the same
std::mutex g_guest_thunk_mutex;

uint64_t& GuestThunkRegister(PPCContext& ctx, uint32_t i) {
  switch (i) {
    case 0: return ctx.r0.u64;
    case 3: return ctx.r3.u64;
    case 4: return ctx.r4.u64;
    case 5: return ctx.r5.u64;
    case 6: return ctx.r6.u64;
    case 7: return ctx.r7.u64;
    case 8: return ctx.r8.u64;
    case 9: return ctx.r9.u64;
    case 10: return ctx.r10.u64;
    case 11: return ctx.r11.u64;
    case 12: return ctx.r12.u64;
    default: return ctx.ctr.u64;  // 32 (the decoder names no other)
  }
}

// Port 1480 (host code round, 2026-12-27): the interpreter once, not in each of the 256 functions (they were 251 KB of the
// program, 1,004 bytes each: now two instructions that name the entry). The same steps in the same order.
[[gnu::noinline]] void RunGuestThunkEntry(PPCContext& ctx, uint8_t* base, size_t entry) {
  uint32_t next = 0;
  if (!rex::system::RunGuestThunk(
          g_guest_thunks[entry].thunk, [&](uint32_t i) -> uint64_t& { return GuestThunkRegister(ctx, i); },
          [&](uint32_t address) {
            return uint32_t(rex::memory::load_and_swap<uint32_t>(rex::memory::GuestPtr<const uint8_t*>(base, address)));
          },
          &next))
    return;
  ctx.last_indirect_target = next;
  rex::ppc::CallGuest(ResolveIndirectFunction(next), ctx, base);
}
template <size_t kEntry>
void GuestThunkFunction(PPCContext& ctx, uint8_t* base) {
  RunGuestThunkEntry(ctx, base, kEntry);
}
template <size_t... kEntries>
constexpr std::array<PPCFunc*, sizeof...(kEntries)> GuestThunkFunctions(std::index_sequence<kEntries...>) {
  return {&GuestThunkFunction<kEntries>...};
}

// The function for the thunk at guest_address, or null.
[[gnu::noinline]] PPCFunc* GuestThunkAt(FunctionDispatcher* dispatcher, uint32_t guest_address) {
  static const bool on = REXCVAR_GET(guest_thunk_fallback);
  static constexpr auto kFunctions = GuestThunkFunctions(std::make_index_sequence<kMostGuestThunks>{});
  uint32_t code_begin = 0, code_end = 0;
  if (!on || !dispatcher->memory() || !dispatcher->CodeRangeOf(guest_address, &code_begin, &code_end)) return nullptr;
  auto read = [&](uint32_t address) {
    return uint32_t(rex::memory::load_and_swap<uint32_t>(dispatcher->memory()->TranslateVirtual(address)));
  };
  std::lock_guard<std::mutex> lock(g_guest_thunk_mutex);
  if (auto it = g_guest_thunk_at.find(guest_address); it != g_guest_thunk_at.end()) {
    // The same code still (a module may have been unloaded and another put there)?
    const rex::system::GuestThunk& known = g_guest_thunks[it->second].thunk;
    bool same = code_end - guest_address >= known.count * 4u;
    for (uint32_t i = 0; same && i < known.count; ++i) same = read(guest_address + i * 4) == known.words[i];
    if (same) return kFunctions[it->second];
  }
  rex::system::GuestThunk thunk;
  if (!rex::system::DecodeGuestThunk(guest_address, code_begin, code_end, read, &thunk)) return nullptr;
  if (g_guest_thunk_count == kMostGuestThunks) {
    REXLOG_ERROR("[guest thunk] {:08X}: more than {} thunks without a function", guest_address, kMostGuestThunks);
    return nullptr;
  }
  const uint32_t entry = uint32_t(g_guest_thunk_count++);
  g_guest_thunks[entry] = {guest_address, thunk};
  g_guest_thunk_at[guest_address] = entry;
  REXLOG_WARN("[guest thunk] {:08X} has no function; the {} instructions there are a thunk ({:08X} {:08X}...), run as one: "
              "add the address to the code generator's functions",
              guest_address, thunk.count, thunk.words[0], thunk.count > 1 ? thunk.words[1] : 0u);
  return kFunctions[entry];
}

}  // namespace

PPCFunc* ResolveIndirectFunction(uint32_t guest_address) {
  FunctionDispatcher* dispatcher = GetBoundFunctionDispatcher();
  if (!dispatcher) {
    return &InvalidFunctionTrap;
  }

  if (PPCFunc* func = dispatcher->GetFunction(guest_address)) {
    return func;
  }
  if (PPCFunc* thunk = GuestThunkAt(dispatcher, guest_address)) {  // port 1005: where the game would stop
    return thunk;
  }

  return &InvalidFunctionTrap;
}

FunctionDispatcher::FunctionDispatcher(rex::memory::Memory* memory, ExportResolver* export_resolver)
    : memory_(memory), export_resolver_(export_resolver) {}

FunctionDispatcher::~FunctionDispatcher() = default;

[[gnu::cold, gnu::noinline]] static bool NotInTable(uint32_t address) {
  REXCPU_ERROR("Execute({:08X}): function not in function table", address);
  return false;
}

bool FunctionDispatcher::Execute(ThreadState* thread_state, uint32_t address) {
  SCOPE_profile_cpu_f("cpu");
  PROFILE_FUNCTION_DISPATCHED();

  PPCFunc* fn = GetFunction(address);
  if (!fn) return NotInTable(address);

  auto* ctx = thread_state->context();
  // Rebind the active guest thread for cross-module callbacks.
  auto* previous_thread_state = ThreadState::Exchange(thread_state);

  // Pad out stack a bit, as some games seem to overwrite the caller by about 16 to 32b.
  ctx->r1.u64 -= 64 + 112;

  uint64_t previous_lr = ctx->lr;
  ctx->lr = 0xBCBCBCBC;

  rex::ppc::CallGuest(fn, *ctx, memory_->virtual_membase());

  ctx->lr = previous_lr;
  ctx->r1.u64 += 64 + 112;
  ThreadState::Bind(previous_thread_state);

  return true;
}


uint64_t FunctionDispatcher::Execute(ThreadState* thread_state, uint32_t address, uint64_t args[],
                                     size_t arg_count) {
  SCOPE_profile_cpu_f("cpu");

  auto* ctx = thread_state->context();

  if (arg_count > 0)
    ctx->r3.u64 = args[0];
  if (arg_count > 1)
    ctx->r4.u64 = args[1];
  if (arg_count > 2)
    ctx->r5.u64 = args[2];
  if (arg_count > 3)
    ctx->r6.u64 = args[3];
  if (arg_count > 4)
    ctx->r7.u64 = args[4];
  if (arg_count > 5)
    ctx->r8.u64 = args[5];
  if (arg_count > 6)
    ctx->r9.u64 = args[6];
  if (arg_count > 7)
    ctx->r10.u64 = args[7];

  // FIXME: stack-arg path assumes 32-bit values; 64-bit and float args are wrong.
  if (arg_count > 8) {
    auto stack_arg_base =
        memory_->TranslateVirtual(static_cast<uint32_t>(ctx->r1.u64) + 0x54 - (64 + 112));
    for (size_t i = 8; i < arg_count; i++) {
      memory::store_and_swap<uint32_t>(stack_arg_base + ((i - 8) * 8),
                                       static_cast<uint32_t>(args[i]));
    }
  }

  if (!Execute(thread_state, address)) {
    return 0xDEADBABE;
  }
  return ctx->r3.u64;
}

uint64_t FunctionDispatcher::ExecuteTrap(ThreadState* thread_state, uint32_t address,
                                         uint64_t args[], size_t arg_count) {
  auto* ctx = thread_state->context();
  PPCContext saved = *ctx;

  uint64_t result = Execute(thread_state, address, args, arg_count);

  *ctx = saved;
  ctx->fpscr.restoreGuestBits(saved.fpscr.csr);
  return result;
}

uint64_t FunctionDispatcher::ExecuteInterrupt(ThreadState* thread_state, uint32_t address,
                                              uint64_t args[], size_t arg_count) {
  SCOPE_profile_cpu_f("cpu");
  PROFILE_INTERRUPT_DISPATCHED();

  // Hold the global lock during interrupt dispatch.
  auto global_lock = global_critical_region_.Acquire();

  auto* ctx = thread_state->context();
  assert_true(arg_count <= 5);

  if (arg_count > 0)
    ctx->r3.u64 = args[0];
  if (arg_count > 1)
    ctx->r4.u64 = args[1];
  if (arg_count > 2)
    ctx->r5.u64 = args[2];
  if (arg_count > 3)
    ctx->r6.u64 = args[3];
  if (arg_count > 4)
    ctx->r7.u64 = args[4];

  // TLS ptr must be zero during interrupts. Some games check this and early-exit
  // routines when under interrupts.
  auto pcr_address = memory_->TranslateVirtual(static_cast<uint32_t>(ctx->r13.u64));
  uint32_t old_tls_ptr = memory::load_and_swap<uint32_t>(pcr_address);
  memory::store_and_swap<uint32_t>(pcr_address, 0);

  const bool ran = Execute(thread_state, address);

  // Restore TLS ptr. (Port 1507: when nothing ran too. A callback that is not in the table left the thread's pointer 0 for
  // good, and the next guest code that used its thread's memory read and wrote around address 0.)
  memory::store_and_swap<uint32_t>(pcr_address, old_tls_ptr);

  return ran ? ctx->r3.u64 : 0xDEADBABE;
}

// rexglue function table management

[[gnu::cold]] bool FunctionDispatcher::InitializeFunctionTable(uint32_t code_base, uint32_t code_size,
                                                 uint32_t image_base, uint32_t image_size,
                                                 bool is_entrypoint, uint32_t table_base) {
  std::lock_guard<std::recursive_mutex> lock(dispatch_mutex_);

  if (is_entrypoint && entrypoint_code_base_ != 0) {
    REXLOG_ERROR("InitializeFunctionTable: entrypoint already registered at {:08X}",
                 entrypoint_code_base_);
    return false;
  }

  // street12-nx (2026-11-28): the image and the table as two ranges, the table where the generator put it
  // (table_base) or at the image end; each checked against every registered module's image and table. The table's
  // size is the whole range the generated code checks (game-code idea 56: DispatchCheckSize).
  if (table_base == 0) {
    table_base = image_base + image_size;
  }
  const uint32_t new_image_end = image_base + image_size;
  const uint32_t new_table_end = table_base + DispatchCheckSize(code_size) * 2;  // game-code idea 56
  uint32_t new_code_end = code_base + code_size + kThunkReserveSize;
  auto ranges_overlap = [](uint32_t a0, uint32_t a1, uint32_t b0, uint32_t b1) { return a0 < b1 && b0 < a1; };
  for (const auto& existing : module_tables_) {
    const uint32_t existing_image_end = existing.image_base + existing.image_size;
    const uint32_t existing_table_end =
        existing.table_base + DispatchCheckSize(existing.code_size) * 2;  // game-code idea 56
    const uint32_t existing_code_end = existing.code_base + existing.code_size + kThunkReserveSize;
    if (ranges_overlap(image_base, new_image_end, existing.image_base, existing_image_end) ||
        ranges_overlap(image_base, new_image_end, existing.table_base, existing_table_end) ||
        ranges_overlap(table_base, new_table_end, existing.image_base, existing_image_end) ||
        ranges_overlap(table_base, new_table_end, existing.table_base, existing_table_end)) {
      REXLOG_ERROR("Module image [{:08X}, {:08X}) or table [{:08X}, {:08X}) overlaps existing image [{:08X}, {:08X}) "
                   "or table [{:08X}, {:08X})",
                   image_base, new_image_end, table_base, new_table_end, existing.image_base,
                   existing_image_end, existing.table_base, existing_table_end);
      return false;
    }
    if (code_base < existing_code_end && new_code_end > existing.code_base) {
      REXLOG_ERROR("Module code range [{:08X}, {:08X}) overlaps existing [{:08X}, {:08X})",
                   code_base, new_code_end, existing.code_base, existing_code_end);
      return false;
    }
  }

  if (!memory_->InitializeFunctionTable(code_base, code_size, image_base, image_size, table_base)) {
    REXLOG_ERROR("Failed to initialize guest memory function table");
    return false;
  }

  module_tables_.push_back({
      .code_base = code_base,
      .code_size = code_size,
      .image_base = image_base,
      .image_size = image_size,
      .table_base = table_base,
      .next_thunk_address = code_base + code_size,
      .thunk_limit = code_base + code_size + kThunkReserveSize,
  });

  if (is_entrypoint) {
    entrypoint_code_base_ = code_base;
  }

  REXLOG_INFO("Function table initialized for module: code={:08X}-{:08X}, image={:08X}-{:08X}, table={:08X}",
              code_base, code_base + code_size, image_base, image_base + image_size, table_base);
  return true;
}

FunctionDispatcher::ModuleTableInfo* FunctionDispatcher::FindModuleByAddress(
    uint32_t guest_address) {
  for (auto& mod : module_tables_) {
    if (guest_address >= mod.code_base && guest_address < mod.thunk_limit) {
      return &mod;
    }
  }
  return nullptr;
}

uint32_t FunctionDispatcher::FindCallerModuleBase(uint32_t guest_address) {
  std::lock_guard<std::recursive_mutex> lock(dispatch_mutex_);
  if (auto* mod = FindModuleByAddress(guest_address)) {
    return mod->code_base;
  }
  return 0;
}

bool FunctionDispatcher::CodeRangeOf(uint32_t guest_address, uint32_t* begin, uint32_t* end) {
  std::lock_guard<std::recursive_mutex> lock(dispatch_mutex_);
  const ModuleTableInfo* mod = FindModuleByAddress(guest_address);
  if (!mod || guest_address - mod->code_base >= mod->code_size) return false;
  *begin = mod->code_base;
  *end = mod->code_base + mod->code_size;
  return true;
}

bool FunctionDispatcher::SetFunction(uint32_t guest_address, ::PPCFunc* func) {
  std::lock_guard<std::recursive_mutex> lock(dispatch_mutex_);
  assert_true(!module_tables_.empty());

  if (!FindModuleByAddress(guest_address)) {
    REXLOG_ERROR("SetFunction: address {:08X} outside all registered module ranges", guest_address);
    return false;
  }

  function_table_[guest_address] = func;
  near_.Drop(guest_address);  // port 1484, wherever the map changes

  if (!memory_->SetFunction(guest_address, func)) {
    REXLOG_ERROR("SetFunction: dispatcher / Memory module-table state out of sync at {:08X}",
                 guest_address);
    function_table_.erase(guest_address);
    near_.Drop(guest_address);
    return false;
  }

  if (recording_) {
    recording_addresses_.push_back(guest_address);
  }
  return true;
}

// Port 1484: function_cells.h.
static inline uintptr_t CellAnchor() { return reinterpret_cast<uintptr_t>(&InvalidFunctionTrap); }

::PPCFunc* FunctionDispatcher::GetFunction(uint32_t guest_address) {
  if (const uintptr_t cell = near_.Get(guest_address, CellAnchor())) [[likely]]
    return reinterpret_cast<::PPCFunc*>(cell);
  return FindFunction(guest_address);
}

[[gnu::noinline]] ::PPCFunc* FunctionDispatcher::FindFunction(uint32_t guest_address) {
  std::lock_guard<std::recursive_mutex> lock(dispatch_mutex_);
  auto it = function_table_.find(guest_address);
  if (it == function_table_.end() || !it->second) return nullptr;
  near_.Put(guest_address, reinterpret_cast<uintptr_t>(it->second), CellAnchor());
  return it->second;
}

size_t FunctionDispatcher::RewriteFunctionTable() {
  std::lock_guard<std::recursive_mutex> lock(dispatch_mutex_);
  size_t differed = 0;
  for (const auto& [address, func] : function_table_) {
    if (memory_->TableFunction(address) != func) {
      ++differed;
      memory_->SetFunction(address, func);
    }
  }
  return differed;
}

[[gnu::cold]] uint32_t FunctionDispatcher::AllocateThunk(::PPCFunc* func, uint32_t caller_address) {
  std::lock_guard<std::recursive_mutex> lock(dispatch_mutex_);
  auto* mod = FindModuleByAddress(caller_address);
  if (!mod) {
    if (caller_address != 0) {
      REXLOG_ERROR("AllocateThunk: caller_address {:08X} not in any registered module",
                   caller_address);
      return 0;
    }
    if (entrypoint_code_base_ == 0) {
      REXLOG_ERROR("AllocateThunk: caller_address=0 but no entrypoint registered");
      return 0;
    }
    mod = FindModuleByAddress(entrypoint_code_base_);
    if (!mod) {
      REXLOG_ERROR("AllocateThunk: entrypoint code_base {:08X} not in module_tables_",
                   entrypoint_code_base_);
      return 0;
    }
  }

  if (mod->next_thunk_address >= mod->thunk_limit) {
    REXLOG_ERROR("Thunk address space exhausted for module at {:08X}", mod->code_base);
    return 0;
  }
  uint32_t addr = mod->next_thunk_address;
  mod->next_thunk_address += 4;
  if (!SetFunction(addr, func)) {
    mod->next_thunk_address -= 4;
    return 0;
  }
  return addr;
}

[[gnu::cold]] void FunctionDispatcher::RegisterModule(const std::string& module_id, uint32_t code_base,
                                        RegisterFn register_func) {
  std::lock_guard<std::recursive_mutex> lock(dispatch_mutex_);
  if (recording_) {
    REX_FATAL("RegisterModule called while already recording (re-entrancy)");
    return;
  }

  if (module_addresses_.find(module_id) != module_addresses_.end()) {
    REXLOG_WARN("RegisterModule: '{}' is already registered; cleaning up prior batch", module_id);
    UnregisterModule(module_id);
  }

  REXLOG_INFO("Registering module: {} (code_base={:08X})", module_id, code_base);

  recording_addresses_.clear();
  recording_ = true;

  struct RecordingGuard {
    FunctionDispatcher* self;
    ~RecordingGuard() {
      self->recording_ = false;
      self->recording_addresses_.clear();
    }
  } guard{this};

  register_func(this);

  ModuleRegistration reg;
  reg.code_base = code_base;
  reg.addresses = std::move(recording_addresses_);

  size_t count = reg.addresses.size();
  module_addresses_[module_id] = std::move(reg);

  REXLOG_INFO("Module '{}' registered {} functions", module_id, count);
}

[[gnu::cold]] std::optional<std::pair<uint32_t, uint32_t>> FunctionDispatcher::UnregisterModule(
    const std::string& module_id) {
  std::lock_guard<std::recursive_mutex> lock(dispatch_mutex_);
  auto it = module_addresses_.find(module_id);
  if (it == module_addresses_.end()) {
    REXLOG_WARN("UnregisterModule: module '{}' not found", module_id);
    return std::nullopt;
  }

  REXLOG_INFO("Unregistering module: {} ({} functions)", module_id, it->second.addresses.size());

  auto table_it = std::find_if(module_tables_.begin(), module_tables_.end(),
                               [code_base = it->second.code_base](const ModuleTableInfo& mti) {
                                 return mti.code_base == code_base;
                               });

  for (uint32_t addr : it->second.addresses) {
    function_table_.erase(addr);
    near_.Drop(addr);
    memory_->SetFunction(addr, nullptr);
  }

  std::optional<std::pair<uint32_t, uint32_t>> cleared_range;
  if (table_it != module_tables_.end()) {
    uint32_t pool_start = table_it->code_base + table_it->code_size;
    uint32_t pool_end = table_it->next_thunk_address;
    for (uint32_t addr = pool_start; addr < pool_end; addr += 4) {
      function_table_.erase(addr);
      near_.Drop(addr);
      memory_->SetFunction(addr, nullptr);
    }
    cleared_range = std::make_pair(pool_start, pool_end);

    if (table_it->code_base == entrypoint_code_base_) {
      entrypoint_code_base_ = 0;
    }
    memory_->DestroyFunctionTable(table_it->code_base);
    module_tables_.erase(table_it);
  }

  module_addresses_.erase(it);

  return cleared_range;
}

}  // namespace rex::runtime

#if defined(__SWITCH__)
// Port 1041 (Street12-NX F1 and spongebob-nx F2, 2026-12-25): the function the words of the indirect call sites and of rex_targets
// (xmemory.cpp) count their offsets from (tools/indirect_calls.py, REX_INDIRECT_SHARED). One for the program: an inline one in the
// generated header became a function of its own in every module linked into the NRO (objcopy --localize-hidden), and a word written by
// one module led another's call to a wrong place. On a page of its own, as tools/codegen_batch8.py's i381 needs it (the address by
// `adrp` alone; it looks for the alignment here). An empty word is target 0 at offset 0: a call of address 0 comes here and stops as
// a call of nothing does.
extern "C" __attribute__((visibility("hidden"), noinline, used, aligned(4096))) void RexSiteAnchor(PPCContext& ctx, uint8_t* base) {
  ctx.last_indirect_target = 0;
  rex::runtime::ResolveIndirectFunction(0)(ctx, base);
}
#endif
