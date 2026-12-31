/*
 * Port 1186 (mf2_nx, MasaGratoR, 2026-10-23): nv50_ir_pool.h.
 */
#include "codegen/nv50_ir_pool.h"

#include <new>

namespace nv50_ir {

#ifdef NV50_IR_NO_POOL

void *poolAllocate(size_t size) { return ::operator new(size); }
void poolRelease(void *p, size_t) noexcept { ::operator delete(p); }
void poolTrim() noexcept {}

#else

namespace {

const size_t kGrain = 16, kMax = 1024, kClasses = kMax / kGrain, kChunk = 64 * 1024;

struct FreeBlock {
   FreeBlock *next;
};

struct Chunk {
   Chunk *next;
};

inline size_t sizeClass(size_t size) { return size ? (size - 1) / kGrain : 0; }

struct ThreadPool {
   FreeBlock *free[kClasses] = {};
   Chunk *chunks = nullptr;
   char *at = nullptr, *end = nullptr;  // the newest chunk's unused part
   long live = 0;                       // blocks given and not returned (by this thread)

   void *allocate(size_t size)
   {
      const size_t c = sizeClass(size);
      if (FreeBlock *b = free[c]) {
         free[c] = b->next;
         ++live;
         return b;
      }
      const size_t bytes = (c + 1) * kGrain;
      if (size_t(end - at) < bytes) {
         Chunk *k = static_cast<Chunk *>(::operator new(kChunk));  // (throws: nothing changed yet)
         k->next = chunks;
         chunks = k;
         at = reinterpret_cast<char *>(k) + kGrain;  // the chunk's link, then 16-byte aligned blocks
         end = reinterpret_cast<char *>(k) + kChunk;
      }
      void *p = at;
      at += bytes;
      ++live;
      return p;
   }

   void release(void *p, size_t size)
   {
      const size_t c = sizeClass(size);
      FreeBlock *b = static_cast<FreeBlock *>(p);
      b->next = free[c];
      free[c] = b;
      --live;
   }

   void trim()
   {
      if (live != 0)
         return;  // blocks in use, or of a compile given up: the chunks stay
      while (chunks) {
         Chunk *k = chunks;
         chunks = k->next;
         ::operator delete(k);
      }
      for (size_t i = 0; i < kClasses; ++i)
         free[i] = nullptr;
      at = end = nullptr;
   }
};

thread_local ThreadPool pool;

} // namespace

void *poolAllocate(size_t size)
{
   return size > kMax ? ::operator new(size) : pool.allocate(size);
}

void poolRelease(void *p, size_t size) noexcept
{
   if (!p)
      return;
   if (size > kMax)
      ::operator delete(p);
   else
      pool.release(p, size);
}

void poolTrim() noexcept
{
   pool.trim();
}

#endif

} // namespace nv50_ir
