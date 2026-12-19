/* ssasr-nx (2026-11-30, the shader-cost goal): FNV-1a 64 of a buffer, for tools/deko3d_variant_cache.py's variant keys
 * (the console's DKSH cache keys them by the variant text's FNV-1a 64). Python's per-byte loop took most of a cache
 * build (58,040 variants, ~4.6 GB of text). Built by the tool into out/fnv1a64.dll when a compiler is there; without
 * it the tool keeps its own loop (the same values).
 *   clang -O2 -shared tools/fnv1a64.c -o out/fnv1a64.dll */
#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32)
__declspec(dllexport)
#endif
uint64_t fnv1a64(const unsigned char *data, size_t size) {
  uint64_t h = 0xcbf29ce484222325ull;
  for (size_t i = 0; i < size; ++i) {
    h ^= data[i];
    h *= 0x100000001b3ull;
  }
  return h;
}
