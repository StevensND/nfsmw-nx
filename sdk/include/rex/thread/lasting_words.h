/**
 * Port 1670 (host code round 2, 2026-12-27; idea 7700): small objects that stay what they are for the program's whole life, so that
 * a thread may come with an address it read a moment ago without a lock, a count or a word to whoever gives the object up.
 *
 * A game's kernel imports reach a semaphore's word through a table of addresses by handle (rex/system/util/handle_words.h).
 * Between the look at the table and the change of the word the handle may be closed and the semaphore destroyed. The memory
 * of a word made here is never given back and never becomes another's: the late thread finds the word it meant, marked as
 * given up, and is refused. So neither side waits for the other or tells it anything.
 *
 * What that costs is memory: 64 bytes (a cache line, so no two words are written on one) for every object ever made, at most
 * kMost of them; past that Make() says no and the caller makes its object as it did before, which then is not reached that way.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <new>
#include <utility>

namespace rex::thread {

template <typename Word, uint32_t kMost = 8192>
class LastingWords {
 public:
  static constexpr size_t kStride = 64;
  static constexpr uint32_t kChunk = 64;  // words made room for at a time
  static_assert(sizeof(Word) <= kStride && alignof(Word) <= kStride && kMost % kChunk == 0);

  // null: there is no more room.
  template <typename... Args>
  static Word* Make(Args&&... args) {
    void* const at = Room();
    return at ? new (at) Word(std::forward<Args>(args)...) : nullptr;
  }

 private:
  [[gnu::cold, gnu::noinline]] static void* Room() {
    static std::mutex guard;
    static unsigned char* chunk = nullptr;
    static uint32_t made = 0;
    std::lock_guard<std::mutex> lock(guard);
    if (made == kMost) return nullptr;
    if (made % kChunk == 0) {
      void* const more = ::operator new(kStride * kChunk, std::align_val_t(kStride), std::nothrow);
      if (!more) return nullptr;
      chunk = static_cast<unsigned char*>(more);
    }
    return chunk + kStride * (made++ % kChunk);
  }
};

}  // namespace rex::thread
