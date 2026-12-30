/**
 * @file    gpu/guest/guest_records.h
 * @brief   Host records for guest D3D objects, living in guest-visible memory.
 *
 * The renderer creates the D3D objects the game asks for itself. Each record
 * starts with the X360 struct the game reads (D3DResource header, fetch
 * constant...) and continues with the host state behind it, so the guest VA
 * the game holds is the record. Records come from one o1heap over a block of
 * the guest physical window, and a registry marks which VAs are ours: any
 * other VA (bundle-embedded resources, sentinels) is foreign.
 */
#pragma once

#include <cstddef>
#include <cstring>
#include <new>
#include <type_traits>
#include <utility>

#include <rex/system/kernel_state.h>
#include <rex/types.h>

namespace renut::gpu {

enum class RecordKind : u32 {
  VertexShader,
  PixelShader,
  VertexDeclaration,
  Texture,
  Surface,
  VertexBuffer,
  IndexBuffer,
};

namespace records {

// Reserves the heap block. Once, before the first Create.
bool Init();

void *AllocRaw(size_t size);
void FreeRaw(void *host);
void Register(u32 guest_va, RecordKind kind);
void Unregister(u32 guest_va);
bool Lookup(u32 guest_va, RecordKind *out_kind);
// Port 1439 (host code round, 2026-12-27): Lookup for one kind: whether guest_va is a record of it.
bool IsKind(u32 guest_va, RecordKind kind);
// Port 1640: the block the records come from: its first guest address and its size, 0 before Init; and the host address of the first.
bool HeapBlock(u32 *base_va, u32 *bytes, void **host);
// Port 1591: the line Lookup(guest_va) will read, asked for (a hint; any address).
void Ask(u32 guest_va);
// Changes whenever a record is unregistered: lookups cached under an older
// value may name a destroyed record.
uint64_t Generation();

// rr6-nx (2026-11-08, rr6_records_lockfree; port 47): the lock-free table over the record heap. MarkOwned keeps
// resource.cpp's owned headers in it (called under that set's lock: true when one is added, false only when one was
// erased). OwnedFast and OursFast (a record or an owned header): 1 or 0, or -1 when the locked containers must answer.
void MarkOwned(u32 guest_va, bool owned);
int OwnedFast(u32 guest_va);
int OursFast(u32 guest_va);

// A block of the guest physical window for renderer-owned guest memory (the
// Begin*Vertices scratch). Never freed. 0 on failure.
u32 AllocPhysicalBlock(u32 size, bool quiet = false);  // quiet: no error logged on failure (port 161)
// Port 679 (prototype-nx; renut_early_physical_mb): reserves `size` bytes before the game starts, from which
// AllocPhysicalBlock serves the renderer's blocks once the heap has no room. PrepareBeforeGame does nothing with the key at 0.
bool ReserveEarlyBlocks(u32 size);
void PrepareBeforeGame();

} // namespace records

// T must start with its X360 prefix and have 'RecordKind kind' and 'u32 self_va'.
template <typename T, typename... Args>
T *CreateRecord(RecordKind kind, Args &&...args) {
  static_assert(std::is_destructible_v<T>);
  void *host = records::AllocRaw(sizeof(T));
  if (!host)
    return nullptr;
  std::memset(host, 0, sizeof(T));  // defined X360 bytes before the caller fills them
  T *record = new (host) T(std::forward<Args>(args)...);
  record->kind = kind;
  record->self_va = REX_KERNEL_MEMORY()->HostToGuestVirtual(host);
  records::Register(record->self_va, kind);
  return record;
}

template <typename T>
void DestroyRecord(T *record) {
  if (!record)
    return;
  records::Unregister(record->self_va);
  record->~T();
  records::FreeRaw(record);
}

// Our record at guest_va if it is one of 'kind', else nullptr.
template <typename T>
T *FindRecord(u32 guest_va, RecordKind kind) {
  if (!guest_va || !records::IsKind(guest_va, kind))
    return nullptr;
  return REX_KERNEL_MEMORY()->TranslateVirtual<T *>(guest_va);
}

} // namespace renut::gpu
