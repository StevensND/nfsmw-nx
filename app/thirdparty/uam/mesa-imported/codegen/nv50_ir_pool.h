/*
 * Port 1186 (mf2_nx, MasaGratoR, 2026-10-23; taken 2026-12-26): small blocks for nv50_ir's own objects from per-thread free
 * lists. (uam patch: PATCHES.md.)
 *
 * A compile makes ~100,000 operator new / delete calls of its own: the CFG and interference graphs' edges, each
 * instruction's two std::deque (a map and a node each), a value's use set and definition list, the DLList items. They come
 * from 64 KB chunks of this thread, a free list per 16-byte size class: an allocation is a pop, a free a push, no lock
 * and no search. Blocks above 1 KB go to operator new as before. poolTrim() (the end of a compile) gives the chunks back
 * once none of their blocks is in use; after a compile given up by uam_fatal's longjmp, whose objects are never
 * destroyed, this thread's chunks stay (their free blocks go on being used).
 * The code a compile makes does not depend on where its objects are (checked: tools/tests/uam_pool_test.py).
 * -DNV50_IR_NO_POOL: operator new for all, as before.
 */
#ifndef __NV50_IR_POOL_H__
#define __NV50_IR_POOL_H__

#include <cstddef>

namespace nv50_ir {

void *poolAllocate(size_t size);
void poolRelease(void *p, size_t size) noexcept;
void poolTrim() noexcept;

template <class T>
struct PoolAllocator {
   typedef T value_type;
   static_assert(alignof(T) <= 16, "the pool's blocks are 16-byte aligned");
   PoolAllocator() noexcept {}
   template <class U> PoolAllocator(const PoolAllocator<U> &) noexcept {}
   T *allocate(size_t n) { return static_cast<T *>(poolAllocate(n * sizeof(T))); }
   void deallocate(T *p, size_t n) noexcept { poolRelease(p, n * sizeof(T)); }
   template <class U> bool operator==(const PoolAllocator<U> &) const noexcept { return true; }
   template <class U> bool operator!=(const PoolAllocator<U> &) const noexcept { return false; }
};

// A class's own new / delete from the pool (single objects; the size is the object's own: no class derives from these).
#define NV50_IR_POOLED_CLASS \
   static void *operator new(size_t n) { return ::nv50_ir::poolAllocate(n); } \
   static void operator delete(void *p, size_t n) noexcept { ::nv50_ir::poolRelease(p, n); }

} // namespace nv50_ir

#endif // __NV50_IR_POOL_H__
