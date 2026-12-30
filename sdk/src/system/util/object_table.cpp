/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2020 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#include <algorithm>
#include <atomic>  // port 459
#include <cstring>

#include <chrono>
#include <thread>

#include <rex/cvar.h>
#include <rex/latched_switch.h>  // port 1178
#include <rex/thread/mutex_in_line.h>  // port 1464
#include <rex/logging.h>
#include <rex/stream.h>
#include <rex/sys_counters.h>
#include <rex/system/kernel_state.h>  // port 2054 (brazuca-nx): PeekAllowed uses it; on the PC nothing else here includes it
#include <rex/system/util/handle_words.h>  // port 1670
#include <rex/system/util/object_slot_scan.h>  // port 588
#include <rex/system/util/object_table.h>
#include <rex/system/xobject.h>
#include <rex/system/xthread.h>

#include "../global_lock_spin.h"

REXCVAR_DEFINE_INT32(global_lock_spin, 48, "Kernel",
                     "Handle-table lookups and guest-object resolution try the "
                     "global critical region this many "
                     "times (CPU yield between tries, ~1 us in total) before "
                     "blocking in the kernel. 0 = block at "
                     "once (the original behaviour)");
REXCVAR_DEFINE_BOOL(kernel_handle_lookup_own_lock, true, "Kernel",
                    "blur-nx (#56, exact): a handle lookup takes the handle "
                    "table's own lock, held only while an entry "
                    "is read or written, not the global critical region (Blur: "
                    "11,700 lookups a second, 218 of them "
                    "finding the global region taken). false: the global "
                    "critical region, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// Port 588 (ds2-nx 4a53af4, its object table of 2026-12-03; exact: the same slot, so the same handle numbers).
REXCVAR_DEFINE_BOOL(kernel_handle_scan_hint, true, "Kernel",
                    "Port 588 (ds2-nx 4a53af4, exact): a new handle's free slot is searched from where the last one was "
                    "found (a slot freed before it moves the start back), not from the table's start every time: with "
                    "thousands of live handles each new one walked all of them (ds2-nx: 6-10 ms of a 107 ms frame "
                    "while an area loads). The slot found is the same. false: the full walk, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// Port 589 (ds2-nx 4a53af4, its object table of 2026-11-27).
REXCVAR_DEFINE_BOOL(kernel_handle_release_unlocked, true, "Kernel",
                    "Port 589 (ds2-nx 4a53af4): a closed handle's object is released (its destructor run: a file's "
                    "close and write-back, an event's teardown) after the kernel's global critical region is left, not "
                    "inside it, where every other thread's kernel call waited for it (ds2-nx: a file's SD write-back "
                    "held the region up to 30 ms). The handle leaves the table under the region as before. false: "
                    "released inside the region, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(kernel_handle_lookup_spin, true, "Kernel",
                    "blur-nx (the Renut audit's #9, exact): a handle lookup "
                    "finding the handle table's own lock taken "
                    "(kernel_handle_lookup_own_lock) tries it global_lock_spin "
                    "times more, a CPU yield between tries, "
                    "before it blocks in the kernel, as the global region's "
                    "lookups did. false: it blocks at once")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// Port 401 (2026-11-30; sleeping-dogs-nx v1.0.2-1.0.3, part of its "CPU / sync" round; OFF here until a console A/B):
// a handle lookup takes no lock. Each lookup thread counts itself in one of 8 cache-line reader stripes, checks that no
// writer is active (sequentially consistent: a Dekker handshake with the writer's flag), reads the entry and retains its
// object; a writer (ScopedTableWriteLock: add, remove, resize, reset, the restore) takes table_mutex_, raises its flag
// and waits for every stripe to empty. A lookup that finds a writer active takes the locked path, as before.
// renut-ultimate's hardening: the writer's wait is bounded (256 spins, then 20 us sleeps): on Horizon a higher-priority
// writer spinning on the core of a preempted reader would never let it finish (its form spun without end).
REXCVAR_DEFINE_BOOL(kernel_handle_lookup_striped, false, "Kernel",
                    "A handle lookup takes no lock: 8 cache-line reader stripes and a writer flag, writers still "
                    "serialised on the table's lock (sleeping-dogs-nx). false: the table's own lock, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace rex::system::util {

namespace {
// Port 456 (2026-11-30; found by the review of the day's ports): kernel_handle_lookup_own_lock (bit 0) and
// kernel_handle_lookup_striped (bit 1) latched in one byte: one guarded static where port 401 had made two on every
// handle lookup, and the writer's stripe handshake only when readers use the stripes (both bits).
// Port 459: latched without a guard (a function-local static here was still a load-acquire at every lookup).
std::atomic<int8_t> g_lookup_mode{-1};
[[gnu::always_inline]] inline uint8_t LookupMode() {
  int8_t mode = g_lookup_mode.load(std::memory_order_relaxed);
  if (mode < 0) [[unlikely]] {
    mode = int8_t((REXCVAR_GET(kernel_handle_lookup_own_lock) ? 1 : 0) |
                  (REXCVAR_GET(kernel_handle_lookup_striped) ? 2 : 0));
    g_lookup_mode.store(mode, std::memory_order_relaxed);
  }
  return uint8_t(mode);
}
}  // namespace

// Game-code batch 4, idea 256: whether somebody looks at the table through Peek (its readers count themselves in the
// stripes whatever kernel_handle_lookup_striped says for the lookups). Set under the table's lock, so a writer at work
// has finished and every later one sees it and waits for the stripes.
namespace {
std::atomic<bool> g_peeked{false};
}  // namespace
bool ObjectTable::PeekAllowed() {
  auto* state = kernel_state();
  if (!state) return false;
  std::lock_guard<std::mutex> lock(state->object_table()->table_mutex_);
  g_peeked.store(true, std::memory_order_seq_cst);
  return true;
}

struct ObjectTable::ScopedTableWriteLock {
  ObjectTable &ot;
  std::unique_lock<std::mutex> lock;
  // Port 456: the handshake only with the striped readers (the only ones that touch a stripe or read writer_active_):
  // without them it was a store, eight seq_cst loads on eight lines and a store at every add, remove and resize.
  // (made after `lock`: g_peeked is set under it)
  const bool striped = LookupMode() == 3u || g_peeked.load(std::memory_order_relaxed);
  explicit ScopedTableWriteLock(ObjectTable &o) : ot(o), lock(o.table_mutex_) {
    if (!striped)
      return;
    ot.writer_active_.store(1u, std::memory_order_seq_cst);
    for (uint32_t i = 0; i < kReaderStripes; ++i) {
      uint32_t spins = 0;
      while (ot.reader_stripes_[i].count.load(std::memory_order_seq_cst) !=
             0u) {
        // Port 401: bounded, then a short sleep (a preempted reader on this core must get to run).
        if (++spins < 256) {
          CpuRelax();
        } else {
          std::this_thread::sleep_for(std::chrono::microseconds(20));
        }
      }
    }
  }
  ~ScopedTableWriteLock() {
    if (striped)
      ot.writer_active_.store(0u, std::memory_order_release);
  }
};

// Port 1670 (host code round 2, 2026-12-27; idea 7700): handle_words.h's array. One object table owns it, the first that has a
// semaphore to publish, until it is reset.
namespace {
static_assert(HandleWords::kFirstHandle == XObject::kHandleBase);
std::atomic<bool> g_handle_words_owned{false};
}  // namespace

// Port 1672: an event's word is never given back once it stands in the array; there is room for so many. Under the global region.
static bool MakeEventLast(rex::thread::EventWord &word) {
  static uint32_t made = 0;
  if (word.lasting())
    return true;
  if (made == HandleWords::kMostEvents)
    return false;
  ++made;
  word.MakeLasting();
  return true;
}

void ObjectTable::SetHandleWord(uint32_t slot, XObject *object) {
  rex::thread::SemaphoreWord *const word = object->fast_semaphore();
  rex::thread::EventWord *const event = object->fast_event();
  if (!word && !event)
    return;
  if (!owns_handle_words_ && !g_handle_words_owned.exchange(true, std::memory_order_acq_rel))
    owns_handle_words_ = true;
  const bool here = owns_handle_words_ && slot < HandleWords::kHandles;
  if (event) {  // port 1672
    if (here && MakeEventLast(*event))
      g_handle_words.entry[slot].event.store(event, std::memory_order_release);
  } else if (here && word->lasting()) {
    g_handle_words.entry[slot].semaphore.store(word, std::memory_order_release);
  } else {
    g_handle_words.semaphores_elsewhere.store(true, std::memory_order_release);
  }
}

void ObjectTable::ClearHandleWord(uint32_t slot) {
  if (owns_handle_words_ && slot < HandleWords::kHandles) {
    g_handle_words.entry[slot].semaphore.store(nullptr, std::memory_order_release);
    g_handle_words.entry[slot].event.store(nullptr, std::memory_order_release);
  }
}

void ObjectTable::PublishWord(XObject *object) {
  auto global_lock = global_critical_region_.Acquire();
  for (const X_HANDLE handle : object->handles()) {
    const uint32_t slot = GetHandleSlot(handle);
    if (slot < table_capacity_ && table_[slot].object == object)
      SetHandleWord(slot, object);
  }
}

ObjectTable::ObjectTable() {}

ObjectTable::~ObjectTable() { Reset(); }

void ObjectTable::Reset() {
  auto global_lock = global_critical_region_.Acquire();

  // blur-nx (2026-11-13, #56): the table taken out under table_mutex_, its
  // objects released after (a release may destroy an object, whose teardown may
  // look a handle up).
  ObjectTableEntry *old_table;
  uint32_t old_capacity;
  for (uint32_t slot = 0; owns_handle_words_ && slot < HandleWords::kHandles; ++slot)  // port 1670
    ClearHandleWord(slot);
  if (owns_handle_words_) {
    owns_handle_words_ = false;
    g_handle_words_owned.store(false, std::memory_order_release);
  }
  {
    ScopedTableWriteLock table_lock(*this);
    old_table = table_;
    old_capacity = table_capacity_;
    table_capacity_ = 0;
    last_free_entry_ = 0;
    scan_from_ = 0;  // port 588
    table_ = nullptr;
  }

  // Release all objects.
  for (uint32_t n = 0; n < old_capacity; n++) {
    ObjectTableEntry &entry = old_table[n];
    if (entry.object) {
      entry.object->Release();
    }
  }
  free(old_table);
}

X_STATUS ObjectTable::FindFreeSlot(uint32_t *out_slot) {
  // Find a free slot.
  // Port 588 (ds2-nx 4a53af4, kernel_handle_scan_hint): start at the hint (every slot before it, in this order, is
  // taken), with the walk's count adjusted to match; a hint that is not usable starts from last_free_entry_ as before.
  uint32_t slot = last_free_entry_;
  uint32_t scan_count = 0;
  // port 638: read once (InitOnly), not per handle
  static std::atomic<int8_t> use_hint_slot{0};  // port 1178
  const bool use_hint = ::rex::LatchedFlag(use_hint_slot, [] { return bool(REXCVAR_GET(kernel_handle_scan_hint)); });
  if (use_hint) {
    const uint32_t start = rex::system::util::ObjectSlotScanStart(scan_from_, last_free_entry_, table_capacity_);
    const uint32_t rank = rex::system::util::ObjectSlotScanRank(start, last_free_entry_, table_capacity_);
    if (rank != UINT32_MAX) {
      slot = start;
      scan_count = rank;
    }
  }
  while (scan_count < table_capacity_) {
    ObjectTableEntry &entry = table_[slot];
    if (!entry.object) {
      if (use_hint)
        scan_from_ = slot;  // port 588
      *out_slot = slot;
      return X_STATUS_SUCCESS;
    }
    scan_count++;
    slot = (slot + 1) % table_capacity_;
    if (slot == 0) {
      // Never allow 0 handles.
      scan_count++;
      slot++;
    }
  }

  // Table out of slots, expand.
  uint32_t new_table_capacity = std::max(16 * 1024u, table_capacity_ * 2);
  if (!Resize(new_table_capacity)) {
    return X_STATUS_NO_MEMORY;
  }

  // Never allow 0 handles.
  slot = ++last_free_entry_;
  *out_slot = slot;

  return X_STATUS_SUCCESS;
}

bool ObjectTable::Resize(uint32_t new_capacity) {
  uint32_t new_size = new_capacity * sizeof(ObjectTableEntry);
  uint32_t old_size = table_capacity_ * sizeof(ObjectTableEntry);
  ScopedTableWriteLock table_lock(
      *this); // blur-nx (2026-11-13, #56): realloc may move the table
  auto new_table =
      reinterpret_cast<ObjectTableEntry *>(realloc(table_, new_size));
  if (!new_table) {
    return false;
  }

  // Zero out new entries.
  if (new_size > old_size) {
    std::memset(reinterpret_cast<uint8_t *>(new_table) + old_size, 0,
                new_size - old_size);
  }

  last_free_entry_ = table_capacity_;
  scan_from_ = 0;  // port 588: the order changed
  table_capacity_ = new_capacity;
  table_ = new_table;

  return true;
}

X_STATUS ObjectTable::AddHandle(XObject *object, X_HANDLE *out_handle) {
  X_STATUS result = X_STATUS_SUCCESS;

  uint32_t handle = 0;
  {
    auto global_lock = global_critical_region_.Acquire();

    // Find a free slot.
    uint32_t slot = 0;
    result = FindFreeSlot(&slot);

    // Stash.
    if (XSUCCEEDED(result)) {
      {
        ScopedTableWriteLock table_lock(*this); // blur-nx (2026-11-13, #56)
        ObjectTableEntry &entry = table_[slot];
        entry.object = object;
        entry.handle_ref_count = 1;
      }
      SetHandleWord(slot, object);  // port 1670: a second handle of a semaphore (a new one has no word yet)
      handle = XObject::kHandleBase + (slot << 2);
      object->handles().push_back(handle);

      // Retain so long as the object is in the table.
      object->Retain();

      REXSYS_NOISY_DEBUG("Added handle:{:08X} for {}", handle,
                         typeid(*object).name());
    }
  }

  if (XSUCCEEDED(result)) {
    if (out_handle) {
      *out_handle = handle;
    }
  }

  return result;
}

X_STATUS ObjectTable::DuplicateHandle(X_HANDLE handle, X_HANDLE *out_handle) {
  X_STATUS result = X_STATUS_SUCCESS;
  handle = TranslateHandle(handle);

  XObject *object = LookupObject(handle, false);
  if (object) {
    result = AddHandle(object, out_handle);
    object->Release(); // Release the ref that LookupObject took
  } else {
    result = X_STATUS_INVALID_HANDLE;
  }

  return result;
}

X_STATUS ObjectTable::RetainHandle(X_HANDLE handle) {
  auto global_lock = global_critical_region_.Acquire();

  ObjectTableEntry *entry = LookupTable(handle);
  if (!entry) {
    return X_STATUS_INVALID_HANDLE;
  }

  entry->handle_ref_count++;
  return X_STATUS_SUCCESS;
}

X_STATUS ObjectTable::ReleaseHandle(X_HANDLE handle) {
  auto global_lock = global_critical_region_.Acquire();

  ObjectTableEntry *entry = LookupTable(handle);
  if (!entry) {
    return X_STATUS_INVALID_HANDLE;
  }

  if (--entry->handle_ref_count == 0) {
    // No more references. Remove it from the table.
    // Port 589 (kernel_handle_release_unlocked): removed under the region (the count can't be raised again between),
    // the object released after it is left. A caller that holds the region itself still releases inside it.
    static std::atomic<int8_t> release_unlocked_slot{0};  // port 1178
    const bool release_unlocked =
        ::rex::LatchedFlag(release_unlocked_slot, [] { return bool(REXCVAR_GET(kernel_handle_release_unlocked)); });
    if (!release_unlocked)
      return RemoveHandle(handle);
    XObject *released = nullptr;
    const X_STATUS result = RemoveHandleLocked(handle, &released);
    global_lock.unlock();
    if (released)
      released->Release();
    return result;
  }

  // FIXME: Return a status code telling the caller it wasn't released
  // (but not a failure code)
  return X_STATUS_SUCCESS;
}

X_STATUS ObjectTable::RemoveHandle(X_HANDLE handle) {
  // Port 589 (ds2-nx 4a53af4, kernel_handle_release_unlocked): the removal under the global region, the object released
  // once it is left. false: released inside it, as before.
  static std::atomic<int8_t> release_unlocked_slot{0};  // port 1178
  const bool release_unlocked =
      ::rex::LatchedFlag(release_unlocked_slot, [] { return bool(REXCVAR_GET(kernel_handle_release_unlocked)); });
  XObject *released = nullptr;
  X_STATUS result;
  {
    auto global_lock = global_critical_region_.Acquire();
    result = RemoveHandleLocked(handle, &released);
    if (released && !release_unlocked) {
      released->Release();
      released = nullptr;
    }
  }
  if (released)
    released->Release();
  return result;
}

X_STATUS ObjectTable::RemoveHandleLocked(X_HANDLE handle, XObject **out_release) {
  X_STATUS result = X_STATUS_SUCCESS;
  *out_release = nullptr;

  handle = TranslateHandle(handle);
  if (!handle) {
    return X_STATUS_INVALID_HANDLE;
  }

  // blur-nx (2026-11-13, #56): the global region taken before the entry is
  // found (a resize between moved it). Port 589: taken by the caller (RemoveHandle / ReleaseHandle).
  ObjectTableEntry *entry = LookupTable(handle);
  if (!entry) {
    return X_STATUS_INVALID_HANDLE;
  }

  if (entry->object) {
    auto object = entry->object;
    ClearHandleWord(GetHandleSlot(handle));  // port 1670
    {
      ScopedTableWriteLock table_lock(*this); // blur-nx (2026-11-13, #56)
      entry->object = nullptr;
    }
    // Port 588 (ds2-nx 4a53af4): a slot freed before the hint moves it back (under the global region taken above).
    scan_from_ = rex::system::util::ObjectSlotScanHintAfterFree(scan_from_, GetHandleSlot(handle), last_free_entry_,
                                                                table_capacity_);
    assert_zero(entry->handle_ref_count);
    entry->handle_ref_count = 0;

    // Walk the object's handles and remove this one.
    auto handle_entry =
        std::find(object->handles().begin(), object->handles().end(), handle);
    if (handle_entry != object->handles().end()) {
      object->handles().erase(handle_entry);
    }

    REXSYS_NOISY_DEBUG("Removed handle:{:08X} for {}", handle,
                       typeid(*object).name());

    // Remove object name from mapping to prevent naming collision.
    if (!object->name().empty()) {
      RemoveNameMapping(object->name());
    }
    // Release now that the object has been removed from the table: by the caller (port 589), inside the global
    // region or after it.
    *out_release = object;
  }

  return result;
}

std::vector<object_ref<XObject>> ObjectTable::GetAllObjects() {
  auto lock = global_critical_region_.Acquire();
  std::vector<object_ref<XObject>> results;

  for (uint32_t slot = 0; slot < table_capacity_; slot++) {
    auto &entry = table_[slot];
    if (entry.object && std::find(results.begin(), results.end(),
                                  entry.object) == results.end()) {
      entry.object->Retain();
      results.push_back(object_ref<XObject>(entry.object));
    }
  }

  return results;
}

void ObjectTable::PurgeAllObjects() {
  auto lock = global_critical_region_.Acquire();
  // blur-nx (2026-11-13, #56): the entries cleared under table_mutex_, their
  // objects released after.
  std::vector<XObject *> purged;
  {
    ScopedTableWriteLock table_lock(*this);
    for (uint32_t slot = 0; slot < table_capacity_; slot++) {
      auto &entry = table_[slot];
      if (entry.object && !entry.object->is_host_object()) {
        ClearHandleWord(slot);  // port 1670
        entry.handle_ref_count = 0;
        purged.push_back(entry.object);
        entry.object = nullptr;
      }
    }
    scan_from_ = 0;  // port 588: slots anywhere were freed
  }
  for (XObject *object : purged) {
    object->Release();
  }
}

ObjectTable::ObjectTableEntry *ObjectTable::LookupTable(X_HANDLE handle) {
  handle = TranslateHandle(handle);
  if (!handle) {
    return nullptr;
  }

  auto global_lock = global_critical_region_.Acquire();

  // Lower 2 bits are ignored.
  uint32_t slot = GetHandleSlot(handle);
  if (slot < table_capacity_) {
    return &table_[slot];
  }

  return nullptr;
}

namespace {
// The table's lock, found taken.
[[gnu::noinline]] void LockTakenTable(std::mutex &table_mutex) {
  REX_SYS_COUNT(rex::syscount::kObjBlocked, 1);
  // blur-nx (2026-11-17, the Renut audit's #9, kernel_handle_lookup_spin):
  // the bounded spin the global region's lookups had (global_lock_spin
  // tries, a CPU yield between them) before the kernel wait: the lock is
  // held for a few loads and a retain, and Horizon's mutex hands a released
  // lock to the waiter it wakes (Blur's race: 296 of 14,193 lookups a
  // second found it taken).
  static std::atomic<int8_t> spin_slot{0};  // port 1178
  if (::rex::LatchedFlag(spin_slot, [] { return bool(REXCVAR_GET(kernel_handle_lookup_spin)); })) {
    for (int32_t i = REXCVAR_GET(global_lock_spin); i > 0; --i) {
      CpuRelax();
      if (rex::thread::TryLock(table_mutex))
        return;
    }
  }
  table_mutex.lock();
}
}  // namespace

// Port 1464 (host code round, 2026-12-27; idea 6631): the lookup itself, with the keys as they stand (the table's own lock,
// kernel_handle_lookup_own_lock); every other setting, and the first lookup, which reads them, in LookupObjectByKeys.
[[gnu::noinline]] XObject *ObjectTable::LookupObject(X_HANDLE handle, bool already_locked) {
  if (handle - 1u >= 0xFFFFFFFDu) [[unlikely]] {  // 0 (nothing), 0xFFFFFFFE and 0xFFFFFFFF (TranslateHandle)
    handle = TranslateHandle(handle);
    if (!handle)
      return nullptr;
  }
  if (LoadPlain(g_lookup_mode) != 1) [[unlikely]]
    return LookupObjectByKeys(handle, already_locked);
  if (!rex::thread::TryLock(table_mutex_)) [[unlikely]]
    LockTakenTable(table_mutex_);
  REX_SYS_COUNT(rex::syscount::kObjLookup, 1);
  XObject *const object = RetainedAt(handle);
  rex::thread::Unlock(table_mutex_);
  return object;
}

void ObjectTable::LookupObjects(const X_HANDLE *handles, size_t count, XObject **out) {
  bool one_by_one = LoadPlain(g_lookup_mode) != 1;
  for (size_t i = 0; i < count; ++i)
    one_by_one |= handles[i] - 1u >= 0xFFFFFFFDu;  // (0, this thread, this process: TranslateHandle)
  if (one_by_one) [[unlikely]] {
    for (size_t i = 0; i < count; ++i)
      out[i] = LookupObject(handles[i], false);
    return;
  }
  if (!rex::thread::TryLock(table_mutex_)) [[unlikely]]
    LockTakenTable(table_mutex_);
  REX_SYS_COUNT(rex::syscount::kObjLookup, count);
  for (size_t i = 0; i < count; ++i)
    out[i] = RetainedAt(handles[i]);
  rex::thread::Unlock(table_mutex_);
}

// What the handle's slot holds, retained; under the lock that keeps it there. (Lower 2 bits are ignored.)
inline XObject *ObjectTable::RetainedAt(X_HANDLE handle) {
  const uint32_t slot = GetHandleSlot(handle);
  if (slot >= table_capacity_)
    return nullptr;
  XObject *const object = table_[slot].object;
  if (object)
    object->Retain();
  return object;
}

// (handle: translated, not 0)
[[gnu::noinline]] XObject *ObjectTable::LookupObjectByKeys(X_HANDLE handle, bool already_locked) {
  // blur-nx (2026-11-13, #56, kernel_handle_lookup_own_lock): the table's own
  // lock (see table_mutex_); a lookup finding it taken counts as kObjBlocked,
  // as one finding the global region taken did.
  const uint8_t lookup_mode = LookupMode();  // port 456: one latch for both keys
  if (lookup_mode == 1u)
    return LookupObject(handle, already_locked);  // (the first lookup: the keys are read now)
  XObject *object;
  if (lookup_mode == 3u) {
    thread_local uint32_t tl_stripe = UINT32_MAX;
    uint32_t stripe = tl_stripe;
    if (stripe == UINT32_MAX) [[unlikely]] {
      stripe = next_reader_stripe_.fetch_add(1u, std::memory_order_relaxed) &
               (kReaderStripes - 1u);
      tl_stripe = stripe;
    }
    reader_stripes_[stripe].count.fetch_add(1u, std::memory_order_seq_cst);
    if (writer_active_.load(std::memory_order_seq_cst) == 0u) [[likely]] {
      REX_SYS_COUNT(rex::syscount::kObjLookup, 1);
      object = RetainedAt(handle);
      reader_stripes_[stripe].count.fetch_sub(1u, std::memory_order_release);
      return object;
    }
    reader_stripes_[stripe].count.fetch_sub(1u, std::memory_order_release);
    if (!rex::thread::TryLock(table_mutex_))
      LockTakenTable(table_mutex_);
    REX_SYS_COUNT(rex::syscount::kObjLookup, 1);
    object = RetainedAt(handle);
    rex::thread::Unlock(table_mutex_);
    return object;
  }
  std::unique_lock<std::recursive_mutex> region;
  if (!already_locked) {
    region = AcquireGlobalSpin(global_critical_region_.mutex(),
                               rex::syscount::kObjBlocked);
  }
  REX_SYS_COUNT(rex::syscount::kObjLookup, 1);
  return RetainedAt(handle);
}

void ObjectTable::GetObjectsByType(XObject::Type type,
                                   std::vector<object_ref<XObject>> *results) {
  auto global_lock = global_critical_region_.Acquire();
  for (uint32_t slot = 0; slot < table_capacity_; ++slot) {
    auto &entry = table_[slot];
    if (entry.object) {
      if (entry.object->type() == type) {
        entry.object->Retain();
        results->push_back(object_ref<XObject>(entry.object));
      }
    }
  }
}

X_HANDLE ObjectTable::TranslateHandle(X_HANDLE handle) {
  if (handle == 0xFFFFFFFF) {
    // CurrentProcess
    // assert_always();
    return 0;
  } else if (handle == 0xFFFFFFFE) {
    // CurrentThread
    return XThread::GetCurrentThreadHandle();
  } else {
    return handle;
  }
}

X_STATUS ObjectTable::AddNameMapping(const std::string_view name,
                                     X_HANDLE handle) {
  std::lock_guard<std::mutex> name_lock(name_mutex_);
  if (name_table_.count(string::string_key_case(name))) {
    return X_STATUS_OBJECT_NAME_COLLISION;
  }
  name_table_.insert({string::string_key_case::create(name), handle});
  return X_STATUS_SUCCESS;
}

void ObjectTable::RemoveNameMapping(const std::string_view name) {
  // Names are case-insensitive.
  std::lock_guard<std::mutex> name_lock(name_mutex_);
  auto it = name_table_.find(string::string_key_case(name));
  if (it != name_table_.end()) {
    name_table_.erase(it);
  }
}

X_STATUS ObjectTable::GetObjectByName(const std::string_view name,
                                      X_HANDLE *out_handle) {
  // Names are case-insensitive.
  // Look up handle under name lock only -- do NOT hold name_mutex_ while
  // acquiring global lock (RemoveHandle takes global -> name ordering).
  X_HANDLE handle;
  {
    std::lock_guard<std::mutex> name_lock(name_mutex_);
    auto it = name_table_.find(string::string_key_case(name));
    if (it == name_table_.end()) {
      *out_handle = X_INVALID_HANDLE_VALUE;
      return X_STATUS_OBJECT_NAME_NOT_FOUND;
    }
    handle = it->second;
  }
  *out_handle = handle;

  // Retain under global lock via normal LookupObject path.
  // The handle may have been removed between releasing name_mutex_ and
  // acquiring global lock -- LookupObject returns nullptr in that case.
  auto obj = LookupObject(handle, false);
  if (obj) {
    obj->RetainHandle();
    obj->Release();
  }

  return X_STATUS_SUCCESS;
}

bool ObjectTable::Save(stream::ByteStream *stream) {
  stream->Write<uint32_t>(table_capacity_);
  for (uint32_t i = 0; i < table_capacity_; i++) {
    auto &entry = table_[i];
    stream->Write<int32_t>(entry.handle_ref_count);
  }

  return true;
}

bool ObjectTable::Restore(stream::ByteStream *stream) {
  Resize(stream->Read<uint32_t>());
  for (uint32_t i = 0; i < table_capacity_; i++) {
    auto &entry = table_[i];
    // entry.object = nullptr;
    entry.handle_ref_count = stream->Read<int32_t>();
  }

  return true;
}

X_STATUS ObjectTable::RestoreHandle(X_HANDLE handle, XObject *object) {
  uint32_t slot = GetHandleSlot(handle);
  assert_true(table_capacity_ > slot);

  if (table_capacity_ > slot) {
    {
      ScopedTableWriteLock table_lock(*this); // blur-nx (2026-11-13, #56)
      table_[slot].object = object;
    }
    object->Retain();
  }

  return X_STATUS_SUCCESS;
}

} // namespace rex::system::util
