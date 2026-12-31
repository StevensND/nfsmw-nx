// Port 1920: see packed_bytes.h.
#include "renut_engine/packed_bytes.h"

#include <zstd.h>

namespace renut {

std::vector<uint8_t> UnpackBytes(const uint8_t *frame, size_t frame_size, size_t size,
                                 const std::vector<uint8_t> *dictionary, const char **why) {
  const char *none = nullptr;
  const char *&said = why ? *why : none;
  std::vector<uint8_t> out;
  ZSTD_DCtx *const context = ZSTD_createDCtx();
  if (!context) {
    said = "out of memory";
    return out;
  }
  out.resize(size);
  const size_t got = ZSTD_decompress_usingDict(context, out.data(), size, frame, frame_size,
                                               dictionary ? dictionary->data() : nullptr, dictionary ? dictionary->size() : 0);
  ZSTD_freeDCtx(context);
  if (ZSTD_isError(got) || got != size) {
    said = ZSTD_isError(got) ? ZSTD_getErrorName(got) : "short";
    out.clear();
  }
  return out;
}

} // namespace renut
