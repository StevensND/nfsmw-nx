#pragma once
/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2013 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#include <algorithm>
#include <atomic>
#include <concepts>
#include <cstddef>
#include <mutex>
#include <string>
#include <vector>

#include <fmt/format.h>

#include <rex/sys_counters.h>
#include <rex/system/xmemory.h>
#include <rex/system/xtypes.h>
#include <rex/thread.h>

namespace rex {
class Runtime;
namespace stream {
class ByteStream;
}  // namespace stream
}  // namespace rex

namespace rex::system {

// Port 472 (2026-12-01, audio_client_workers): a mutex the calling thread holds and gives up while one of its guest
// kernel waits blocks (XObject::Wait, SignalAndWait, WaitMultiple; not a poll), taken again before the wait returns
// to the guest; nullptr (the default) = none. The Audio Workers run the guest render callbacks under one such mutex,
// so their guest code never overlaps (as on the 360, where the callbacks run one after another) while their waits
// for the guest mixer threads do.
void SetMutexReleasedDuringGuestWaits(std::mutex* mutex);

constexpr memory::fourcc_t kXObjSignature = memory::make_fourcc('R', 'E', 'X', '\0');

class KernelState;

template <typename T>
class object_ref;

// https://www.nirsoft.net/kernel_struct/vista/DISPATCHER_HEADER.html
typedef struct {
  struct {
    uint8_t type;

    union {
      uint8_t abandoned;
      uint8_t absolute;
      uint8_t npx_irql;
      uint8_t signalling;
    };
    union {
      uint8_t size;
      uint8_t hand;
      uint8_t process_type;
    };
    union {
      uint8_t inserted;
      uint8_t debug_active;
      uint8_t dpc_active;
    };
  };

  rex::be<uint32_t> signal_state;
  rex::be<uint32_t> wait_list_flink;
  rex::be<uint32_t> wait_list_blink;
} X_DISPATCH_HEADER;
static_assert_size(X_DISPATCH_HEADER, 0x10);

// https://www.nirsoft.net/kernel_struct/vista/OBJECT_HEADER.html
struct X_OBJECT_HEADER {
  rex::be<uint32_t> pointer_count;
  union {
    rex::be<uint32_t> handle_count;
    rex::be<uint32_t> next_to_free;
  };
  uint8_t name_info_offset;
  uint8_t handle_info_offset;
  uint8_t quota_info_offset;
  uint8_t flags;
  union {
    rex::be<uint32_t> object_create_info;  // X_OBJECT_CREATE_INFORMATION
    rex::be<uint32_t> quota_block_charged;
  };
  rex::be<uint32_t> object_type_ptr;  // -0x8 POBJECT_TYPE
  rex::be<uint32_t> unk_04;           // -0x4 (port 1004: the object's handle, from XObject::CreateNative)

  // Object lives after this header.
  // (There's actually a body field here which is the object itself)
};

// https://www.nirsoft.net/kernel_struct/vista/OBJECT_CREATE_INFORMATION.html
struct X_OBJECT_CREATE_INFORMATION {
  rex::be<uint32_t> attributes;                  // 0x0
  rex::be<uint32_t> root_directory_ptr;          // 0x4
  rex::be<uint32_t> parse_context_ptr;           // 0x8
  rex::be<uint32_t> probe_mode;                  // 0xC
  rex::be<uint32_t> paged_pool_charge;           // 0x10
  rex::be<uint32_t> non_paged_pool_charge;       // 0x14
  rex::be<uint32_t> security_descriptor_charge;  // 0x18
  rex::be<uint32_t> security_descriptor;         // 0x1C
  rex::be<uint32_t> security_qos_ptr;            // 0x20

  // Security QoS here (SECURITY_QUALITY_OF_SERVICE) too!
};

struct X_OBJECT_TYPE {
  rex::be<uint32_t> constructor;  // 0x0
  rex::be<uint32_t> destructor;   // 0x4
  rex::be<uint32_t> unk_08;       // 0x8
  rex::be<uint32_t> unk_0C;       // 0xC
  rex::be<uint32_t> unk_10;       // 0x10
  rex::be<uint32_t> unk_14;       // 0x14 probably offset from ntobject to keobject
  rex::be<uint32_t> pool_tag;     // 0x18
};

class XObject {
 public:
  // 45410806 needs proper handle value for certain calculations
  // It gets handle value from TLS (without base handle value is 0x88)
  // and substract 0xF8000088. Without base we're receiving wrong address
  // Instead of receiving address that starts with 0x82... we're receiving
  // one with 0x8A... which causes crash
  static constexpr uint32_t kHandleBase = 0xF8000000;

