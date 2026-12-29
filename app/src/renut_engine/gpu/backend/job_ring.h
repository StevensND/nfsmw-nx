// Port 1443 (host code round, 2026-12-27): the ring cleaner's queue (backend/video.cpp, RingCleaner): first in, first out,
// in one block that is kept. It was a std::deque: a block of 512 bytes allocated and freed for every six jobs, a few a
// kick, and its code for that inside the functions that queue and take. The callers lock.
#pragma once

#include <cstdint>
#include <memory>
#include <type_traits>
#include <utility>

namespace renut::gpu {

template <typename T>
class JobRing {
public:
  bool empty() const { return head_ == tail_; }
  uint32_t size() const { return tail_ - head_; }
  const T &front() const { return at_[head_ & (room_ - 1)]; }
  void push_back(T &&job) {
    if (size() == room_) [[unlikely]]
      Grow();
    at_[tail_++ & (room_ - 1)] = std::move(job);
  }
  // The first job, out of the queue (which must hold one).
  T Take() {
    T &at = at_[head_++ & (room_ - 1)];
    if constexpr (std::is_trivially_copyable_v<T>)
      return at;
    else
      return std::exchange(at, T{});
  }

private:
  [[gnu::cold, gnu::noinline]] void Grow() {
    const uint32_t room = room_ ? room_ * 2 : 16;  // a power of two: the places wrap with the counters
    std::unique_ptr<T[]> at(new T[room]());
    const uint32_t n = size();
    for (uint32_t i = 0; i < n; ++i)
      at[i] = std::move(at_[(head_ + i) & (room_ - 1)]);
    at_ = std::move(at);
    room_ = room;
    head_ = 0;
    tail_ = n;
  }

  std::unique_ptr<T[]> at_;
  uint32_t room_ = 0, head_ = 0, tail_ = 0;
};

}  // namespace renut::gpu
