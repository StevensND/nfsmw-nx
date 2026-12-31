// Port 1017 (torchlight-nx's nfsmw-sdk.patch, rewritten, 2026-12-26): the read cache by blocks (masseffect_io_cache_mb), with
// the lock let go while the card is read, a block size to choose, and reads ahead made by another thread. No platform code
// here: the reads are the caller's (devices/host_path_file.cpp). Tested by tools/tests/block_read_cache_test.cpp.
#pragma once

#include <algorithm>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <list>
#include <mutex>
#include <new>
#include <optional>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace rex::filesystem {

class BlockReadCache {
 public:
  struct Stats {
    uint64_t hits = 0, misses = 0, bytes_served = 0, bytes_read = 0, evicted = 0;
    uint64_t ahead_stored = 0, ahead_used = 0, ahead_waited = 0, ahead_taken_back = 0;
    uint64_t blocks = 0, bytes = 0;
    bool no_memory = false;
  };
  struct Ahead {
    uint32_t id = 0;
    uint64_t block = 0;
  };

  // Before the first read, once.
  void Configure(size_t limit_bytes, size_t block_bytes, uint32_t blocks_ahead) {
    limit_ = limit_bytes;
    block_ = std::max<size_t>(block_bytes, 1);
    ahead_ = blocks_ahead;
  }
  size_t block_bytes() const { return block_; }

  // 'out' filled from file 'id' at 'offset', the missing blocks read with 'read_at' (offset, buffer, size, *got) -> bool: a
  // short answer is not the end of the file, 0 bytes is, false is an error. False: nothing usable was done (the cache is
  // off, the request is too large for it, or the card failed), and the caller reads as without a cache. 'ahead_ok': the
  // file may be read ahead; 'wants_ahead' is set when there is something in the queue for the thread (TakeAhead).
  template <typename ReadAt>
  bool Read(uint32_t id, uint64_t offset, std::span<uint8_t> out, size_t* out_read, ReadAt&& read_at, bool ahead_ok,
            bool* wants_ahead) {
    if (!limit_ || !id || out.empty()) {
      return false;
    }
    const uint64_t first = offset / block_, last = (offset + out.size() - 1) / block_;
    if (last > UINT32_MAX || (last - first + 1) * block_ > limit_ / 2) {
      return false;  // it would throw out everything useful on its own (and a key holds 32 bits of block number)
    }
    std::unique_lock lock(mutex_);
    if (stats_.no_memory) {
      return false;
    }
    size_t copied = 0;
    bool end_of_file = false;
    std::vector<uint8_t> run;
    for (uint64_t b = first; b <= last && !end_of_file;) {
      const uint64_t key = Key(id, b);
      if (in_flight_.count(key)) {
        ++stats_.ahead_waited;  // being read ahead: wait for that read, not a second one
        arrived_.wait(lock, [&] { return !in_flight_.count(key); });
      }
      if (const auto it = blocks_.find(key); it != blocks_.end()) {
        Block& block = it->second;
        ++stats_.hits;
        lru_.splice(lru_.end(), lru_, block.place);
        if (block.ahead) {
          block.ahead = false;
          ++stats_.ahead_used;
          if (ahead_ok) QueueAhead(id, b + 1);  // the reading goes on
        }
        copied += Copy(block.data, b, offset, copied, out);
        end_of_file = block.data.size() < block_;
        ++b;
        continue;
      }
      // The run of missing blocks from here on, read in one go with the lock let go.
      uint64_t end = b;
      while (end < last && !blocks_.count(Key(id, end + 1)) && !in_flight_.count(Key(id, end + 1))) {
        ++end;
      }
      TakeBack(id, b, end);
      lock.unlock();
      size_t got = 0;
      const Outcome outcome = ReadRun(b, end, run, read_at, &got);
      lock.lock();
      if (outcome == Outcome::kNoMemory) {
        SwitchOff();
        return false;
      }
      if (outcome == Outcome::kError) {
        return false;  // nothing of a failed read is kept: a short last block would look like the end of the file
      }
      ++stats_.misses;
      stats_.bytes_read += got;
      end_of_file = outcome == Outcome::kEnd;
      for (uint64_t k = b; k <= end && size_t(k - b) * block_ < got; ++k) {
        const size_t from = size_t(k - b) * block_;
        const std::span<const uint8_t> bytes(run.data() + from, std::min(block_, got - from));
        copied += Copy(bytes, k, offset, copied, out);  // from the read, not from the table (it may be gone by now)
        if (!Store(Key(id, k), bytes, false)) {
          return false;
        }
      }
      Prune();
      if (ahead_ok && !end_of_file) QueueAhead(id, end + 1);
      b = end + 1;
    }
    stats_.bytes_served += copied;
    *out_read = copied;
    if (wants_ahead) *wants_ahead = !queue_.empty();
    return true;
  }

