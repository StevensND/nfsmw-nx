#pragma once
// renut-ultimate (2026-12-18): the draw thread's host30 ideas, in-run A/B numbers 700-764, and their group targets for a
// steady-scene A/B (the user: stand still in Katamari's hub): 699 = every one of them off; 695 = 700-719, 696 = 720-734,
// 697 = 735-749, 698 = 750-764. An idea is off in the A/B's off half when the A/B word is its own number or its group's.
// Outside an A/B (the word 0) it costs a compare more than the plain test, once a frame where the ideas latch.
namespace banjo::renut_gpu {
// The split of rounds 2 and 4 (2026-12-18): 680-687, each a few
// ideas of one kind. 680: lines asked for ahead (720, 722, 731); 681: the Begin*Vertices draw's looks (721, 723, 725);
// 682: switches and bytes from lines (724, 726, 728, 730, 732, 733); 683: the push, the big flag, the setters' base (727,
// 729, 734); 684: the setters' other device lines (755, 756, 757, 759); 685: list and index lines (753, 758); 686: copies
// on the round line (751, 752, 754, 763, 764); 687: fewer stores and first looks (750, 760, 761, 762).
[[gnu::always_inline]] constexpr int H30Split(int n) {
  switch (n) {
  case 720: case 722: case 731: return 680;
  case 721: case 723: case 725: return 681;
  case 724: case 726: case 728: case 730: case 732: case 733: return 682;
  case 727: case 729: case 734: return 683;
  case 755: case 756: case 757: case 759: return 684;
  case 753: case 758: return 685;
  case 751: case 752: case 754: case 763: case 764: return 686;
  case 750: case 760: case 761: case 762: return 687;
  default: return -1;
  }
}
[[gnu::always_inline]] constexpr bool H30AbOff(int ab, int n) {
  if (ab == n) return true;
  if (ab >= 680 && ab <= 687) return H30Split(n) == ab;
  if (ab < 695 || ab > 699 || n < 700 || n > 764) return false;
  return ab == 699 || ab == (n < 720 ? 695 : n < 735 ? 696 : n < 750 ? 697 : 698);
}
// The test: groups cover exactly their numbers, a single target only itself, 0 (no A/B) nothing.
static_assert(H30AbOff(699, 700) && H30AbOff(699, 764) && !H30AbOff(699, 765) && !H30AbOff(699, 606));
static_assert(H30AbOff(695, 700) && H30AbOff(695, 719) && !H30AbOff(695, 720) && !H30AbOff(695, 764));
static_assert(H30AbOff(696, 720) && H30AbOff(696, 727) && H30AbOff(696, 734) && !H30AbOff(696, 735) && !H30AbOff(696, 719));
static_assert(H30AbOff(697, 735) && H30AbOff(697, 745) && H30AbOff(697, 749) && !H30AbOff(697, 750));
static_assert(H30AbOff(698, 750) && H30AbOff(698, 764) && !H30AbOff(698, 749));
static_assert(H30AbOff(745, 745) && !H30AbOff(745, 746) && !H30AbOff(0, 700) && H30AbOff(0, 0));
static_assert(!H30AbOff(694, 700) && !H30AbOff(700, 701));
// The split: every idea of rounds 2 and 4 in exactly one of 680-687, none of rounds 1 and 3.
constexpr bool H30SplitCovers() {
  for (int n = 700; n <= 764; ++n) {
    const bool split = (n >= 720 && n <= 734) || n >= 750;
    int hits = 0;
    for (int ab = 680; ab <= 687; ++ab) hits += H30AbOff(ab, n) ? 1 : 0;
    if (hits != (split ? 1 : 0)) return false;
  }
  return true;
}
static_assert(H30SplitCovers() && H30AbOff(680, 720) && H30AbOff(687, 762) && !H30AbOff(680, 700) && !H30AbOff(684, 735));
}  // namespace banjo::renut_gpu
