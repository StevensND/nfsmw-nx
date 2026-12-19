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

// Disable warnings about unused parameters for kernel functions
#pragma GCC diagnostic ignored "-Wunused-parameter"

#include <array>
#include <atomic>
#include <bit>
#include <cstring>

#include <rex/assert.h>
#include <rex/cvar.h>
#include <rex/audio/audio_system.h>
#include <rex/audio/xma/decoder.h>
#include <rex/kernel/xboxkrnl/private.h>
#include <chrono>

#include <rex/memory/utils.h>
#include <rex/thread.h>
#include <rex/logging.h>
#include <rex/hook.h>
#include <rex/types.h>
#include <rex/runtime.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xtypes.h>

namespace rex::kernel::xboxkrnl {
using namespace rex::system;

using rex::audio::XMA_CONTEXT_DATA;

// See audio_system.cc for implementation details.
//
// XMA details:
// https://devel.nuclex.org/external/svn/directx/trunk/include/xma2defs.h
// https://github.com/gdawg/fsbext/blob/master/src/xma_header.h
//
// XMA is undocumented, but the methods are pretty simple.
// Games do this sequence to decode (now):
//   (not sure we are setting buffer validity/offsets right)
// d> XMACreateContext(20656800)
// d> XMAIsInputBuffer0Valid(000103E0)
// d> XMAIsInputBuffer1Valid(000103E0)
// d> XMADisableContext(000103E0, 0)
// d> XMABlockWhileInUse(000103E0)
// d> XMAInitializeContext(000103E0, 20008810)
// d> XMASetOutputBufferValid(000103E0)
// d> XMASetInputBuffer0Valid(000103E0)
// d> XMAEnableContext(000103E0)
// d> XMAGetOutputBufferWriteOffset(000103E0)
// d> XMAGetOutputBufferReadOffset(000103E0)
// d> XMAIsOutputBufferValid(000103E0)
// d> XMAGetOutputBufferReadOffset(000103E0)
// d> XMAGetOutputBufferWriteOffset(000103E0)
// d> XMAIsInputBuffer0Valid(000103E0)
// d> XMAIsInputBuffer1Valid(000103E0)
// d> XMAIsInputBuffer0Valid(000103E0)
// d> XMAIsInputBuffer1Valid(000103E0)
// d> XMAReleaseContext(000103E0)
//
// XAudio2 uses XMA under the covers, and seems to map with the same
// restrictions of frame/subframe/etc:
// https://msdn.microsoft.com/en-us/library/windows/desktop/microsoft.directx_sdk.xaudio2.xaudio2_buffer(v=vs.85).aspx

u32 XMACreateContext_entry(mapped_u32 context_out_ptr) {
  REXKRNL_NOISY_DEBUG("XMACreateContext called!");
  auto xma_decoder =
      static_cast<audio::AudioSystem*>(REX_KERNEL_STATE()->emulator()->audio_system())
          ->xma_decoder();
  uint32_t context_ptr = xma_decoder->AllocateContext();
  *context_out_ptr = context_ptr;
  if (!context_ptr) {
    return X_STATUS_NO_MEMORY;
  }
  return X_STATUS_SUCCESS;
}

u32 XMAReleaseContext_entry(mapped_void context_ptr) {
  auto xma_decoder =
      static_cast<audio::AudioSystem*>(REX_KERNEL_STATE()->emulator()->audio_system())
          ->xma_decoder();
  xma_decoder->ReleaseContext(context_ptr.guest_address());
  return 0;
}

void StoreXmaContextIndexedRegister(system::KernelState* kernel_state, uint32_t base_reg,
                                    uint32_t context_ptr) {
  uint32_t context_physical_address = REX_KERNEL_MEMORY()->GetPhysicalAddress(context_ptr);
  assert_true(context_physical_address != UINT32_MAX);
  auto xma_decoder =
      static_cast<audio::AudioSystem*>(kernel_state->emulator()->audio_system())->xma_decoder();
  uint32_t hw_index =
      (context_physical_address - xma_decoder->context_array_ptr()) / sizeof(XMA_CONTEXT_DATA);
  uint32_t reg_num = base_reg + (hw_index >> 5) * 4;
  uint32_t reg_value = 1 << (hw_index & 0x1F);
  xma_decoder->WriteRegister(reg_num, rex::byte_swap(reg_value));
}

struct XMA_LOOP_DATA {
  rex::be<uint32_t> loop_start;
  rex::be<uint32_t> loop_end;
  uint8_t loop_count;
  uint8_t loop_subframe_end;
  uint8_t loop_subframe_skip;
};
static_assert_size(XMA_LOOP_DATA, 12);

struct XMA_CONTEXT_INIT {
  rex::be<uint32_t> input_buffer_0_ptr;
  rex::be<uint32_t> input_buffer_0_packet_count;
  rex::be<uint32_t> input_buffer_1_ptr;
  rex::be<uint32_t> input_buffer_1_packet_count;
  rex::be<uint32_t> input_buffer_read_offset;
  rex::be<uint32_t> output_buffer_ptr;
  rex::be<uint32_t> output_buffer_block_count;
  rex::be<uint32_t> work_buffer;
  rex::be<uint32_t> subframe_decode_count;
  rex::be<uint32_t> channel_count;
  rex::be<uint32_t> sample_rate;
  XMA_LOOP_DATA loop_data;
};
static_assert_size(XMA_CONTEXT_INIT, 56);

u32 XMAInitializeContext_entry(mapped_void context_ptr, ppc_ptr_t<XMA_CONTEXT_INIT> context_init) {
  // Input buffers may be null (buffer 1 in 415607D4).
  // Convert to host endianness.
  uint32_t input_buffer_0_guest_ptr = context_init->input_buffer_0_ptr;
  uint32_t input_buffer_0_physical_address = 0;
  if (input_buffer_0_guest_ptr) {
    input_buffer_0_physical_address =
        REX_KERNEL_MEMORY()->GetPhysicalAddress(input_buffer_0_guest_ptr);
    // Xenia-specific safety check.
    assert_true(input_buffer_0_physical_address != UINT32_MAX);
    if (input_buffer_0_physical_address == UINT32_MAX) {
      REXKRNL_ERROR("XMAInitializeContext: Invalid input buffer 0 virtual address {:08X}",
                    input_buffer_0_guest_ptr);
      return X_E_FALSE;
    }
  }
  uint32_t input_buffer_1_guest_ptr = context_init->input_buffer_1_ptr;
  uint32_t input_buffer_1_physical_address = 0;
  if (input_buffer_1_guest_ptr) {
    input_buffer_1_physical_address =
        REX_KERNEL_MEMORY()->GetPhysicalAddress(input_buffer_1_guest_ptr);
    assert_true(input_buffer_1_physical_address != UINT32_MAX);
    if (input_buffer_1_physical_address == UINT32_MAX) {
      REXKRNL_ERROR("XMAInitializeContext: Invalid input buffer 1 virtual address {:08X}",
                    input_buffer_1_guest_ptr);
      return X_E_FALSE;
    }
  }
  uint32_t output_buffer_guest_ptr = context_init->output_buffer_ptr;
  assert_not_zero(output_buffer_guest_ptr);
  uint32_t output_buffer_physical_address =
      REX_KERNEL_MEMORY()->GetPhysicalAddress(output_buffer_guest_ptr);
  assert_true(output_buffer_physical_address != UINT32_MAX);
  if (output_buffer_physical_address == UINT32_MAX) {
    REXKRNL_ERROR("XMAInitializeContext: Invalid output buffer virtual address {:08X}",
                  output_buffer_guest_ptr);
    return X_E_FALSE;
  }

  std::memset(context_ptr, 0, sizeof(XMA_CONTEXT_DATA));

  XMA_CONTEXT_DATA context(context_ptr);

  context.input_buffer_0_ptr = input_buffer_0_physical_address;
  context.input_buffer_0_packet_count = context_init->input_buffer_0_packet_count;
  context.input_buffer_1_ptr = input_buffer_1_physical_address;
  context.input_buffer_1_packet_count = context_init->input_buffer_1_packet_count;
  context.input_buffer_read_offset = context_init->input_buffer_read_offset;
  context.output_buffer_ptr = output_buffer_physical_address;
  context.output_buffer_block_count = context_init->output_buffer_block_count;

  // context.work_buffer = context_init->work_buffer;  // ?
  context.subframe_decode_count = context_init->subframe_decode_count;
  context.is_stereo = context_init->channel_count >= 1;
  context.sample_rate = context_init->sample_rate;

  context.loop_start = context_init->loop_data.loop_start;
  context.loop_end = context_init->loop_data.loop_end;
  context.loop_count = context_init->loop_data.loop_count;
  context.loop_subframe_end = context_init->loop_data.loop_subframe_end;
  context.loop_subframe_skip = context_init->loop_data.loop_subframe_skip;

  context.Store(context_ptr);

  StoreXmaContextIndexedRegister(REX_KERNEL_STATE(), 0x1A80, context_ptr.guest_address());

  return 0;
}

// Port 463 (2026-12-01, from rr6-nx 2026-11-02): the caller passes an XMA_LOOP_DATA (12 big-endian bytes), not a
// context: read as a context the fields came from the wrong bytes (Ridge Racer 6 asks for a loop count of 255 and got 0,
// so its looping music stopped after one pass). From Ridge Racer 6 Recomp's src/xma_loop_fix.cpp, by Sirhalo23 (BSD
// 3-Clause, THIRD_PARTY_NOTICES.md): only the loop fields are written, each 32-bit word with one atomic update, so the
// decoder's own changes to the same words (buffer valid flags, read offsets) made at that moment are not undone. Exact:
// the console's XMASetLoopData takes this structure. false: the loop data read as a context, as before.
REXCVAR_DEFINE_BOOL(xma_set_loop_data_exact, true, "Audio",
                    "XMASetLoopData reads the caller's 12-byte loop data (start, end, count, subframes) and writes only "
                    "the context's loop fields (port 463, from rr6-nx). false: the loop data read as a whole context, as "
                    "before (the fields from the wrong bytes). Read at the first call")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

u32 XMASetLoopData_entry(mapped_void context_ptr, ppc_ptr_t<XMA_LOOP_DATA> loop_data) {
  if (!context_ptr || !loop_data)  // port 463: nothing to read or write
    return 0;
  static const bool exact = REXCVAR_GET(xma_set_loop_data_exact);
  if (!exact) {  // as before port 463: the loop data's bytes read as a context's host bitfields
    const auto *as_context = reinterpret_cast<const XMA_CONTEXT_DATA *>(loop_data.host_address());
    XMA_CONTEXT_DATA context(context_ptr);
    context.loop_start = as_context->loop_start;
    context.loop_end = as_context->loop_end;
    context.loop_count = as_context->loop_count;
    context.loop_subframe_end = as_context->loop_subframe_end;
    context.loop_subframe_skip = as_context->loop_subframe_skip;
    context.Store(context_ptr);
    return 0;
  }
  rex::audio::SetContextLoopFields(context_ptr.host_address(), uint32_t(loop_data->loop_start),
                                    uint32_t(loop_data->loop_end), loop_data->loop_count,
                                    loop_data->loop_subframe_end, loop_data->loop_subframe_skip);
  return 0;
}

u32 XMAGetInputBufferReadOffset_entry(mapped_void context_ptr) {
  return XMA_CONTEXT_DATA::LoadWord(context_ptr, 2) & 0x03FFFFFF;
}

u32 XMASetInputBufferReadOffset_entry(mapped_void context_ptr, u32 value) {
  XMA_CONTEXT_DATA context(context_ptr);
  context.input_buffer_read_offset = value;
  context.Store(context_ptr);

  return 0;
}

u32 XMASetInputBuffer0_entry(mapped_void context_ptr, mapped_void buffer, u32 packet_count) {
  uint32_t buffer_physical_address =
      REX_KERNEL_MEMORY()->GetPhysicalAddress(buffer.guest_address());
  assert_true(buffer_physical_address != UINT32_MAX);
  if (buffer_physical_address == UINT32_MAX) {
    // Xenia-specific safety check.
    REXKRNL_ERROR("XMASetInputBuffer0: Invalid buffer virtual address {:08X}",
                  buffer.guest_address());
    return X_E_FALSE;
  }

  XMA_CONTEXT_DATA context(context_ptr);

  context.input_buffer_0_ptr = buffer_physical_address;
  context.input_buffer_0_packet_count = packet_count;

  context.Store(context_ptr);

  return 0;
}

u32 XMAIsInputBuffer0Valid_entry(mapped_void context_ptr) {
  // One-word polls: avoid acquiring the other fifteen for nothing.
  return (XMA_CONTEXT_DATA::LoadWord(context_ptr, 0) >> 20) & 1;
}

u32 XMASetInputBuffer0Valid_entry(mapped_void context_ptr) {
  XMA_CONTEXT_DATA context(context_ptr);
  context.input_buffer_0_valid = 1;
  context.Store(context_ptr);

  return 0;
}

u32 XMASetInputBuffer1_entry(mapped_void context_ptr, mapped_void buffer, u32 packet_count) {
  uint32_t buffer_physical_address =
      REX_KERNEL_MEMORY()->GetPhysicalAddress(buffer.guest_address());
  assert_true(buffer_physical_address != UINT32_MAX);
  if (buffer_physical_address == UINT32_MAX) {
    // Xenia-specific safety check.
    REXKRNL_ERROR("XMASetInputBuffer1: Invalid buffer virtual address {:08X}",
                  buffer.guest_address());
    return X_E_FALSE;
  }

  XMA_CONTEXT_DATA context(context_ptr);

  context.input_buffer_1_ptr = buffer_physical_address;
  context.input_buffer_1_packet_count = packet_count;

  context.Store(context_ptr);

  return 0;
}

u32 XMAIsInputBuffer1Valid_entry(mapped_void context_ptr) {
  return (XMA_CONTEXT_DATA::LoadWord(context_ptr, 0) >> 21) & 1;
}

u32 XMASetInputBuffer1Valid_entry(mapped_void context_ptr) {
  XMA_CONTEXT_DATA context(context_ptr);
  context.input_buffer_1_valid = 1;
  context.Store(context_ptr);

  return 0;
}

u32 XMAIsOutputBufferValid_entry(mapped_void context_ptr) {
  return XMA_CONTEXT_DATA::LoadWord(context_ptr, 1) >> 31;
}

u32 XMASetOutputBufferValid_entry(mapped_void context_ptr) {
  XMA_CONTEXT_DATA context(context_ptr);
  context.output_buffer_valid = 1;
  context.Store(context_ptr);

  return 0;
}

/*
 * The two fields the game polls in a loop
 *
 * Building an XMA_CONTEXT_DATA means reading and byte-swapping all 16 words of the
 * context, and these two functions did that to return 5 bits.
 *
 * Measured on Switch during a race: the game's audio thread at 93.8% of a core,
 * split between these two functions and copy_and_swap_32_unaligned. It is the same
 * polling loop that was free on the 360, because there the field was in a decoder
 * register.
 *
 * Here only the word that holds the field is read. The offsets are derived from the
 * structure itself and checked at startup below (XmaOffsetCheck): if someone moves a
 * field, the check fails instead of returning garbage and muting the audio.
 */
namespace {

/* DWORD 9, bits 0-4 (output_buffer_read_offset). */
constexpr size_t kXmaReadOffsetWord = 9;
constexpr unsigned kXmaReadOffsetShift = 0;

/*
 * DWORD 0, bits 27-31 (output_buffer_write_offset): before it come
 * input_buffer_0_packet_count (12), loop_count (8), input_buffer_0_valid (1),
 * input_buffer_1_valid (1) and output_buffer_block_count (5).
 */
constexpr size_t kXmaWriteOffsetWord = 0;
constexpr unsigned kXmaWriteOffsetShift = 27;

constexpr u32 kXmaOffsetMask = 0x1F;

/*
 * The safety net: a context is built with the field set to all ones, and it is
 * checked that the field lands where the constants above say.
 */
constexpr u32 XmaProbeWord(unsigned shift) { return kXmaOffsetMask << shift; }

inline u32 XmaContextField(const void* context_ptr, size_t word, unsigned shift) {
  // Also acquire the samples published through the index; required on ARM64.
  return (XMA_CONTEXT_DATA::LoadWord(context_ptr, word) >> shift) & kXmaOffsetMask;
}

/*
 * Disabled on purpose, and measured
 *
 * This brake never ran even once on the console. The profiler records the stack of
 * every sample: of the 63 samples that landed inside rex::thread::Sleep during a
 * whole session, none came from here. They all came from KeDelayExecutionThread (the
 * game itself sleeping), from the GPU vsync or from WAIT_REG_MEM.
 *
 * That is: the game does not spin idle on these two functions long enough to reach
 * 32 iterations. The premise was false. The code stays written, but off, so it is
 * not proposed again.
 *
 * What did help from that work is the fast field read above (XmaContextField): two
 * instructions instead of swapping the 16 integers of the context. That one stays on.
 */
#if 0
/*
 * The polling loop brake
 *
 * The game asks for the decoder position in a tight loop while it waits for data. On
 * the 360 that was free (it was a register of the audio chip) and there were six
 * hardware threads to spare. Here it eats a whole core of the three Horizon leaves to
 * the application: measured in a race, 98.5%.
 *
 * Making the answer cheaper does not fix a tight loop: it only makes it spin more.
 * What has to be done is put the thread to sleep, which is what MarathonRecomp-NX and
 * UnleashedRecomp-NX do in all their waits (and for the same reason yield is not
 * used: on Horizon, yielding does not get a lower-priority thread queued on the same
 * core to run).
 *
 * It only sleeps when it is clear the game is spinning idle: same context and same
 * answer kLapsInEmpty times in a row. The first query, and any whose answer
 * changes, return immediately, so no latency is added to audio that is progressing.
 *
 * 50 us is less than a hundredth of an audio block (a block is 256 samples, about
 * 5.3 ms at 48 kHz), so the decoder has plenty of time to advance before the game
 * looks again.
 */
constexpr unsigned kLapsInEmpty = 32;
constexpr auto kSleep = std::chrono::microseconds(50);

/*
 * Two bugs of the first version, measured on the console
 *
 * 1. A single value for both functions. The game's loop alternates between the two
 *    queries, so the stored value changed on every call, the counter was always
 *    reset and it never got to sleep. The thread stayed the same, at 93.9%. Now
 *    each function has its own last value and the counter only resets when its own
 *    value changes.
 *
 * 2. thread_local is expensive here. devkitA64 compiles with -mtp=soft, so every
 *    access to a thread-local variable is a call to __aarch64_read_tp. In the
 *    profile it was among the most expensive parts of the function. Since this is a
 *    heuristic (being wrong only costs one nap too many or too few), plain global
 *    state is enough: if two threads polled at the same time, the worst case is
 *    that one sleeps when it should not.
 */
struct PollState {
  const void* context = nullptr;
  u32 last_read = ~0u;
  u32 last_write = ~0u;
  unsigned laps = 0;
};
PollState g_poll;

void BrakePoll(const void* context_ptr, u32 value, bool is_read) {
  PollState& e = g_poll;
  u32& last = is_read ? e.last_read : e.last_write;

  if (context_ptr != e.context) {
    e.context = context_ptr;
    e.last_read = ~0u;
    e.last_write = ~0u;
    e.laps = 0;
    last = value;
    return;
  }
  if (value != last) {
    last = value;
    e.laps = 0;  // something moved: the game is not spinning idle
    return;
  }
  if (++e.laps >= kLapsInEmpty) {
    rex::thread::Sleep(kSleep);
  }
}
#else
inline void BrakePoll(const void*, u32, bool) {}
#endif

}  // namespace

u32 XMAGetOutputBufferReadOffset_entry(mapped_void context_ptr) {
  const u32 value = XmaContextField(context_ptr, kXmaReadOffsetWord, kXmaReadOffsetShift);
  BrakePoll(context_ptr, value, true);
  return value;
}

u32 XMASetOutputBufferReadOffset_entry(mapped_void context_ptr, u32 value) {
  XMA_CONTEXT_DATA context(context_ptr);
  context.output_buffer_read_offset = value;
  context.Store(context_ptr);

  return 0;
}

/*
 * nfsmw-nx (its SDK of 03/10, build 210; rebase 2026-12-02): unsticking an XMA voice. Idea from
 * frankyfife/NFSMW-Recompiled_ff (parche_desatasco.py), where the audio died and the game froze. One game thread feeds
 * the decoder, collects its output and mixes. If a voice runs out of input mid-mix, the mix loop waits for audio only a
 * decoder it should feed itself could make, with its read one block behind the write: it never asks whether the output
 * is still valid, its emergency exit. It is given that signal (write = read and output not valid, "buffer finished" to
 * its code) after more than 250 ms asking about the same context WITHOUT the read or the write moving, with the output
 * valid and both inputs empty. Unlike the original, the clock restarts at every advance (there it restarted only on
 * another context, and a long sound's normal end could be cut). Never met in normal play; if met, an [xma] line logs it.
 */
REXCVAR_DEFINE_BOOL(xma_desatasco, true, "Audio",
                    "If the game has waited more than 250 ms on an XMA voice with no input that does not move, tell it "
                    "that buffer has finished, as the hardware would (NFSMW build 210). Logs a line. false = as before");

namespace {
constexpr int64_t kUnstickNs = 250'000'000;
struct UnstickState {
  const void* context = nullptr;
  u32 read = ~0u;
  u32 write = ~0u;
  int64_t since_ns = 0;
};
UnstickState g_unstick;  // like BrakePoll's: a heuristic, one global state is enough
std::atomic<uint64_t> g_unsticks{0};

int64_t NowNsXma() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

// True if it unstuck the context (and then write == read).
bool Unstick(mapped_void& context_ptr, u32 write) {
  const u32 read = XmaContextField(context_ptr, kXmaReadOffsetWord, kXmaReadOffsetShift);
  UnstickState& e = g_unstick;
  const int64_t now = NowNsXma();
  if (e.context != static_cast<const void*>(context_ptr) || e.read != read || e.write != write) {
    e.context = context_ptr;
    e.read = read;
    e.write = write;
    e.since_ns = now;  // something moved (or another context): start again
    return false;
  }
  const int64_t still = now - e.since_ns;
  if (still < kUnstickNs || read == write) {
    return false;
  }
  XMA_CONTEXT_DATA context(context_ptr);
  if (!context.output_buffer_valid || context.input_buffer_0_valid || context.input_buffer_1_valid) {
    return false;
  }
  context.output_buffer_write_offset = context.output_buffer_read_offset;
  context.output_buffer_valid = 0;
  context.Store(context_ptr);
  e.write = uint32_t(context.output_buffer_write_offset);
  e.since_ns = now;
  const uint64_t n = g_unsticks.fetch_add(1, std::memory_order_relaxed) + 1;
  REXAPU_WARN("[xma] unstick {}: context {:08X} had {} ms with no input and no progress (write {} read {}); told "
              "its buffer has finished",
              n, context_ptr.guest_address(), still / 1'000'000, write, read);
  return true;
}
}  // namespace

u32 XMAGetOutputBufferWriteOffset_entry(mapped_void context_ptr) {
  const u32 value = XmaContextField(context_ptr, kXmaWriteOffsetWord, kXmaWriteOffsetShift);
  // nfsmw-nx (build 210): xma_desatasco first, before BrakePoll, as in its SDK.
  if (REXCVAR_GET(xma_desatasco) && Unstick(context_ptr, value)) {
    return XmaContextField(context_ptr, kXmaWriteOffsetWord, kXmaWriteOffsetShift);
  }
  BrakePoll(context_ptr, value, false);
  return value;
}

/*
 * Check of the offsets against the real structure. A context is built in
 * big-endian memory with a single field set to all ones, and the fast read must
 * find it where it belongs.
 */
namespace {

struct XmaOffsetCheck {
  XmaOffsetCheck() {
    uint32_t raw[sizeof(XMA_CONTEXT_DATA) / 4] = {};
    XMA_CONTEXT_DATA c(raw);
    c.output_buffer_read_offset = kXmaOffsetMask;
    c.Store(raw);
    assert_true(XmaContextField(raw, kXmaReadOffsetWord, kXmaReadOffsetShift) ==
                kXmaOffsetMask);

    std::memset(raw, 0, sizeof(raw));
    XMA_CONTEXT_DATA w(raw);
    w.output_buffer_write_offset = kXmaOffsetMask;
    w.Store(raw);
    assert_true(XmaContextField(raw, kXmaWriteOffsetWord, kXmaWriteOffsetShift) ==
                kXmaOffsetMask);
  }
};

const XmaOffsetCheck g_xma_offset_check;

}  // namespace

u32 XMAGetPacketMetadata_entry(mapped_void context_ptr) {
  return (XMA_CONTEXT_DATA::LoadWord(context_ptr, 4) >> 26) & 0x1F;
}

u32 XMAEnableContext_entry(mapped_void context_ptr) {
  StoreXmaContextIndexedRegister(REX_KERNEL_STATE(), 0x1940, context_ptr.guest_address());
  return 0;
}

u32 XMADisableContext_entry(mapped_void context_ptr, u32 wait) {
  X_HRESULT result = X_E_SUCCESS;
  StoreXmaContextIndexedRegister(REX_KERNEL_STATE(), 0x1A40, context_ptr.guest_address());
  if (!static_cast<audio::AudioSystem*>(REX_KERNEL_STATE()->emulator()->audio_system())
           ->xma_decoder()
           ->BlockOnContext(context_ptr.guest_address(), !wait)) {
    result = X_E_FALSE;
  }
  return result;
}

u32 XMABlockWhileInUse_entry(mapped_void context_ptr) {
  do {
    XMA_CONTEXT_DATA context(context_ptr);
    if (!context.input_buffer_0_valid && !context.input_buffer_1_valid) {
      break;
    }
    if (!context.work_buffer_ptr) {
      break;
    }
    rex::thread::Sleep(std::chrono::milliseconds(1));
  } while (true);
  return 0;
}

}  // namespace rex::kernel::xboxkrnl

