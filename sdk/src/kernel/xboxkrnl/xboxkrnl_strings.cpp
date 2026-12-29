/**
 * @file        kernel/xboxkrnl/xboxkrnl_strings.cpp
 * @brief       Xbox kernel string function exports
 *
 * @copyright   Copyright 2022 Ben Vanik. All rights reserved. (Xenia Project)
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#pragma GCC diagnostic ignored "-Wunused-parameter"

#include <algorithm>
#include <cctype>
#include <cstring>

#include <rex/cvar.h>
#include <rex/latched_switch.h>  // port 1178
#include <rex/logging.h>
#include <rex/memory/utils.h>
#include <rex/hook.h>
#include <rex/system/flags.h>
#include <rex/system/format.h>

using namespace rex::system::format;
using rex::memory::GuestPtr;

//=============================================================================
// DbgPrint / XamDbgPrint
//=============================================================================

// Port 468: see DbgPrint below.
REXCVAR_DEFINE_BOOL(dbgprint_skip_unlogged, true, "Kernel",
                    "DbgPrint / XamDbgPrint skip the guest's format when the kernel log's info level is off (the text "
                    "would not be written; port 468, from upstream ReXGlue). false: formatted at every call, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
static bool DbgPrintSkipped() {
  static std::atomic<int8_t> on_slot{0};  // port 1178
  const bool on = ::rex::LatchedFlag(on_slot, [] { return bool(REXCVAR_GET(dbgprint_skip_unlogged)); });
  if (!on)
    return false;
  auto* logger = ::rex::GetLoggerRaw(::rex::log::krnl());
  return !logger || !logger->should_log(spdlog::level::info);
}

// Port 1467 (host code round, 2026-12-27; idea 6654): the exports below differ in the letters' width, in where their arguments
// lie and in what a text that does not fit answers; each kind has one body.

// DbgPrint and XamDbgPrint.
static void PrintToLog(PPCContext& ctx, uint8_t* base, const char* name) {
  uint32_t format_ptr = ctx.r3.u32;
  // Port 468 (2026-12-01; upstream ReXGlue SDK v0.12, its f043bab4f7; dbgprint_skip_unlogged, on): the text is only
  // logged at the kernel's info level, so with that level off the guest format is not run (a %n in it then writes no
  // count, where the console formats it before deciding whether a debugger listens).
  if (format_ptr && !DbgPrintSkipped()) {
    StackArgList args(ctx, base, 1);
    StringFormatData data(GuestPtr<const u8*>(base, format_ptr));
    if (format_core(base, data, args) > 0) {
      auto str = data.str();
      // Trim trailing whitespace
      while (!str.empty() && std::isspace(static_cast<unsigned char>(str.back()))) {
        str.pop_back();
      }
      REXKRNL_INFO("{}: {}", name, str);
    }
  }
  ctx.r3.u64 = 0;  // NTSTATUS success
}

REX_HOOK_RAW(__imp__DbgPrint) { PrintToLog(ctx, base, "DbgPrint"); }
REX_HOOK_RAW(__imp__XamDbgPrint) { PrintToLog(ctx, base, "XamDbgPrint"); }

// The text's first `count` letters into the guest's buffer, and a 0 behind them when `end`.
static void Deliver(uint8_t* base, uint32_t buffer_ptr, const StringFormatData& data, int32_t count, bool end) {
  auto buffer = GuestPtr<u8*>(base, buffer_ptr);
  std::memcpy(buffer, data.text(), count);
  if (end) buffer[count] = '\0';
}
static void Deliver(uint8_t* base, uint32_t buffer_ptr, const WideStringFormatData& data, int32_t count, bool end) {
  auto buffer = GuestPtr<u16*>(base, buffer_ptr);
  rex::memory::copy_and_swap(buffer, reinterpret_cast<const uint16_t*>(data.text()), count);
  if (end) buffer[count] = '\0';
}

// sprintf, vsprintf, swprintf, vswprintf: buffer in r3, format in r4.
template <typename Data, typename Letter>
[[gnu::noinline]] static void PrintAll(PPCContext& ctx, uint8_t* base, ArgList args) {
  const uint32_t buffer_ptr = ctx.r3.u32, format_ptr = ctx.r4.u32;
  if (buffer_ptr == 0 || format_ptr == 0) {
    ctx.r3.u64 = static_cast<uint64_t>(-1);
    return;
  }
  Data data(GuestPtr<const Letter*>(base, format_ptr));
  const int32_t count = format_core(base, data, args);
  Deliver(base, buffer_ptr, data, std::max(count, 0), true);
  ctx.r3.u64 = count;
}

// _snprintf, _vsnprintf, _snwprintf, _vsnwprintf: buffer in r3, its letters in r4, format in r5. `cut`: the answer for a text
// that was cut short is -1, not its length.
template <typename Data, typename Letter>
[[gnu::noinline]] static void PrintInto(PPCContext& ctx, uint8_t* base, ArgList args, bool cut) {
  const uint32_t buffer_ptr = ctx.r3.u32, format_ptr = ctx.r5.u32;
  const int32_t buffer_count = static_cast<int32_t>(ctx.r4.u32);
  if (buffer_ptr == 0 || buffer_count <= 0 || format_ptr == 0) {
    ctx.r3.u64 = static_cast<uint64_t>(-1);
    return;
  }
  Data data(GuestPtr<const Letter*>(base, format_ptr));
  int32_t count = format_core(base, data, args);
  const int32_t fit = std::clamp(count, 0, buffer_count);
  Deliver(base, buffer_ptr, data, fit, fit < buffer_count);
  if (cut && count > buffer_count) count = -1;
  ctx.r3.u64 = count;
}

//=============================================================================
// sprintf / _snprintf (narrow, stack varargs)
//=============================================================================

REX_HOOK_RAW(__imp__sprintf) { PrintAll<StringFormatData, u8>(ctx, base, StackArgList(ctx, base, 2)); }
REX_HOOK_RAW(__imp___snprintf) { PrintInto<StringFormatData, u8>(ctx, base, StackArgList(ctx, base, 3), true); }

//=============================================================================
// swprintf / _snwprintf (wide, stack varargs)
//=============================================================================

REX_HOOK_RAW(__imp__swprintf) { PrintAll<WideStringFormatData, u16>(ctx, base, StackArgList(ctx, base, 2)); }
REX_HOOK_RAW(__imp___snwprintf) { PrintInto<WideStringFormatData, u16>(ctx, base, StackArgList(ctx, base, 3), true); }

//=============================================================================
// vsprintf / _vsnprintf (narrow, va_list from memory)
//=============================================================================

REX_HOOK_RAW(__imp__vsprintf) { PrintAll<StringFormatData, u8>(ctx, base, ArrayArgList(base, ctx.r5.u32)); }
REX_HOOK_RAW(__imp___vsnprintf) { PrintInto<StringFormatData, u8>(ctx, base, ArrayArgList(base, ctx.r6.u32), false); }

//=============================================================================
// vswprintf / _vsnwprintf / _vscwprintf (wide, va_list from memory)
//=============================================================================

REX_HOOK_RAW(__imp__vswprintf) { PrintAll<WideStringFormatData, u16>(ctx, base, ArrayArgList(base, ctx.r5.u32)); }
REX_HOOK_RAW(__imp___vsnwprintf) {
  PrintInto<WideStringFormatData, u16>(ctx, base, ArrayArgList(base, ctx.r6.u32), false);
}

REX_HOOK_RAW(__imp___vscwprintf) {
  uint32_t format_ptr = ctx.r3.u32;
  uint32_t arg_ptr = ctx.r4.u32;

  if (format_ptr == 0) {
    ctx.r3.u64 = static_cast<uint64_t>(-1);
    return;
  }

  auto format = GuestPtr<const u16*>(base, format_ptr);

  ArrayArgList args(base, arg_ptr);
  WideCountFormatData data(format);

  int32_t count = format_core(base, data, args);
  assert_true(count < 0 || data.count() == count);
  ctx.r3.u64 = count;
}

//=============================================================================
// Export stubs
//=============================================================================

REX_EXPORT_STUB(__imp___scprintf);
REX_EXPORT_STUB(__imp___scwprintf);
REX_EXPORT_STUB(__imp___vscprintf);
