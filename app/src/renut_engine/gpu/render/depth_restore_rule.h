/**
 * @file    gpu/render/depth_restore_rule.h
 * @brief   Port 1262 (MPayne3-nx, maafeu, 2026-12-26; reworked): when the EDRAM depth restore is drawn (render/draw.cpp
 *          DepthRestoreGatherLocked). Checked by tools/tests/depth_restore_rule_test.cpp.
 *
 * The restore (sasrt_renut_depth_restore) writes a depth target from the words a colour target drew over the same EDRAM.
 * It was drawn as soon as a draw had the depth target bound, also when nothing read the depth before the next clear (Max
 * Payne 3: half of them, 7 of 54 ms a frame on its console by its author's count). Held instead: the colour target is
 * noted as the depth target's held source, and the restore is drawn before the first use of the depth image: a draw that
 * tests or writes depth or stencil, a resolve of it, a clear that leaves any of it, its source going. A clear of all of
 * its depth and stencil drops it. A colour target written again while it is held is read once, as it is at the use: what
 * the restores drawn at once would have ended with, and what the console's one EDRAM holds. The write order
 * (HostSurface::write_seq, restored_from_seq) is noted when it is held, as if it had been drawn then: a colour target
 * written between the two is still found newer.
 */
#pragma once

#include <cstdint>
#include <string_view>

namespace renut::gpu {

// A draw that uses its depth target: the stencil test, or a Z test that can fail (ZFUNC not ALWAYS) or writes
// (RB_DEPTHCONTROL bits 0, 1, 4-6, 2). As DropSmallerDepth asks it, and render/pipeline.cpp leaves the other tests off.
constexpr bool DrawUsesDepth(uint32_t depth_control) {
  return (depth_control & 1u) || ((depth_control & 2u) && (((depth_control >> 4) & 7u) != 7u || (depth_control & 4u)));
}

// What to do for a depth target a pass has bound: draw the held restore, then the one from the newest colour (in this
// order), and whether that colour is held from now on instead.
struct DepthRestoreStep {
  bool draw_held = false, draw_source = false, hold_source = false;
};
// 'uses': this pass uses the depth now. 'held': a restore is held; 'source': a colour target newer than the depth target
// was found, 'same': it is the held one.
constexpr DepthRestoreStep DepthRestoreStepOf(bool lazy, bool uses, bool held, bool source, bool same) {
  const bool other_held = held && !(source && same);
  if (!lazy || uses)
    return {other_held, source, false};
  // Another colour target wrote the EDRAM after the held one: the two may cover different parts, so the held one first.
  return source ? DepthRestoreStep{other_held, false, true} : DepthRestoreStep{};
}

// A clear of a depth target with a held restore: drop it (every depth and stencil texel is written over), or draw it first.
constexpr bool DepthRestoreDropped(bool drop_on, uint32_t clear_flags, bool whole) {
  return drop_on && whole && (clear_flags & 0x30u) == 0x30u;
}

// Port 1263 (MPayne3-nx, renut_restore_stencil_by_depth): "7F:FF", the stencil where the word's depth bits are 0 and
// elsewhere, two hexadecimal bytes. False: empty, or not of that form.
constexpr bool ParseStencilByDepth(std::string_view text, uint32_t &zero, uint32_t &other) {
  const auto hex = [](char c) {
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
  };
  if (text.size() != 5 || text[2] != ':')
    return false;
  const int a = hex(text[0]), b = hex(text[1]), c = hex(text[3]), d = hex(text[4]);
  if (a < 0 || b < 0 || c < 0 || d < 0)
    return false;
  zero = uint32_t(a * 16 + b);
  other = uint32_t(c * 16 + d);
  return true;
}

// shaders/host/restore_select.hlsli's code: a pass's kind and, with 'by_depth', the two values above.
constexpr uint32_t RestoreSelectCode(uint32_t kind, bool by_depth, uint32_t zero, uint32_t other) {
  return by_depth ? kind | 16u | (zero & 0xFFu) << 5 | (other & 0xFFu) << 13 : kind;
}

// Whether the host's depth is above 0 exactly where the word's 24 depth bits are not 0: a 24-bit unorm target rounds the
// smallest 20e4 depths to 0.
constexpr bool StencilByDepthExact(bool host_float_depth, bool guest_float_depth) {
  return host_float_depth || !guest_float_depth;
}

}  // namespace renut::gpu