  enum class Type : uint32_t {
    Undefined,
    Enumerator,
    Event,
    File,
    IOCompletion,
    Module,
    Mutant,
    NotifyListener,
    Semaphore,
    Session,
    Socket,
    SymbolicLink,
    Thread,
    Timer,
  };

  XObject(Type type);
  XObject(KernelState* kernel_state, Type type);
  virtual ~XObject();

  rex::Runtime* emulator() const;
  KernelState* kernel_state() const { return kernel_state_; }  // (port 1463: in line, one load)
  rex::memory::Memory* memory() const;

  Type type() const { return type_; }  // (port 1463)

  // Returns the primary handle of this object.
  X_HANDLE handle() const { return handles_[0]; }

  // Returns all associated handles with this object.
  std::vector<X_HANDLE> handles() const { return handles_; }
  std::vector<X_HANDLE>& handles() { return handles_; }

  const std::string& name() const { return name_; }
  uint32_t guest_object() const { return guest_object_ptr_; }

  // Has this object been created for use by the host?
  // Host objects are persisted through reloads/etc.
  bool is_host_object() const { return host_object_; }
  void set_host_object(bool host_object) { host_object_ = host_object; }

  template <typename T>
  T* guest_object() {
    return memory()->TranslateVirtual<T*>(guest_object_ptr_);
  }

  void RetainHandle();
  bool ReleaseHandle();
  // Inline (sa2-nx, 2026-10-12): two atomic operations, called around every handle lookup (577 call sites in the
  // runtime were out-of-line calls). The PC build counts them (rex/sys_counters.h, kCensusRetainRelease).
  void Retain() {
    REX_SYS_CENSUS(rex::syscount::kCensusRetainRelease, 1);
    ++pointer_ref_count_;
  }
  void Release() {
    REX_SYS_CENSUS(rex::syscount::kCensusRetainRelease, 1);
    if (--pointer_ref_count_ == 0) {
      delete this;
    }
  }
  // Port 1674 (rex/thread/unheld_wait.h): a reference, unless the last one has been given back.
  bool TryRetain() {
    int32_t n = pointer_ref_count_.load(std::memory_order_relaxed);
    while (n > 0) {
      if (pointer_ref_count_.compare_exchange_weak(n, n + 1, std::memory_order_acq_rel, std::memory_order_relaxed)) return true;
    }
    return false;
  }
  X_STATUS Delete();

  // Port 1468 (host code round, 2026-12-27; idea 6662): by the object's type, as Restore does, instead of a virtual function
  // in every class: nothing in the program asks for a saved state, and the linker can leave a function out that only a saved
  // state would call, but not one that a table of virtual functions names.
  bool Save(stream::ByteStream* stream);
  static object_ref<XObject> Restore(KernelState* kernel_state, Type type,
                                     stream::ByteStream* stream);

  // Reference
  // Dereference

  void SetAttributes(uint32_t obj_attributes_ptr);

  X_STATUS Wait(uint32_t wait_reason, uint32_t processor_mode, uint32_t alertable,
                uint64_t* opt_timeout);
  // Port 1674 (host code round 2, 2026-12-27; ideas 7750 to 7757): Wait(.., not alertable, opt_timeout) on an event whose word the
  // caller has from its handle (rex/system/util/handle_words.h), without the object: the same hooks, checks and answers. false:
  // it has to go the long way, and nothing was done (the word is closed; a key or the stall watch wants the wait).
  static bool WaitOnWord(rex::thread::EventWord& word, const uint64_t* opt_timeout, X_STATUS* status);
  // Port 1677: the same on a semaphore's word.
  static bool WaitOnWord(rex::thread::SemaphoreWord& word, const uint64_t* opt_timeout, X_STATUS* status);
  // A release of `units` (1 .. SemaphoreWord::kMost) that finds threads asleep on the word. false: the long way, nothing was done.
  static bool ReleaseToBlocked(rex::thread::SemaphoreWord& word, uint32_t units, int32_t* previous);
  // Port 1914: the event whose published word was found closed, set or reset. false: it is gone, nothing was done.
  static bool ChangeClosedEvent(rex::thread::EventWord& word, bool set);
  // The end of a poll, not alertable, that found nothing to take, as Wait ends it (X_STATUS_TIMEOUT). false: as above.
  static bool EndEmptyPoll();
  static X_STATUS SignalAndWait(XObject* signal_object, XObject* wait_object, uint32_t wait_reason,
                                uint32_t processor_mode, uint32_t alertable, uint64_t* opt_timeout);
  static X_STATUS WaitMultiple(uint32_t count, XObject** objects, uint32_t wait_type,
                               uint32_t wait_reason, uint32_t processor_mode, uint32_t alertable,
                               uint64_t* opt_timeout);

