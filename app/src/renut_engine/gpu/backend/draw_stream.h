// Port 1630 (host code round 2, 2026-12-27): the usual draws' own way from the drawing thread to the render thread: one ring of
// bytes, their records behind each other in the order the draws were made (backend/queued.cpp QueueStreamDraw writes one,
// RunStreamDraw reads it). Before, each took a pooled capture (three lines of the record, a buffer of its own on the heap, the
// pool's lists on both sides, its give-back and the batches' lock).
//
//  - One writer at a time (the chain's lock) and one reader, which takes the records in the order they were written: the
//    render thread's ring gives them in that order, so the place it has read up to is all it says of them (Done). A record
//    read out of its turn (while the renderer stops, a push is run by the thread that makes it, perhaps before older ones
//    have been drawn) is not counted, nor any after it: the ring fills up and the draws take captures.
//  - The writer never waits: with less than kMost bytes free Begin gives no place, and the draw takes a pooled capture as
//    before. A record never comes before the reader's place, so nothing not yet read is written over.
//  - Positions only grow (64 bits). Port 1633: they lie in laps from the ring's first byte on: a new lap begins as soon as the reader has
//    read the first kFresh bytes of the lap in hand, not when the ring's end is reached. While the reader keeps up the records stay
//    in the same ~100 KB, which the caches hold (before, they walked through all 2 MB of it, as much as the whole L2, 180 KB further
//    each frame, and pushed everybody's lines out). The rest of the ring is for a reader that is far behind: where the lap before is
//    not read yet, the writer goes on behind that lap's end (the positions between are left out). No record is cut in two.
//  - The lines the next record will take are made this core's own ahead without being read from memory (dc zva: they are
//    ordinary heap memory, all free, and every byte of a record is written before it is read).
//  - Port 1631: a second one, of larger records, for the Begin*Vertices draws' device images (kMostBytes; without the lines made
//    ready: an image writes other lines than its first). There a record is begun at the game's Begin and committed at its flush.
//  - Port 1817 (2026-12-27; renut_direct with held draws): the reader is the drawing thread itself, which reads a row of records at a time. It
//    says so behind each row (RowDone), and the next record that looks lies at the ring's first byte again when nothing is unread: the rows
//    follow each other in the same few KB (8 a row in Katamari's hub, where the laps went through 110 KB, two frames' records), which the
//    first cache or at least the second still has: a store that lets go of a lock behind a record waits until the record's lines are there.
//  - Port 1870 (2026-12-28; renut_direct with held draws): with such rows no line is made ready ahead (kNone). The lines of the few KB are this
//    core's own already, and a line that is zeroed first goes through the store queue twice.
// tools/tests/draw_stream_test.cpp drives this class from two threads.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>

#include "renut_engine/gpu/backend/load_word.h"

namespace renut::gpu {

// Port 1637 (host code round 2, 2026-12-27): 'Owner': words of whoever writes the records (its lock, what each record needs), 'owner', on the one
// line of the ring that every record touches: 32 bytes of it are free.
struct NoOwner {};
// The draws that found no place, the laps begun and the longest one's bytes (DrawStreamOf::TakeCounts).
struct StreamCounts {
  uint64_t full, laps, longest;
};
// When a ring's next lines are made ready: where a record begins (port 1639), behind the push (port 1636), before it, or not at all (port 1870).
// Port 1872: kAsk: where a record begins, its own lines, by a hint (AskLines).
enum class StreamReadyWhen : uint8_t { kStart, kBehind, kBefore, kNone, kAsk };
// Port 1817: whether a new lap begins where nothing is unread, and which records look for that: those whose writer asks RowEnded, or each one.
enum class StreamRows : uint8_t { kNone, kTold, kEach };
template <uint64_t kMostBytes, uint64_t kAheadBytes, typename Owner = NoOwner>
class DrawStreamOf {
public:
  static constexpr uint64_t kLine = 64;
  static constexpr uint64_t kMost = kMostBytes;    // the most a record takes, and the least that is free when one is begun
  static constexpr uint64_t kAhead = kAheadBytes;  // the lines made ready for the next record (0: none)
  static constexpr uint64_t kTell = 16 * 1024;  // how much the reader takes before it says so (its line stays its own)
  static constexpr uint64_t kLeast = 8 * kTell;
  // Port 1633: a new lap when so much of this one has been read: a record's room, and what the reader may have read without
  // telling: with less, a writer that finds no room might wait for word from a reader that has nothing more to read. And how far
  // the writer goes before it looks again whether it may begin one.
  static constexpr uint64_t kFresh = kMost + kTell, kStep = 2 * kMost;
  static_assert(kMost % kLine == 0 && kMost * 2 <= kLeast && kFresh + kMost <= kLeast && (kAhead == 0 || kAhead == 8 * kLine));
  // Port 1639: how far behind the place of the record begun now the lines are ready: this one's and the next one's.
  static constexpr uint64_t kWindow = 2 * kAhead;
  static_assert(kWindow <= kMost);  // (Here has said that kMost bytes are free)
  using ReadyWhen = StreamReadyWhen;

