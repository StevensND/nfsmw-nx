#pragma once
// Ports 579-584 (upstream ReXGlue SDK v0.13.0's kernel and XEX fixes, github.com/rexglue/rexglue-sdk, BSD-3-Clause like the
// rest of sdk/; taken at): the rules
// their exports follow, pure (tools/tests/kernel_exact_rules_test.cpp).
#include <cstddef>
#include <cstdint>

namespace rex::kernel_exact {

// Port 579: the console stops counting a thread's suspensions at 127 (STATUS_SUSPEND_COUNT_EXCEEDED, the count left
// there); the base's 8-bit count wrapped to 0, a suspended thread then taken for a running one.
constexpr uint8_t kMaxSuspendCount = 0x7F;
constexpr bool SuspendAllowed(uint8_t previous) {
  return previous < kMaxSuspendCount;
}
// rr6-nx (2026-12-19): on Windows XThread::Resume takes one off a thread's 8-bit count unconditionally, so resumes that
// reach a running thread leave it below zero (0xFF = -1, 0xFE = -2: resumes waiting): the emulator remembers early
// resumes, where the console would drop them, and a game whose worker is resumed by others and by itself (Ridge Racer 6's
// 82207690) relies on that. Read as signed, the count is a semaphore: a count above 127 is a resume waiting, not a
// suspension near the cap (its suspend is allowed; the 127 cap holds for 0..126); a suspend stops the thread only when
// the count becomes positive; a resume wakes the host thread only when the count was positive. Before, a suspend from -2
// to -1 stopped the thread with a resume still owed, and no wake came.
constexpr bool PendingResume(uint8_t previous) {
  return previous > kMaxSuspendCount;
}
constexpr bool SuspendStops(uint8_t count_after) {
  return static_cast<int8_t>(count_after) > 0;
}
constexpr bool ResumeWakes(uint8_t previous) {
  return static_cast<int8_t>(previous) > 0;
}

// Port 579: a wait for all may not name one object twice (by any handle): STATUS_INVALID_PARAMETER_MIX. O(n^2) over at
// most 64 objects (the console's MAXIMUM_WAIT_OBJECTS).
inline bool HasDuplicatePointer(const void *const *objects, size_t count) {
  for (size_t i = 0; i < count; ++i)
    for (size_t j = i + 1; j < count; ++j)
      if (objects[i] == objects[j])
        return true;
  return false;
}
constexpr size_t kMaxWaitObjects = 64;

// Port 580: NtQueryVirtualMemory reports the page holding the queried address.
constexpr uint32_t PageBase(uint32_t address, uint32_t page_size) {
  return page_size ? address & ~(page_size - 1u) : address;
}

// Port 584: the bytes of a XEX title update's header delta list. Upstream v0.13.0 (1ee4530): the whole list, up to the
// descriptor's size (from its first entry, at info_offset in it) and never past the patch's header; the base took the
// first entry's compressed length + 12, so a header patch of several entries was applied in part. 0: none fits.
constexpr size_t XexHeaderPatchLength(uint32_t descriptor_size, size_t info_offset, size_t bytes_to_header_end,
                                      uint32_t first_compressed_len, bool whole_list) {
  constexpr size_t kEntryHeader = 12;
  if (bytes_to_header_end < kEntryHeader)
    return 0;
  if (!whole_list) {
    const size_t first = size_t(first_compressed_len) + kEntryHeader;
    return first <= bytes_to_header_end ? first : bytes_to_header_end;
  }
  if (descriptor_size < info_offset + kEntryHeader)
    return 0;
  const size_t list = size_t(descriptor_size) - info_offset;
  return list < bytes_to_header_end ? list : bytes_to_header_end;
}

// Port 584: one delta entry lies wholly in its patch and its target (and source) in the buffer it patches. kind: the
// entry's compressed length (0 zero fill, 1 copy, else an LZX delta of that many bytes after its 12-byte header).
constexpr bool DeltaEntryFits(size_t entry_offset, size_t patch_len, uint32_t old_addr, uint32_t new_addr,
                              uint32_t length, uint32_t compressed_len, size_t dest_size) {
  constexpr size_t kEntryHeader = 12;
  if (entry_offset > patch_len || patch_len - entry_offset < kEntryHeader)
    return false;
  if (compressed_len > 1 && patch_len - entry_offset - kEntryHeader < compressed_len)
    return false;
  if (uint64_t(new_addr) + length > dest_size)
    return false;
  if (compressed_len >= 1 && uint64_t(old_addr) + length > dest_size)
    return false;
  return true;
}

}  // namespace rex::kernel_exact
