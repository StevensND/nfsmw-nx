/**
 * @file    gpu/render/texture_whole_rule.h
 * @brief   Port 1094 (tekken6-nx and nfsmw-nx, 2026-12-26; reworked): when a tiled texture's content check looks at every
 *          byte and not only at the samples. Checked by tools/tests/texture_whole_rule_test.cpp; render/textures.cpp
 *          CheckedHash calls it.
 *
 * The sampled hash reads the ends and eight 64-byte probes of a texture. A game that loads one texture after another into
 * the same memory can have two that agree there: of Need for Speed: Most Wanted's 297 track maps (1024x1024 DXT1) 214 had
 * the same samples, so the last course's route stayed on the map. With the store cards on a texture is only hashed after
 * a page of it was written, so the whole hash is affordable then. The peers took it at every such check, a new texture's
 * first one included (a full read beside the upload's own). Here it is taken only when it can tell something: the samples
 * agree with what was uploaded. Samples that differ mean an upload in any case, and the whole hash is then not known; the
 * next write under equal samples uploads once without it. A texture that is loaded once and never written costs nothing.
 *
 * What holds: while 'whole_known', 'whole_hash' is the hash of the bytes last uploaded.
 */
#pragma once

#include <cstdint>

namespace renut::gpu {

// The hash the caller compares with 'content_hash' (it uploads when they differ or nothing is uploaded, and keeps the hash
// returned as the new content_hash): always the sampled one; content_hash is moved off it when the bytes changed, or may
// have, where the samples do not read. 'whole' hashes every byte (called at most once).
template <typename Whole>
uint64_t WholeCheckedHash(uint64_t sampled, bool uploaded, uint64_t &content_hash, uint64_t &whole_hash,
                          bool &whole_known, Whole &&whole) {
  if (!uploaded || sampled != content_hash) {
    whole_known = false;
    return sampled;
  }
  const uint64_t now = whole();
  if (!whole_known || now != whole_hash)
    content_hash = sampled + 1;
  whole_hash = now;
  whole_known = true;
  return sampled;
}

}  // namespace renut::gpu