  DrawStreamOf() = default;
  DrawStreamOf(const DrawStreamOf &) = delete;
  DrawStreamOf &operator=(const DrawStreamOf &) = delete;
  // (No destructor: the ring is there for the program's life. The render thread may still read it as the program ends.)

  // The writer's, and under its lock: the ring's memory, once ('bytes' rounded down to a power of two; false: none).
  bool Make(uint64_t bytes) {
    if (base_)
      return true;
    if (bytes < kLeast)
      return false;
    uint64_t size = kLeast;
    while (size * 2 <= bytes)
      size *= 2;
    base_ = static_cast<uint8_t *>(::operator new(size_t(size), std::align_val_t(kLine), std::nothrow));
    if (!base_)
      return false;
    size_ = size;
    origin_ = reinterpret_cast<uintptr_t>(base_);
    zero_ahead_ = LineZeroIs64();
    return true;
  }
  // Whether records are begun from now on (off: Begin gives no place; what was written is still read). 'early': a new lap as soon as
  // it may begin (port 1633), else only when this one has no room left.
  // 'when': the lines of the next records are made ready by ReadyWindow (port 1639), Ready (port 1636) or Commit, or by nobody.
  void Use(bool on, bool early = true, ReadyWhen when = ReadyWhen::kStart, StreamRows rows = StreamRows::kNone) {
    on_ = on && base_;
    early_ = early;
    if (rows != rows_)  // (the next record looks: one look goes a long way without rows)
      room_ = 0;
    rows_ = rows;
    when_ = when;
    if (!on_)
      room_ = 0;
  }

