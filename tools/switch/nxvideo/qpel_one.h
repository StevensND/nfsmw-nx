// Port 1927 (host code round, 2026-12-28): FFmpeg's quarter-sample motion (libavcodec/qpeldsp.c, LGPL 2.1 or later) as one function for its 96
// positions, in the place of 96 functions (74 KB). Written for this shim from what those give: tools/tests/nxvideo_less_test.py compares.
//
// In a movie only WMV3 has these tables, and it moves its own blocks with vc1dsp.c: ff_mpv_motion calls them for the macroblocks that
// error_resilience.c conceals in a damaged picture.
#pragma once

#include <stddef.h>
#include <stdint.h>

typedef void (*nxv_qpel_func)(uint8_t *dst, const uint8_t *src, ptrdiff_t stride);
// libavcodec/qpeldsp.h's QpelDSPContext: [0] blocks of 16 by 16, [1] of 8 by 8; [x + 4 * y] in quarters of a sample.
typedef struct NxvQpelTables {
  nxv_qpel_func put[2][16], avg[2][16], put_no_rnd[2][16];
} NxvQpelTables;

enum { NXV_QPEL_8 = 16, NXV_QPEL_AVG = 32, NXV_QPEL_NO_RND = 64 };

// MPEG-4's filter between sample i and the next, along `step`; past the block's n + 1 samples it reads them back from the edge.
static inline int nxv_qpel_tap(const uint8_t *s, ptrdiff_t step, int i, int n, int round) {
#define S(k) s[step * ((k) < 0 ? -1 - (k) : (k) > n ? 2 * n + 1 - (k) : (k))]
  const int v = ((S(i) + S(i + 1)) * 20 - (S(i - 1) + S(i + 2)) * 6 + (S(i - 2) + S(i + 3)) * 3 - (S(i - 3) + S(i + 4)) + round) >> 5;
#undef S
  return v < 0 ? 0 : v > 255 ? 255 : v;
}

static __attribute__((noinline, cold)) void nxv_qpel_any(uint8_t *dst, const uint8_t *src, ptrdiff_t stride, int at) {
  uint8_t half[17 * 16];
  const int x = at & 3, y = at >> 2 & 3, n = at & NXV_QPEL_8 ? 8 : 16, up = !(at & NXV_QPEL_NO_RND);
  for (int r = 0; r < n + !!y; r++, src += stride)
    for (int c = 0; c < n; c++) {
      int v = x ? nxv_qpel_tap(src, 1, c, n, 15 + up) : src[c];
      if (x & 1) v = (v + src[c + (x >> 1)] + up) >> 1;
      half[r * 16 + c] = (uint8_t)v;
    }
  for (int r = 0; r < n; r++, dst += stride)
    for (int c = 0; c < n; c++) {
      int v = y ? nxv_qpel_tap(half + c, 16, r, n, 15 + up) : half[r * 16 + c];
      if (y & 1) v = (v + half[(r + (y >> 1)) * 16 + c] + up) >> 1;
      dst[c] = (uint8_t)(at & NXV_QPEL_AVG ? (dst[c] + v + 1) >> 1 : v);
    }
}

#define NXV_QPEL_EACH(F, k)                                                                                                          \
  F(k, 0) F(k, 1) F(k, 2) F(k, 3) F(k, 4) F(k, 5) F(k, 6) F(k, 7) F(k, 8) F(k, 9) F(k, 10) F(k, 11) F(k, 12) F(k, 13) F(k, 14) F(k, 15)
#define NXV_QPEL_KINDS(F) F(put, 0) F(avg, NXV_QPEL_AVG) F(put_no_rnd, NXV_QPEL_NO_RND)
#define NXV_QPEL_AT(k, i)                                                                                                            \
  static void nxv_qpel_##k##16_##i(uint8_t *dst, const uint8_t *src, ptrdiff_t stride) { nxv_qpel_any(dst, src, stride, nxv_at_##k + i); } \
  static void nxv_qpel_##k##8_##i(uint8_t *dst, const uint8_t *src, ptrdiff_t stride) { nxv_qpel_any(dst, src, stride, nxv_at_##k + i + NXV_QPEL_8); }
#define NXV_QPEL_KIND(k, flag) enum { nxv_at_##k = flag }; NXV_QPEL_EACH(NXV_QPEL_AT, k)
NXV_QPEL_KINDS(NXV_QPEL_KIND)

static inline void nxv_qpel_tables(NxvQpelTables *c) {
#define NXV_QPEL_SET(k, i) c->k[0][i] = nxv_qpel_##k##16_##i, c->k[1][i] = nxv_qpel_##k##8_##i;
#define NXV_QPEL_SETS(k, flag) NXV_QPEL_EACH(NXV_QPEL_SET, k)
  NXV_QPEL_KINDS(NXV_QPEL_SETS)
}
