// Port 1147 (the idea from tekken6-nx, clairesilvy's 2.1.0, 2026-12-26; renut_dksh_write_behind): the DKSH cache's new records wait here,
// readable, until the cache's own thread has written them. Pure: tools/tests/dksh_write_queue_test.cpp.
//
// Three locks, never two of them taken in the other order (the peer took the index's inside the file's in one function and the
// file's inside the index's in another, which can stop both threads for good at a save):
//   write_turn   one batch at a time, whole: the cache's thread and a save. Outermost; no lookup or store takes it.
//   mutex        the index and this queue. Never held across a read or write of the card by the functions here.
//   file_mutex   the file handle and 'end'. Alone here (a locked lookup takes it inside 'mutex').
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <utility>
#include <vector>

namespace banjo::renut_gpu {

class DkshWriteQueue {
 public:
  using Bytes = std::shared_ptr<const std::vector<uint8_t>>;
  // Past this much waiting (a card that has stopped answering) a store writes its record itself, as before.
  static constexpr size_t kMostBytes = 16u << 20;

  // All under the cache's index lock.
  bool Add(uint64_t key, const std::vector<uint8_t> &dksh) {
    if (bytes_ + dksh.size() > kMostBytes)
      return false;
    if (waiting_.emplace(key, std::make_shared<const std::vector<uint8_t>>(dksh)).second) {
      order_.push_back(key);
      bytes_ += dksh.size();
    }
    return true;
  }
  bool Has(uint64_t key) const { return !waiting_.empty() && waiting_.count(key) != 0; }
  Bytes Find(uint64_t key) const {
    if (waiting_.empty())
      return nullptr;
    const auto it = waiting_.find(key);
    return it == waiting_.end() ? nullptr : it->second;
  }
  // The records waiting now, in the order they were made; they stay readable until Done.
  std::vector<std::pair<uint64_t, Bytes>> Waiting() const {
    std::vector<std::pair<uint64_t, Bytes>> out;
    out.reserve(order_.size());
    for (const uint64_t key : order_)
      out.emplace_back(key, waiting_.at(key));
    return out;
  }
  // The first 'count' of them are in the file, or given up.
  void Done(size_t count) {
    count = count < order_.size() ? count : order_.size();
    for (size_t i = 0; i < count; ++i) {
      const auto it = waiting_.find(order_[i]);
      bytes_ -= it->second->size();
      waiting_.erase(it);
    }
    order_.erase(order_.begin(), order_.begin() + ptrdiff_t(count));
  }
  size_t Count() const { return order_.size(); }
  size_t BytesWaiting() const { return bytes_; }

 private:
  std::unordered_map<uint64_t, Bytes> waiting_;
  std::vector<uint64_t> order_;
  size_t bytes_ = 0;
};

// The records waiting in c.waiting to the end of c.file, in one write, then into c.index (their DKSH's offset and size). Returns how
// many were written. A write that fails ends the writing (c.read_only, as a store's own): the records are given up, and what of them
// reached the file is after c.end, where the next start drops it. Cache: the fields of DkshCache used here.
template <class Cache>
size_t WriteWaitingRecords(Cache &c) {
  std::lock_guard<std::mutex> turn(c.write_turn);
  std::vector<std::pair<uint64_t, DkshWriteQueue::Bytes>> batch;
  bool give_up = false;
  {
    std::lock_guard<std::mutex> lock(c.mutex);
    batch = c.waiting.Waiting();
    give_up = !c.file || c.read_only;
  }
  if (batch.empty())
    return 0;
  std::vector<uint8_t> bytes;
  std::vector<size_t> at(batch.size());
  if (!give_up) {
    size_t total = 0;
    for (const auto &[key, dksh] : batch)
      total += 12 + dksh->size();
    bytes.resize(total);
    size_t pos = 0;
    for (size_t i = 0; i < batch.size(); ++i) {
      const uint64_t key = batch[i].first;
      const std::vector<uint8_t> &dksh = *batch[i].second;
      const uint32_t size = uint32_t(dksh.size());
      std::memcpy(bytes.data() + pos, &key, sizeof(key));
      std::memcpy(bytes.data() + pos + 8, &size, sizeof(size));
      std::memcpy(bytes.data() + pos + 12, dksh.data(), dksh.size());
      at[i] = pos + 12;
      pos += 12 + dksh.size();
    }
  }
  long begin = 0;
  bool written = false;
  if (!give_up) {
    std::lock_guard<std::mutex> file_lock(c.file_mutex);
    begin = c.end;
    written = std::fseek(c.file, begin, SEEK_SET) == 0 &&
              std::fwrite(bytes.data(), 1, bytes.size(), c.file) == bytes.size() && std::fflush(c.file) == 0;
    if (written)
      c.end += long(bytes.size());
  }
  std::lock_guard<std::mutex> lock(c.mutex);
  if (written) {
    for (size_t i = 0; i < batch.size(); ++i)
      c.index[batch[i].first] = {begin + long(at[i]), uint32_t(batch[i].second->size())};
    c.added += batch.size();
  } else {
    c.read_only = true;
  }
  c.waiting.Done(batch.size());
  return written ? batch.size() : 0;
}

}  // namespace banjo::renut_gpu