REX_EXPORT(__imp__XMACreateContext, rex::kernel::xboxkrnl::XMACreateContext_entry)
REX_EXPORT(__imp__XMAReleaseContext, rex::kernel::xboxkrnl::XMAReleaseContext_entry)
REX_EXPORT(__imp__XMAInitializeContext, rex::kernel::xboxkrnl::XMAInitializeContext_entry)
REX_EXPORT(__imp__XMASetLoopData, rex::kernel::xboxkrnl::XMASetLoopData_entry)
REX_EXPORT(__imp__XMAGetInputBufferReadOffset,
           rex::kernel::xboxkrnl::XMAGetInputBufferReadOffset_entry)
REX_EXPORT(__imp__XMASetInputBufferReadOffset,
           rex::kernel::xboxkrnl::XMASetInputBufferReadOffset_entry)
REX_EXPORT(__imp__XMASetInputBuffer0, rex::kernel::xboxkrnl::XMASetInputBuffer0_entry)
REX_EXPORT(__imp__XMAIsInputBuffer0Valid, rex::kernel::xboxkrnl::XMAIsInputBuffer0Valid_entry)
REX_EXPORT(__imp__XMASetInputBuffer0Valid, rex::kernel::xboxkrnl::XMASetInputBuffer0Valid_entry)
REX_EXPORT(__imp__XMASetInputBuffer1, rex::kernel::xboxkrnl::XMASetInputBuffer1_entry)
REX_EXPORT(__imp__XMAIsInputBuffer1Valid, rex::kernel::xboxkrnl::XMAIsInputBuffer1Valid_entry)
REX_EXPORT(__imp__XMASetInputBuffer1Valid, rex::kernel::xboxkrnl::XMASetInputBuffer1Valid_entry)
REX_EXPORT(__imp__XMAIsOutputBufferValid, rex::kernel::xboxkrnl::XMAIsOutputBufferValid_entry)
REX_EXPORT(__imp__XMASetOutputBufferValid, rex::kernel::xboxkrnl::XMASetOutputBufferValid_entry)
REX_EXPORT(__imp__XMAGetOutputBufferReadOffset,
           rex::kernel::xboxkrnl::XMAGetOutputBufferReadOffset_entry)
REX_EXPORT(__imp__XMASetOutputBufferReadOffset,
           rex::kernel::xboxkrnl::XMASetOutputBufferReadOffset_entry)
REX_EXPORT(__imp__XMAGetOutputBufferWriteOffset,
           rex::kernel::xboxkrnl::XMAGetOutputBufferWriteOffset_entry)
REX_EXPORT(__imp__XMAGetPacketMetadata, rex::kernel::xboxkrnl::XMAGetPacketMetadata_entry)
REX_EXPORT(__imp__XMAEnableContext, rex::kernel::xboxkrnl::XMAEnableContext_entry)
REX_EXPORT(__imp__XMADisableContext, rex::kernel::xboxkrnl::XMADisableContext_entry)
REX_EXPORT(__imp__XMABlockWhileInUse, rex::kernel::xboxkrnl::XMABlockWhileInUse_entry)
