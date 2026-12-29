/**
 * @file    renut_engine/gpu/backend/readback_early_rule.h
 * @brief   Port 1255 (nfsmw-nx, 2026-12-26; reworked): which frame slots' resolve readbacks can be given to the guest before their
 *          slot comes round again (renut_readback_early).
 *
 * A slot is due from the submit of its frame, if the frame has any, until they were written: early, or at the wait for the slot as
 * ever. The render thread looks between two queued items: the oldest slot first, and none past one whose frame still runs, so an
 * older frame's texels never go over a newer one's.
 * tools/tests/readback_early_rule_test.cpp checks it.
 */
#pragma once

#include <cstdint>

namespace renut::gpu {

template <uint32_t Slots> class EarlyReadbacks {
 public:
  // The slot's frame was handed over; 'has_readbacks': it has any to write (else its fence is never asked).
  void Submitted(uint32_t slot, bool has_readbacks) { due_[slot] = has_readbacks; }
  // The slot was waited for: its readbacks are written by that path.
  void Waited(uint32_t slot) { due_[slot] = false; }
  // 'recording': the slot being recorded. 'done(slot)': the GPU has finished its frame, asked without a wait (false while the
  // command stage has yet to make its submit: the slot's fence is still the one of the frame before). 'publish(slot)' writes.
  template <typename Done, typename Publish> uint32_t Look(uint32_t recording, Done &&done, Publish &&publish) {
    uint32_t published = 0;
    for (uint32_t k = 1; k < Slots; ++k) {
      const uint32_t slot = (recording + k) % Slots;
      if (!due_[slot])
        continue;
      if (!done(slot))
        break;
      due_[slot] = false;
      publish(slot);
      ++published;
    }
    return published;
  }

 private:
  bool due_[Slots] = {};
};

}  // namespace renut::gpu