  // Port 1463: WaitMultiple's parts (xobject.cpp).
  static X_STATUS WaitMultipleLong(uint32_t count, XObject** objects, uint32_t wait_type, uint32_t alertable,
                                   uint64_t* opt_timeout);
  static X_STATUS WaitOnHandles(uint32_t count, XObject** objects, rex::thread::WaitHandle** wait_handles,
                                uint32_t wait_type, uint32_t alertable, uint64_t* opt_timeout);

  static object_ref<XObject> GetNativeObject(KernelState* kernel_state, void* native_ptr,
                                             int32_t as_type = -1);
  // Port 1675: GetNativeObject for each guest address in objects[0..count), retained in out[]; false: nothing was done.
  static constexpr uint32_t kMostObjectsAtOnce = 64;
  static bool GetNativeObjects(KernelState* kernel_state, const rex::be<uint32_t>* objects, uint32_t count, XObject** out);
  static object_ref<XObject> NativeObjectLong(KernelState* kernel_state, void* native_ptr, int32_t as_type);  // port 1463
  // Port 1004 (kernel_object_header_lookup): the guest pointer ObReferenceObjectByHandle answers for this object. An object
  // without a guest block (a file, a mutant, a timer...) gets one the first time; 0 with the key off, as before.
  uint32_t GuestObjectForReference();
  template <typename T>
  static object_ref<T> GetNativeObject(KernelState* kernel_state, void* native_ptr,
                                       int32_t as_type = -1);

 protected:
  bool SaveObject(stream::ByteStream* stream);
  bool RestoreObject(stream::ByteStream* stream);

  // Called on successful wait. (Port 1463: XMutant has the only one; XObject::Wait asks the type first.)
  virtual void WaitCallback() {}
  virtual rex::thread::WaitHandle* GetWaitHandle() { return nullptr; }

  // Creates the kernel object for guest code to use. Typically not needed.
  uint8_t* CreateNative(uint32_t size);
  void SetNativePointer(uint32_t native_ptr, bool uninitialized = false);

  template <typename T>
  T* CreateNative() {
    return reinterpret_cast<T*>(CreateNative(sizeof(T)));
  }

  // Stash native pointer into X_DISPATCH_HEADER
  static void StashHandle(X_DISPATCH_HEADER* header, uint32_t handle) {
    header->wait_list_blink = handle;
    // Publish wait_list_blink before readers observe kXObjSignature without global lock.
    constexpr uint32_t kSigBe = rex::byte_swap(static_cast<uint32_t>(kXObjSignature));
    if ((reinterpret_cast<uintptr_t>(header) & 3u) == 0u) {
#if defined(__GNUC__) || defined(__clang__)
      __atomic_store_n(reinterpret_cast<uint32_t*>(&header->wait_list_flink), kSigBe,
                       __ATOMIC_RELEASE);
#else
      std::atomic_ref<uint32_t>(*reinterpret_cast<uint32_t*>(&header->wait_list_flink))
          .store(kSigBe, std::memory_order_release);
#endif
    } else {
      header->wait_list_flink = kXObjSignature;
    }
  }

  static uint32_t TimeoutTicksToMs(int64_t timeout_ticks);
  template <typename Look, typename Block>
  static bool WaitWithoutObject(const uint64_t* opt_timeout, X_STATUS* status, Look look, Block block);  // WaitOnWord's

  KernelState* kernel_state_;

  // Host objects are persisted through resets/etc.
  bool host_object_ = false;

 private:
  std::atomic<int32_t> pointer_ref_count_;

 protected:
  // Game-code batch 4, idea 256: a semaphore's count word, when the kernel's imports may change it without a full wait or
  // release (rex/thread/semaphore_word.h); null for every other object. Set once, before the object has a handle's user.
  rex::thread::SemaphoreWord* fast_semaphore_ = nullptr;
  // Port 1672: an event's, set (under the kernel's global region) when it has been used a few times: handle_words.h.
  std::atomic<rex::thread::EventWord*> fast_event_{nullptr};

 public:
  rex::thread::SemaphoreWord* fast_semaphore() const { return fast_semaphore_; }
  rex::thread::EventWord* fast_event() const { return fast_event_.load(std::memory_order_relaxed); }

 private:

  Type type_;
  std::vector<X_HANDLE> handles_;
  std::string name_;  // May be zero length.

