#pragma once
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

#include <atomic>
#include <string>
#include <unordered_map>
#include <vector>

#include <rex/string/key.h>
#include <rex/system/xobject.h>
#include <rex/system/xtypes.h>
#include <rex/thread/mutex.h>

namespace rex::stream {
class ByteStream;
}  // namespace rex::stream

namespace rex::system::util {

class ObjectTable {
 public:
  ObjectTable();
  ~ObjectTable();

  void Reset();

  X_STATUS AddHandle(XObject* object, X_HANDLE* out_handle);
  X_STATUS DuplicateHandle(X_HANDLE orig, X_HANDLE* out_handle);
  X_STATUS RetainHandle(X_HANDLE handle);
  X_STATUS ReleaseHandle(X_HANDLE handle);
  X_STATUS RemoveHandle(X_HANDLE handle);

  bool Save(stream::ByteStream* stream);
  bool Restore(stream::ByteStream* stream);

  // Restores a XObject reference with a handle. Mainly for internal use - do
  // not use.
  X_STATUS RestoreHandle(X_HANDLE handle, XObject* object);

  // Port 1675: LookupObject for each of `handles` (out[i]: retained, or null), the table's lock taken once.
  void LookupObjects(const X_HANDLE* handles, size_t count, XObject** out);

  template <typename T>
  object_ref<T> LookupObject(X_HANDLE handle) {
    auto object = LookupObject(handle, false);
    if (object) {
      if (object->type() != T::kObjectType) {
        object->Release();
        return object_ref<T>();
      }
    }
    auto result = object_ref<T>(reinterpret_cast<T*>(object));
    return result;
  }

  // Game-code batch 4, idea 256: f(object) on the object behind a handle, while no writer can take it out of the table
  // (the reader stripes), so it needs no reference: two atomic operations where a lookup
  // and its release were four. Only for an f of a few instructions that never blocks; false: not called (no such handle,
  // or a writer is at work: use LookupObject), or f's answer. PeekAllowed() must have said yes once: from then on the
  // writers wait for these readers.
  static bool PeekAllowed();
  template <typename F>
  [[gnu::always_inline]] inline bool Peek(X_HANDLE handle, uint32_t stripe, F&& f) {
    ReaderStripe& readers = reader_stripes_[stripe & (kReaderStripes - 1u)];
    bool done = false;
    readers.count.fetch_add(1u, std::memory_order_seq_cst);
    if (writer_active_.load(std::memory_order_seq_cst) == 0u) [[likely]] {
      const uint32_t slot = GetHandleSlot(handle);
      if (slot < table_capacity_) {
        if (XObject* object = table_[slot].object) done = f(object);
      }
    }
    readers.count.fetch_sub(1u, std::memory_order_release);
    return done;
  }

  // Port 1670: the object's semaphore word is ready: every handle it has leads straight to it from now on (handle_words.h).
  void PublishWord(XObject* object);

  X_STATUS AddNameMapping(const std::string_view name, X_HANDLE handle);
  void RemoveNameMapping(const std::string_view name);
  X_STATUS GetObjectByName(const std::string_view name, X_HANDLE* out_handle);
  template <typename T>
  std::vector<object_ref<T>> GetObjectsByType(XObject::Type type) {
    std::vector<object_ref<T>> results;
    GetObjectsByType(type, reinterpret_cast<std::vector<object_ref<XObject>>*>(&results));
    return results;
  }

  template <typename T>
  std::vector<object_ref<T>> GetObjectsByType() {
    std::vector<object_ref<T>> results;
    GetObjectsByType(T::kObjectType, reinterpret_cast<std::vector<object_ref<XObject>>*>(&results));
    return results;
  }

  std::vector<object_ref<XObject>> GetAllObjects();
  void PurgeAllObjects();  // Purges the object table of all guest objects

 private:
  struct ObjectTableEntry {
    int handle_ref_count = 0;
    XObject* object = nullptr;
  };

  ObjectTableEntry* LookupTable(X_HANDLE handle);
  XObject* LookupObject(X_HANDLE handle, bool already_locked);
  XObject* LookupObjectByKeys(X_HANDLE handle, bool already_locked);  // port 1464
  XObject* RetainedAt(X_HANDLE handle);
  void GetObjectsByType(XObject::Type type, std::vector<object_ref<XObject>>* results);

  X_HANDLE TranslateHandle(X_HANDLE handle);
  static constexpr uint32_t GetHandleSlot(X_HANDLE handle) {
    return (handle - XObject::kHandleBase) >> 2;
  }
  X_STATUS FindFreeSlot(uint32_t* out_slot);
  // Port 1670: under the global critical region.
  void SetHandleWord(uint32_t slot, XObject* object);
  void ClearHandleWord(uint32_t slot);
  // Port 589 (ds2-nx 4a53af4): RemoveHandle's work under the global critical region; the object to release (or null)
  // goes to *out_release, for the caller to release once it has left the region (kernel_handle_release_unlocked).
  X_STATUS RemoveHandleLocked(X_HANDLE handle, XObject** out_release);
  bool Resize(uint32_t new_capacity);

  rex::thread::global_critical_region global_critical_region_;
  std::mutex name_mutex_;
  // blur-nx (2026-11-13, #56 of Blur's docs/cpu-near-exact-50-1113.md, exact): LookupObject takes this, not the
  // global critical region (kernel_handle_lookup_own_lock). Every writer of table_, table_capacity_ or an entry's
  // object holds the global critical region as before and this lock too, only around the write itself (no call out
  // while holding it), so a lookup sees a whole entry and retains its object before a removal can release it.
  // Order: the global critical region, then this.
  std::mutex table_mutex_;
  struct ScopedTableWriteLock;
  struct alignas(64) ReaderStripe {
    std::atomic<uint32_t> count{0};
  };
  static constexpr uint32_t kReaderStripes = 8;
  ReaderStripe reader_stripes_[kReaderStripes];
  std::atomic<uint32_t> writer_active_{0};
  std::atomic<uint32_t> next_reader_stripe_{0};
  uint32_t table_capacity_ = 0;
  ObjectTableEntry* table_ = nullptr;
  uint32_t last_free_entry_ = 0;
  // Port 588 (ds2-nx 4a53af4): FindFreeSlot's hint (rex/system/util/object_slot_scan.h): no free slot before it in the
  // scan's order; 0 = not known. Written under the global critical region, like last_free_entry_.
  uint32_t scan_from_ = 0;
  bool owns_handle_words_ = false;  // port 1670: this is the table g_handle_words is about
  std::unordered_map<string::string_key_case, X_HANDLE> name_table_;
};

// Generic lookup (in line since port 1464: it was a function that called the other one)
template <>
inline object_ref<XObject> ObjectTable::LookupObject<XObject>(X_HANDLE handle) {
  return object_ref<XObject>(LookupObject(handle, false));
}

}  // namespace rex::system::util
