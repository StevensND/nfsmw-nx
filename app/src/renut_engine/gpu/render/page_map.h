/**
 * @file    gpu/render/page_map.h
 * @brief   Port 1435 (host code round, 2026-12-27): a small table from a guest memory page (a fetch constant's base address
 *          in 4 KB pages) to a pointer: render/textures.cpp's last resolve destination and depth words of each page, asked at
 *          every texture bind and resolve. Checked against std::unordered_map by tools/tests/page_map_test.cpp.
 *
 * One flat array, open addressing, at most half full: an answer reads one cache line (a miss mostly too), where the
 * unordered_map divided by its bucket count and followed two pointers. Entries leave only by their value (a texture that
 * goes), which is rare and rebuilds the array in place.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>

namespace renut::gpu {

template <typename T>
class PageMap {
 public:
  bool empty() const { return count_ == 0; }
  size_t size() const { return count_; }

  // The page's value, or null. Valid until the next entry is made or erased.
  [[gnu::always_inline]] T *find(uint32_t page) {
    if (!count_)
      return nullptr;
    for (uint32_t i = Home(page);; i = (i + 1) & mask_) {
      Entry &e = entries_[i];
      if (e.page == page)
        return &e.value;
      if (e.page == kNone)
        return nullptr;
    }
  }

  // The page's value, made (T{}) when there is none.
  T &operator[](uint32_t page) {
    if (T *value = find(page)) [[likely]]
      return *value;
    return Add(page);
  }

  // The value of the first entry at or after place 'at', which moves past it; null at the table's end, 'at' its start again.
  // (Port 2024: a few entries looked at each frame. Entries may come and go between two calls.)
  T *next(uint32_t &at) {
    while (count_ && at <= mask_)
      if (Entry &e = entries_[at++]; e.page != kNone)
        return &e.value;
    at = 0;
    return nullptr;
  }

  // The entries whose value is 'value' go; how many.
  [[gnu::noinline]] size_t erase_value(const T &value) {
    size_t gone = 0;
    for (uint32_t i = 0; count_ && i <= mask_; ++i)
      gone += entries_[i].page != kNone && entries_[i].value == value;
    if (gone) {
      std::unique_ptr<Entry[]> old = std::move(entries_);
      const uint32_t slots = mask_ + 1;
      entries_ = std::make_unique<Entry[]>(slots);
      count_ = 0;
      for (uint32_t i = 0; i < slots; ++i)
        if (old[i].page != kNone && !(old[i].value == value))
          Place(old[i]);
    }
    return gone;
  }

  // Whether every entry is found where it stands (no page twice), the count is right and an empty place ends each search
  // (renut_memo_check, render/memo_check.h).
  [[gnu::noinline, gnu::cold]] bool sound() {
    uint32_t used = 0;
    for (uint32_t i = 0; entries_ && i <= mask_; ++i) {
      if (entries_[i].page == kNone)
        continue;
      ++used;
      if (count_ && find(entries_[i].page) != &entries_[i].value)
        return false;
    }
    return used == count_ && (!entries_ || used <= mask_);
  }

 private:
  static constexpr uint32_t kNone = UINT32_MAX;  // (a page has at most 20 bits)
  struct Entry {
    uint32_t page = kNone;
    T value{};
  };
  uint32_t Home(uint32_t page) const { return ((page * 0x9E3779B1u) >> 12) & mask_; }
  void Place(const Entry &e) {
    uint32_t i = Home(e.page);
    while (entries_[i].page != kNone)
      i = (i + 1) & mask_;
    entries_[i] = e;
    ++count_;
  }
  [[gnu::noinline]] T &Add(uint32_t page) {
    if (!entries_ || (count_ + 1) * 2 > mask_ + 1) {
      std::unique_ptr<Entry[]> old = std::move(entries_);
      const uint32_t slots = old ? mask_ + 1 : 0;
      mask_ = (slots ? slots * 2 : 64u) - 1;
      entries_ = std::make_unique<Entry[]>(mask_ + 1);
      count_ = 0;
      for (uint32_t i = 0; i < slots; ++i)
        if (old[i].page != kNone)
          Place(old[i]);
    }
    Place(Entry{page, T{}});
    return *find(page);
  }

  std::unique_ptr<Entry[]> entries_;
  uint32_t mask_ = 0, count_ = 0;
};

}  // namespace renut::gpu