  // The place of the next record, kMost bytes free; null: none (off, or the reader is too far behind).
  [[gnu::always_inline]] inline uint8_t *Begin() {
    if (uint8_t *const at = Here()) [[likely]]
      return at;
    return More();
  }
  // Begin in its two halves (port 1633: what the drawing thread has noted of its last records' places is no good any more once More
  // has given room). Here: the place when no look is needed, else null.
  [[gnu::always_inline]] inline uint8_t *Here() const {
    return head_ + kMost <= room_ ? Address(head_) : nullptr;
  }
  // The record begun last and not committed yet (port 1637).
  [[gnu::always_inline]] inline uint8_t *Begun() const { return Address(head_); }
  // Port 1873 (host code round, 2026-12-28): with held rows nearly every look is a row's first record with nothing unread: MoreRoom's answer for that in one
  // piece (it went through seven lines of code, for each ring, at every row: cold ones by then). Else MoreRoom as it was.
  [[gnu::noinline]] uint8_t *More() {
    if (rows_ != StreamRows::kNone && on_ && head_ != lap_) [[likely]] {
      row_ended_.store(false, std::memory_order_relaxed);  // (before the look, as there)
      if (done_.load(std::memory_order_acquire) == head_) [[likely]] {
        static_assert(kMost + kStep <= kLeast);  // (the lap's end is never nearer than that)
        const uint64_t head = head_, lap = head - lap_;
        before_ = lap;
        lap_ = head;
        origin_ = reinterpret_cast<uintptr_t>(base_) - uintptr_t(head);
        ready_ = uint32_t(head);
        room_ = head + kMost + (rows_ == StreamRows::kEach ? 0 : kStep);
        ++laps_;
        longest_ = lap > longest_ ? lap : longest_;
        return base_;
      }
    }
    return MoreOther();
  }
  // Port 1817: the reader has ended a row since the last look for room: More, not Here. (On the line that every record touches.)
  [[gnu::always_inline]] inline bool RowEnded() const { return LoadWord(row_ended_); }
  // Port 1817: the next record looks for room, with 'rows' as given (a ring whose Use is not called at every frame).
  void LookNext(StreamRows rows) {
    rows_ = rows;
    if (rows != StreamRows::kNone)
      room_ = 0;
  }
  // The position behind a record of 'bytes' (at most kMost) begun now.
  [[gnu::always_inline]] inline uint64_t EndOf(uint64_t bytes) const { return (head_ + bytes + kLine - 1) & ~(kLine - 1); }
  // The record begun last ends at 'end' (EndOf): the next one starts there.
  [[gnu::always_inline]] inline void Commit(uint64_t end) {
    head_ = end;
    if (kAhead != 0 && when_ == ReadyWhen::kBefore) [[unlikely]]
      ReadyAt(end);
  }
  // Whether ReadyWindow does anything (port 1870: one look for a ring that has its lines from the row before).
  [[gnu::always_inline]] inline bool WantsWindow() const { return when_ == ReadyWhen::kStart; }
  // Port 1639 (host code round 2, 2026-12-27): the same lines asked for where a record begins, before anything of it is written: its own as far as
  // they are not ready yet, and those behind it, to 'kWindow' from its start. Behind the push (port 1636) the unlock was what waited until
  // they were this core's: a store that lets go is through only when every store before it is (two in five of a plain draw's samples in a
  // level). Here they have the draw's own reads to be through in. Most draws ask for as many lines as the one before has taken, not for eight.
  // Behind Begin or Here (kMost bytes are free from the place on) and under the writer's lock. 'ready_' only saves work: no line before the
  // record's own first one is ever touched, whatever it says.
  [[gnu::always_inline]] inline void ReadyWindow() {
    if constexpr (kAhead != 0) {
      if (when_ != ReadyWhen::kStart || !zero_ahead_) [[unlikely]]
        return;
      const uint32_t head = uint32_t(head_);
      uint32_t ready = ready_ - head;
      if (ready > kWindow) [[unlikely]]  // (the record before went past them)
        ready = 0;
      ready_ = head + uint32_t(kWindow);
      ZeroLines(Address(head_ + ready), Address(head_ + kWindow));
    }
  }
  // The lines behind 'end', where the next record will be, made this core's own. Port 1636: after the record has been told of, under the same
  // hold of the lock: whoever tells the reader with an exclusive store waits until the stores before it are through.
  [[gnu::always_inline]] inline void Ready(uint64_t end) {
    if (kAhead != 0 && when_ == ReadyWhen::kBehind) [[unlikely]]
      ReadyAt(end);
  }
  // Port 1639: the first 'bytes' of the next record asked for for writing, long before it is begun: a hint, so without the lock (another thread's
  // record in between: the wrong lines are asked for).
  [[gnu::always_inline]] inline void AskNext(uint64_t bytes) const {
    const uintptr_t at = __atomic_load_n(&origin_, __ATOMIC_RELAXED) + uintptr_t(__atomic_load_n(&head_, __ATOMIC_RELAXED));
    for (uint64_t i = 0; i < bytes; i += kLine)
      __builtin_prefetch(reinterpret_cast<const void *>(at + uintptr_t(i)), 1);
  }
  // Port 1872 (host code round, 2026-12-28): the lines of the record that begins at 'at' (Here, More) asked for for writing, before the draw's looks: a
  // ring whose rows begin at its start again has them in the second cache, and the store that lets the lock go at the draw's end held every load
  // behind it until the record's stores had them one after the other. As many as a usual draw's record takes; past its end they are the next one's.
  static constexpr uint64_t kAsked = 11 * kLine;
  [[gnu::always_inline]] inline bool AsksLines() const { return when_ == ReadyWhen::kAsk; }
  [[gnu::always_inline]] static inline void AskLines(const uint8_t *at) {
    static_assert(kAhead == 0 || kAsked <= kMost);
    for (uint64_t i = 0; i < kAsked; i += kLine)
      __builtin_prefetch(at + i, 1);
  }
  // Port 1639: whether a line of a record that is written whole may be made this core's own without being read from memory first (OwnLine).
  [[gnu::always_inline]] inline bool OwnsLines() const { return zero_ahead_ && when_ == ReadyWhen::kStart; }
  [[gnu::always_inline]] static inline void OwnLine(uint8_t *line) { ZeroLines(line, line + kLine); }
  // The address of a byte written since the last More, from its address' low half (the ring is far smaller than 4 GB).
  const uint8_t *Written(uint32_t low) const { return base_ + uint32_t(low - uint32_t(reinterpret_cast<uintptr_t>(base_))); }