  // Guest pointer for kernel object. Remember: X_OBJECT_HEADER precedes this
  // if we allocated it!
  uint32_t guest_object_ptr_ = 0;
  bool allocated_guest_object_ = false;
};

template <typename T>
class object_ref {
 public:
  object_ref() noexcept : value_(nullptr) {}
  object_ref(std::nullptr_t) noexcept  // NOLINT(runtime/explicit)
      : value_(nullptr) {}
  object_ref& operator=(std::nullptr_t) noexcept {
    reset();
    return (*this);
  }

  explicit object_ref(T* value) noexcept : value_(value) {
    // Assumes retained on call.
  }
  explicit object_ref(const object_ref& right) noexcept {
    reset(right.get());
    if (value_)
      value_->Retain();
  }
  template <class V>
    requires std::convertible_to<V*, T*>
  object_ref(const object_ref<V>& right) noexcept {
    reset(right.get());
    if (value_)
      value_->Retain();
  }

  object_ref(object_ref&& right) noexcept : value_(right.release()) {}
  object_ref& operator=(object_ref&& right) noexcept {
    object_ref(std::move(right)).swap(*this);
    return (*this);
  }
  template <typename V>
  object_ref& operator=(object_ref<V>&& right) noexcept {
    object_ref(std::move(right)).swap(*this);
    return (*this);
  }

  object_ref& operator=(const object_ref& right) noexcept {
    object_ref(right).swap(*this);  // NOLINT(runtime/explicit): misrecognized?
    return (*this);
  }
  template <typename V>
  object_ref& operator=(const object_ref<V>& right) noexcept {
    object_ref(right).swap(*this);  // NOLINT(runtime/explicit): misrecognized?
    return (*this);
  }

  void swap(object_ref& right) noexcept { std::swap(value_, right.value_); }

  ~object_ref() noexcept {
    if (value_) {
      value_->Release();
      value_ = nullptr;
    }
  }

  typename std::add_lvalue_reference<T>::type operator*() const { return (*get()); }

  T* operator->() const noexcept { return std::pointer_traits<T*>::pointer_to(**this); }

  T* get() const noexcept { return value_; }

  template <typename V>
  V* get() const noexcept {
    return reinterpret_cast<V*>(value_);
  }

  explicit operator bool() const noexcept { return value_ != nullptr; }

  T* release() noexcept {
    T* value = value_;
    value_ = nullptr;
    return value;
  }

  void reset() noexcept { object_ref().swap(*this); }

  void reset(T* value) noexcept { object_ref(value).swap(*this); }

  inline bool operator==(const T* right) const noexcept { return value_ == right; }
  inline bool operator!=(const T* right) const noexcept { return value_ != right; }

  // Explicit nullptr comparison to avoid C++20 synthesized operator ambiguity
  inline bool operator==(std::nullptr_t) const noexcept { return value_ == nullptr; }
  inline bool operator!=(std::nullptr_t) const noexcept { return value_ != nullptr; }

 private:
  T* value_ = nullptr;
};

template <class _Ty>
bool operator==(const object_ref<_Ty>& _Left, std::nullptr_t) noexcept {
  return (_Left.get() == reinterpret_cast<_Ty*>(0));
}

template <class _Ty>
bool operator==(std::nullptr_t, const object_ref<_Ty>& _Right) noexcept {
  return (reinterpret_cast<_Ty*>(0) == _Right.get());
}

template <class _Ty>
bool operator!=(const object_ref<_Ty>& _Left, std::nullptr_t _Right) noexcept {
  return (!(_Left == _Right));
}

template <class _Ty>
bool operator!=(std::nullptr_t _Left, const object_ref<_Ty>& _Right) noexcept {
  return (!(_Left == _Right));
}

template <class T, class... Args>
  requires(!std::is_array_v<T>)
object_ref<T> make_object(Args&&... args) {
  return object_ref<T>(new T(std::forward<Args>(args)...));
}

template <typename T>
object_ref<T> retain_object(T* ptr) {
  if (ptr)
    ptr->Retain();
  return object_ref<T>(ptr);
}

template <typename T>
object_ref<T> XObject::GetNativeObject(KernelState* kernel_state, void* native_ptr,
                                       int32_t as_type) {
  return object_ref<T>(
      reinterpret_cast<T*>(GetNativeObject(kernel_state, native_ptr, as_type).release()));
}

}  // namespace rex::system

// fmt formatter for XObject::Type - format as underlying uint32_t
template <>
struct fmt::formatter<rex::system::XObject::Type> : fmt::formatter<uint32_t> {
  template <typename FormatContext>
  auto format(rex::system::XObject::Type t, FormatContext& ctx) const {
    return fmt::formatter<uint32_t>::format(static_cast<uint32_t>(t), ctx);
  }
};
