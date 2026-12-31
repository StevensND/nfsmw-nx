/**
 * @file    gpu/d3d/plain_device_rule.h
 * @brief   When the drawing device may take the setters' short way (SetterHot::plain, d3d_native.h). No dependencies, so
 *          tools/tests/plain_device_test.cpp checks it on the PC.
 *
 * Port 1401 (host code round, 2026-12-27).
 */
#pragma once

#include <cstdint>

namespace renut::gpu::native {

constexpr uint64_t kNoPlainDevice = ~uint64_t(0);  // (no device is at 0xFFFFFFFF)

// The high word of SetterHot::plain: where the device's touch word lies from the setters' line on (SetterBlock: that line, then a
// line a slot), so a mark needs no arithmetic; and the slot back.
constexpr uint32_t MarkOffset(uint32_t slot) { return (slot + 1) * 64; }
constexpr uint32_t SlotOfMark(uint32_t offset) { return offset / 64 - 1; }

// 'h' is the setters' line (SetterHot). 'usual': Renut's renderer runs, no census counts, no diagnostic logs the calls, and
// the setters' own items (the frame latches of d3d_native_state.cpp) have their defaults. 'recording_slots': slots below
// it are recording devices'. 'round3_all': every bit of SetterHot::round3.
template <class Hot>
constexpr uint64_t PlainDeviceWord(const Hot &h, bool usual, uint32_t recording_slots, uint32_t round3_all) {
  const bool plain = usual && h.on && h.fixed_states && h.fixed_samplers && h.touch_compare && h.tags_apart &&
                     h.round3 == round3_all && h.dev_va != 0 && h.dev_va != ~uint32_t(0) &&
                     h.dev_slot >= recording_slots && h.dev_slot < 32 &&  // the drawing device's: a sink
                     h.dev_slot == h.chain_tags_apart_slot &&             // its tags stay out of it
                     h.dev_slot != h.chain_prefetch_slot && h.dev_slot != h.log_slot;
  return plain ? uint64_t(MarkOffset(h.dev_slot)) << 32 | h.dev_va : kNoPlainDevice;
}

// Bit 'slot': the setters of a device with that slot keep the tags of m_Pending words 2-4 out of it (Device::Dirty):
// with tags_apart, slots 1 to recording_slots - 1 (the recording devices') and the delta chain's.
constexpr uint32_t ApartSlots(bool tags_apart, uint32_t chain_slot, uint32_t recording_slots) {
  if (!tags_apart)
    return 0;
  return (((uint32_t(1) << recording_slots) - 1) & ~uint32_t(1)) | (chain_slot < 32 ? uint32_t(1) << chain_slot : 0);
}

}  // namespace renut::gpu::native
