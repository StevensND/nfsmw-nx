/**
 * @file    renut_engine/gpu/render/level_texture_rule.h
 * @brief   Port 1078 (kanelynch-nx / spongebob-nx, from Transformers3DOTM-NX's transformers_renut_level_textures; hardened;
 *          2026-12-26; renut_resolve_level_textures): the rules of the resolved levels' own textures (textures.cpp).
 *
 * A colour resolve into mip level N > 0 of a 2D texture (a bloom or luminance pyramid) writes a one-level texture of its own, and
 * a fetch that can read that level only samples it as its level 0. A resolve destination has one level on the host, so before,
 * such a resolve was left out (port 627) and the fetch read level 0. The rules below decide which fetch reads one, who takes the
 * resolve, how many are kept and which are let go; tools/tests/level_texture_rule_test.cpp checks them.
 */
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace renut::gpu {

constexpr uint32_t kLevelTextureMaxLevel = 13;  // 8192 texels: levels 0-13

// The one level a fetch constant can read (its mip range is that level, or its mip filter takes the range's first level only), 0
// when it is level 0 or more than one.
constexpr uint32_t SingleLevelFetched(uint32_t min_level, uint32_t max_level, bool base_map) {
  return min_level != 0 && (max_level == min_level || base_map) ? min_level : 0;
}

// Whether a texture of this size has the level, and the level's size.
constexpr bool TextureHasLevel(uint32_t width, uint32_t height, uint32_t level) {
  return width != 0 && height != 0 && level <= kLevelTextureMaxLevel && (std::max(width, height) >> level) != 0;
}
constexpr uint32_t LevelTexels(uint32_t size, uint32_t level) { return std::max(1u, size >> level); }

// Port 628 (nier_resolve_dest_levels, host mips off) gives the destination the guest's levels and copies a plain resolve (one
// sample a texel, no exponent bias) into its level: it keeps those, as a fetch over several levels reads them there. Not when the
// destination at the address is of another kind, format or scale: that resolve would make it again, without its level 0.
constexpr bool LevelTakenByDestination(bool levels_mode, bool plain, uint32_t header_max_level, uint32_t level, bool has_dest,
                                       bool dest_is_target, bool same_format, bool same_scale, uint32_t dest_levels) {
  if (!levels_mode || !plain || header_max_level < level)
    return false;
  return !has_dest || (dest_is_target && same_format && same_scale && dest_levels > level);
}

// At most this many and this many bytes: a new one past either lets the longest unused go, one not used for
// kLevelTextureOldFrames at least; with none that old it is not made (the resolve goes on as without the port).
constexpr size_t kLevelTextureMaxCount = 96;
constexpr uint64_t kLevelTextureMaxBytes = 96ull << 20;
constexpr uint64_t kLevelTextureOldFrames = 120;
constexpr bool LevelTexturesFull(size_t count, uint64_t bytes) {
  return count > kLevelTextureMaxCount || bytes > kLevelTextureMaxBytes;
}
constexpr bool LevelTextureOld(uint64_t used_frame, uint64_t frame, uint64_t limit = kLevelTextureOldFrames) {
  return frame > used_frame && frame - used_frame >= limit;
}

// Whether a CPU lock's guest bytes [first, end) reach the level's: a lock to read only does not count, nor a level whose bytes
// are not known (end 0).
constexpr bool LockWritesLevel(bool read_only, uint32_t first, uint32_t end, uint32_t level_first, uint32_t level_end) {
  return !read_only && first < level_end && level_first < end;
}

}  // namespace renut::gpu