  // The thread that reads ahead: the next block to read, or nothing when 'stop' was asked for. FinishAhead must follow.
  std::optional<Ahead> TakeAhead() {
    std::unique_lock lock(mutex_);
    for (;;) {
      wake_.wait(lock, [&] { return stop_ || !queue_.empty(); });
      if (stop_) {
        return std::nullopt;
      }
      const Ahead a = queue_.front();
      queue_.pop_front();
      if (!stats_.no_memory && !blocks_.count(Key(a.id, a.block)) && in_flight_.insert(Key(a.id, a.block)).second) {
        return a;
      }
    }
  }
  // 'read_at' as for Read; it runs without the lock.
  template <typename ReadAt>
  void ReadAhead(const Ahead& a, std::vector<uint8_t>& buffer, ReadAt&& read_at) {
    size_t got = 0;
    const Outcome outcome = ReadRun(a.block, a.block, buffer, read_at, &got);
    {
      std::lock_guard lock(mutex_);
      in_flight_.erase(Key(a.id, a.block));
      if ((outcome == Outcome::kWhole || outcome == Outcome::kEnd) && got && !stats_.no_memory) {
        stats_.bytes_read += got;
        if (Store(Key(a.id, a.block), {buffer.data(), got}, true)) {
          ++stats_.ahead_stored;
          Prune();
        }
      }
    }
    arrived_.notify_all();
  }
  void Stop() {
    {
      std::lock_guard lock(mutex_);
      stop_ = true;
    }
    wake_.notify_all();
  }
  void WakeAhead() { wake_.notify_one(); }

  Stats ReadStats() {
    std::lock_guard lock(mutex_);
    Stats s = stats_;
    s.blocks = blocks_.size();
    s.bytes = bytes_;
    return s;
  }

 private:
  struct Block {
    std::vector<uint8_t> data;  // shorter than a block only at the end of the file
    std::list<uint64_t>::iterator place;
    bool ahead = false;  // read ahead and not asked for yet
  };
  enum class Outcome { kWhole, kEnd, kError, kNoMemory };

  static uint64_t Key(uint32_t id, uint64_t block) { return (uint64_t(id) << 32) | block; }

  template <typename ReadAt>
  Outcome ReadRun(uint64_t first, uint64_t last, std::vector<uint8_t>& run, ReadAt&& read_at, size_t* out_got) const {
    const size_t size = size_t(last - first + 1) * block_;
    try {
      run.resize(size);
    } catch (const std::bad_alloc&) {
      return Outcome::kNoMemory;
    }
    size_t got = 0;
    while (got < size) {
      size_t n = 0;
      if (!read_at(first * block_ + got, run.data() + got, size - got, &n)) {
        return Outcome::kError;
      }
      if (n == 0) {
        *out_got = got;
        return Outcome::kEnd;
      }
      got += std::min(n, size - got);
    }
    *out_got = got;
    return Outcome::kWhole;
  }

  // The part of block 'b' that the request still wants, to its place in 'out'.
  size_t Copy(std::span<const uint8_t> data, uint64_t b, uint64_t offset, size_t copied, std::span<uint8_t> out) const {
    const uint64_t start = b * block_, at = offset + copied;
    if (at < start || at - start >= data.size() || copied >= out.size()) {
      return 0;
    }
    const size_t inside = size_t(at - start), n = std::min(data.size() - inside, out.size() - copied);
    std::memcpy(out.data() + copied, data.data() + inside, n);
    return n;
  }

  // The rest with mutex_ held.
  bool Store(uint64_t key, std::span<const uint8_t> bytes, bool ahead) {
    if (blocks_.count(key)) {
      return true;  // another thread read it meanwhile: the same bytes
    }
    try {
      Block block;
      block.data.assign(bytes.begin(), bytes.end());
      block.ahead = ahead;
      block.place = lru_.insert(lru_.end(), key);
      try {
        blocks_.emplace(key, std::move(block));
      } catch (...) {
        lru_.pop_back();
        throw;
      }
      bytes_ += bytes.size();
      return true;
    } catch (const std::bad_alloc&) {
      SwitchOff();
      return false;
    }
  }
  void Prune() {
    while (bytes_ > limit_ && !lru_.empty()) {
      const auto it = blocks_.find(lru_.front());
      bytes_ -= it->second.data.size();
      blocks_.erase(it);
      lru_.pop_front();
      ++stats_.evicted;
    }
  }
  // Out of memory: the cache empties and is not tried again; the game reads from the card as without it.
  void SwitchOff() {
    stats_.no_memory = true;
    blocks_.clear();
    lru_.clear();
    queue_.clear();
    bytes_ = 0;
  }
  void QueueAhead(uint32_t id, uint64_t first) {
    constexpr size_t kMostQueued = 16;
    for (uint64_t b = first; b < first + ahead_ && b <= UINT32_MAX; ++b) {
      const uint64_t key = Key(id, b);
      if (blocks_.count(key) || in_flight_.count(key) ||
          std::any_of(queue_.begin(), queue_.end(), [&](const Ahead& a) { return a.id == id && a.block == b; })) {
        continue;
      }
      if (queue_.size() >= kMostQueued) {
        queue_.pop_front();  // the oldest is the least likely to be of use still
      }
      queue_.push_back({id, b});
    }
  }
  // A reader reads these itself: the thread need not.
  void TakeBack(uint32_t id, uint64_t first, uint64_t last) {
    stats_.ahead_taken_back +=
        std::erase_if(queue_, [&](const Ahead& a) { return a.id == id && a.block >= first && a.block <= last; });
  }

  size_t limit_ = 0, block_ = 256 * 1024;
  uint32_t ahead_ = 0;
  std::mutex mutex_;
  std::condition_variable wake_, arrived_;
  std::unordered_map<uint64_t, Block> blocks_;
  std::list<uint64_t> lru_;  // the least recently used first
  std::unordered_set<uint64_t> in_flight_;
  std::deque<Ahead> queue_;
  uint64_t bytes_ = 0;
  bool stop_ = false;
  Stats stats_;
};

}  // namespace rex::filesystem
