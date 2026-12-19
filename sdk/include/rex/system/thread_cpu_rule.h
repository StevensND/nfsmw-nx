/**
 * @file    rex/system/thread_cpu_rule.h
 * @brief   Port 531 (mw3-nx v1.0.1, its b03c0824; hardened, off by default): the hardware thread a new guest thread
 *          reports when the game gave it no processor mask. Checked by tools/tests/thread_cpu_rule_test.cpp.
 *
 * The XDK's own words: "On Xbox 360, you must explicitly assign software threads to a particular hardware thread by
 * using XSetThreadProcessor. Otherwise, all child threads will stay on the same hardware thread as the parent." The SDK
 * hands such threads the numbers 0-5 in turn (GetFakeCpuNumber): Modern Warfare 3's main thread landed on 4, where its
 * per-processor table held -1, and memory was overwritten. With `mw3_thread_cpu_inherit` a guest thread made by a guest
 * thread without a mask reports its parent's number instead.
 *
 * Only the number the game reads changes (KeGetCurrentProcessorNumber, the KTHREAD and PCR, KeSetAffinityThread's
 * previous affinity, port 424's game_cpu): where threads run is the core layout's matter (ignore_thread_affinities is on
 * by default). Off by default: every unpinned thread of every port would report another number, and more threads would
 * share one, which a game's per-processor data (safe on the console, where threads on one hardware thread take turns)
 * does not expect of threads that here run at the same time. For a game that needs it, with kernel_main_thread_cpu0 (the
 * main thread on 0, as on the console).
 */
#pragma once

#include <cstdint>

namespace rex::system {

constexpr uint32_t kGuestHardwareThreads = 6;

// The number a new thread inherits, or -1 for the SDK's own rule (the mask's bit, else the next in turn): the key on, no
// mask given, made by a guest thread whose own number is a real one (0-5).
inline int InheritedThreadCpu(bool on, uint8_t proc_mask, bool parent_is_guest, uint32_t parent_cpu) {
  if (!on || proc_mask != 0 || !parent_is_guest || parent_cpu >= kGuestHardwareThreads)
    return -1;
  return int(parent_cpu);
}

}  // namespace rex::system