  // The reader's: the record 'number' (they are numbered from 1 on, one by one), which ends at 'end', has been read for the last
  // time, and so has every one before it.
  [[gnu::always_inline]] inline void Done(uint32_t number, uint64_t end) {
    if (number != read_ + 1) [[unlikely]]
      return;  // (out of its turn)
    read_ = number;
    read_end_ = uint32_t(end);  // (port 1817: both words in one store)
    if (end - done_.load(std::memory_order_relaxed) >= kTell) [[unlikely]]
      done_.store(end, std::memory_order_release);
  }
  // Port 1817: the reader's: it has nothing more to read for now. What it has read is told as it is, not a kTell at a time.
  void RowDone() {
    if (read_end_ == row_end_)
      return;  // (no record of this ring since the last row)
    row_end_ = read_end_;
    const uint64_t done = done_.load(std::memory_order_relaxed);  // (never past the last record's end, nor the ring's length before it)
    if (const uint32_t more = read_end_ - uint32_t(done)) [[likely]]
      done_.store(done + more, std::memory_order_release);
    row_ended_.store(true, std::memory_order_relaxed);
  }

  uint64_t size() const { return size_; }
  uint64_t head() const { return head_; }
  using Counts = StreamCounts;
  // Since the last call (the writer's, under its lock).
  Counts TakeCounts() {
    const Counts c{full_, laps_, longest_};
    full_ = laps_ = longest_ = 0;
    return c;
  }

private:
  // Where a position's byte is: its place in the lap in hand. (Port 1637: 'origin_' is base_ - lap_, the only one of the two a record needs.)
  [[gnu::always_inline]] inline uint8_t *Address(uint64_t position) const { return reinterpret_cast<uint8_t *>(origin_ + uintptr_t(position)); }
  // How far the lap in hand may go. A byte of it lies where the lap before had the one 'before_' positions earlier, which must have
  // been read; behind that lap's end, or once the reader is in this lap itself, every older one is read: to the ring's end.
  [[gnu::cold, gnu::noinline]] uint8_t *MoreOther() { return MoreRoom() ? Address(head_) : nullptr; }
  uint64_t Limit(uint64_t done) const {
    const uint64_t end = lap_ + size_;
    return done >= lap_ || head_ >= lap_ + before_ || done + before_ >= end ? end : done + before_;
  }
  bool MoreRoom() {
    if (!on_)
      return false;
    row_ended_.store(false, std::memory_order_relaxed);  // (before the look: told once more in between, it is looked for once more)
    const uint64_t done = done_.load(std::memory_order_acquire);  // (the reader's last look at those bytes is before this)
    // Port 1817: nothing is unread (and the record goes at the lap's start already if none was written since).
    const bool none = rows_ != StreamRows::kNone && done == head_ && head_ != lap_;
    if (none || (done >= lap_ + kFresh && (early_ || Limit(done) < head_ + kMost))) {
      before_ = head_ - lap_;
      lap_ = head_;
      origin_ = reinterpret_cast<uintptr_t>(base_) - uintptr_t(lap_);
      ready_ = uint32_t(head_);  // (the same positions are other lines now)
      ++laps_;
      longest_ = before_ > longest_ ? before_ : longest_;
    }
    if (Limit(done) < head_ + kMost && done < lap_ && before_ + kMost <= size_ && head_ < lap_ + before_)
      head_ = lap_ + before_;  // (over what is not read of the lap before)
    const uint64_t limit = Limit(done), step = head_ + kMost + (rows_ == StreamRows::kEach ? 0 : kStep);
    room_ = limit < step ? limit : step;
    if (head_ + kMost <= room_)
      return true;
    ++full_;
    return false;
  }
  [[gnu::always_inline]] inline void ReadyAt(uint64_t end) {
    if constexpr (kAhead != 0) {
      if (zero_ahead_ && end + kAhead <= room_) [[likely]]
        ZeroLines(Address(end), Address(end + kAhead));
    }
  }
  static bool LineZeroIs64() {
#if defined(__SWITCH__) && defined(__aarch64__)
    uint64_t id;
    __asm__ volatile("mrs %0, dczid_el0" : "=r"(id));
    return (id & 0x1F) == 4;  // (allowed, 64 bytes a time)
#elif defined(RENUT_DRAW_STREAM_TEST)
    return true;
#else
    return false;
#endif
  }
  [[gnu::always_inline]] static inline void ZeroLines([[maybe_unused]] uint8_t *at, [[maybe_unused]] uint8_t *end) {
#if defined(__SWITCH__) && defined(__aarch64__)
    for (; at != end; at += kLine)
      __asm__ volatile("dc zva, %1" : "=m"(*reinterpret_cast<uint8_t(*)[kLine]>(at)) : "r"(at));
#elif defined(RENUT_DRAW_STREAM_TEST)  // (tools/tests: the same bytes are written over, so that a line that is not free shows)
    std::memset(at, 0, size_t(end - at));
#endif
  }

public:
  // The writer's line: all that a record reads or writes of the ring (port 1637: with its owner's words).
  alignas(64) Owner owner;

private:
  uintptr_t origin_ = 0;  // the address of position 0, were it in the lap in hand
  uint64_t head_ = 0;     // where the next record begins
  uint64_t room_ = 0;     // the position no record may go past, as last looked up (0: look first)
  bool zero_ahead_ = false;
  ReadyWhen when_ = ReadyWhen::kStart;

public:
  bool marked = false;  // its owner's

private:
  std::atomic<bool> row_ended_{false};  // port 1817, written by the reader too
  uint32_t ready_ = 0;  // port 1639: the lines before this position (its low half) are ready, if it is behind head_

private:
  // What a new look for room needs, and the 10 s report's, seldom written.
  alignas(64) uint8_t *base_ = nullptr;
  uint64_t lap_ = 0;  // the position at 'base_'
  uint64_t size_ = 0;
  uint64_t before_ = 0;  // the length of the lap before
  uint64_t full_ = 0, laps_ = 0, longest_ = 0;
  bool on_ = false;
  bool early_ = true;
  StreamRows rows_ = StreamRows::kNone;
  // The reader's line: the position up to which the records are read, told a kTell at a time ('done_': all the writer reads
  // of this line), and itself.
  alignas(64) std::atomic<uint64_t> done_{0};
  uint32_t read_ = 0;      // the last record's number,
  uint32_t read_end_ = 0;  // its end's low half (port 1817),
  uint32_t row_end_ = 0;   // and that as the last row ended
};
template <typename Owner>
using DrawStreamWith = DrawStreamOf<32 * 1024, 512, Owner>;  // (port 1632: the largest delta and up to 19 KB of a draw's own vertices)
template <typename Owner>
using ImageStreamWith = DrawStreamOf<32 * 1024, 0, Owner>;
using DrawStream = DrawStreamWith<NoOwner>;
using ImageStream = ImageStreamWith<NoOwner>;

}  // namespace renut::gpu
