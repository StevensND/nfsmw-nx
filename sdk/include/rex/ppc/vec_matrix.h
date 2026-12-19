// renut-ultimate (2026-12-13, game-code ideas 147 and 148): the XDK's 4x4 matrix products without the transposition and
// without pairwise adds, bit for bit what its dot products give.
//
// XMMatrixMultiply and XMVector4Transform (and the games' own copies of them) transpose one matrix with vmrghw / vmrglw
// and make each element of the result as a dot product: element i of a row is, with p[j] = B[j] * R[j][i],
//
//   (p[0] + p[1]) + (p[2] + p[3])                  (j: the lanes of the generated code's register layout, 0 first)
//
// rex_dp_ps_'s two pairwise adds. The four elements of a row need the same products, one per lane, so the row is
//
//   ((B[0] * R[0]) + (B[1] * R[1])) + ((B[2] * R[2]) + (B[3] * R[3]))        B[j] in every lane, R[j] a row as it lies
//
// in memory: the same products (the same operand first, which is what picks a NaN), the same sums in the same order, in
// the same flush mode. Four multiplies and three adds of plain lanes a row (5 cycles each on the A57, two a cycle) where
// there were four multiplies, eight pairwise adds (8 cycles, dependent in twos) and three zips, and no transposition. The
// products are never fused with the adds (vmulq and vaddq, as rex_dp_ps_'s).
#pragma once

#include <simde/x86/sse4.1.h>

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

namespace rex::ppc {

// B's lane J in every lane.
template <int J>
[[gnu::always_inline]] inline simde__m128 VecSplatLane(simde__m128 b) {
#if defined(__aarch64__)
  return simde__m128_from_neon_f32(vdupq_laneq_f32(simde__m128_to_neon_f32(b), J));
#else
  return simde_mm_shuffle_ps(b, b, SIMDE_MM_SHUFFLE(J, J, J, J));
#endif
}

// One row: the four dot products of b with the columns whose lanes j are r0, r1, r2, r3 (r[j][i]: lane j of column i).
[[gnu::always_inline]] inline simde__m128 VecMatRow(simde__m128 b, simde__m128 r0, simde__m128 r1, simde__m128 r2,
                                                    simde__m128 r3) {
  const simde__m128 t0 = simde_mm_add_ps(simde_mm_mul_ps(VecSplatLane<0>(b), r0), simde_mm_mul_ps(VecSplatLane<1>(b), r1));
  const simde__m128 t1 = simde_mm_add_ps(simde_mm_mul_ps(VecSplatLane<2>(b), r2), simde_mm_mul_ps(VecSplatLane<3>(b), r3));
  return simde_mm_add_ps(t0, t1);
}

// The same where b is the dot products' second operand (which operand's NaN a product takes).
[[gnu::always_inline]] inline simde__m128 VecMatRowSwapped(simde__m128 b, simde__m128 r0, simde__m128 r1, simde__m128 r2,
                                                           simde__m128 r3) {
  const simde__m128 t0 = simde_mm_add_ps(simde_mm_mul_ps(r0, VecSplatLane<0>(b)), simde_mm_mul_ps(r1, VecSplatLane<1>(b)));
  const simde__m128 t1 = simde_mm_add_ps(simde_mm_mul_ps(r2, VecSplatLane<2>(b)), simde_mm_mul_ps(r3, VecSplatLane<3>(b)));
  return simde_mm_add_ps(t0, t1);
}

}  // namespace rex::ppc
