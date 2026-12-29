/**
 * @file    gpu/render/guest_declaration_rule.h
 * @brief   Port 1088 (Enslaved-NX and BAO-NX, 2026-12-26; reworked): how many elements a vertex declaration has that the
 *          game laid out in its own memory (port 624, renut_guest_declaration_read). Checked by
 *          tools/tests/guest_declaration_rule_test.cpp; d3d/hooks/shader.cpp GuestDeclaration calls it.
 *
 * The object as every XDK seen lays it out: Common at +0 (type 5), the element count at +24 (D3DDECL_END not counted), the
 * D3DVERTEXELEMENT9s at +52, 12 bytes each. XGSetVertexDeclaration (XDK 2.0.9328, Enslaved) and an inlined
 * CreateVertexDeclaration (Batman: Arkham Origins) write no D3DDECL_END behind them. Port 624 looked for the end mark first
 * and only then at the count: with none it ran on into whatever lay behind and took garbage as elements (every picture
 * black). Now the count comes first, when it is 1..64 and each element within it looks like one (a stream below 16, a type
 * with its high byte clear); an end mark within the count ends the list there. A count that does not hold leaves the search
 * for the mark in 64 elements, and with no mark there the count word alone, both as before.
 */
#pragma once

#include <cstdint>

namespace renut::gpu {

constexpr uint32_t kGuestDeclarationCountOffset = 24, kGuestDeclarationElementsOffset = 52,
                   kGuestDeclarationElementBytes = 12, kGuestDeclarationMaxElements = 64;

inline uint32_t GuestDeclarationWord(const uint8_t *p) {
  return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
}
// D3DDECL_END is {0xFF, 0, D3DDECLTYPE_UNUSED, 0, 0, 0}. The first XDKs' own code tests the stream alone (burnout-nx, XDK
// 2.0.2417), later ones the type; no real element has either.
constexpr bool GuestElementEnds(uint32_t stream, uint32_t type) { return type == 0xFFFFFFFFu || stream == 0xFFu; }
constexpr bool GuestElementHolds(uint32_t stream, uint32_t type) { return stream < 16u && (type >> 24) == 0; }

// The elements of the declaration at `declaration` (big-endian guest memory; only the elements looked at are read), or 0.
inline uint32_t GuestDeclarationElements(const uint8_t *declaration) {
  const uint8_t *first = declaration + kGuestDeclarationElementsOffset;
  const auto at = [first](uint32_t i) { return first + i * kGuestDeclarationElementBytes; };
  const auto stream = [&](uint32_t i) { return GuestDeclarationWord(at(i)) >> 16; };
  const auto type = [&](uint32_t i) { return GuestDeclarationWord(at(i) + 4); };
  const uint32_t count = GuestDeclarationWord(declaration + kGuestDeclarationCountOffset);
  const bool count_fits = count >= 1 && count <= kGuestDeclarationMaxElements;
  if (count_fits) {
    uint32_t n = 0;
    while (n < count && !GuestElementEnds(stream(n), type(n)) && GuestElementHolds(stream(n), type(n)))
      ++n;
    if (n == count || (n && GuestElementEnds(stream(n), type(n))))
      return n;
  }
  uint32_t n = 0;
  while (n < kGuestDeclarationMaxElements && !GuestElementEnds(stream(n), type(n)))
    ++n;
  if (n < kGuestDeclarationMaxElements)
    return n;
  return count_fits ? count : 0;
}

}  // namespace renut::gpu
