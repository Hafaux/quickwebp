/* SPDX-License-Identifier: Apache-2.0 */

/* How well the source neighbours of a macroblock predict its chroma. */
#ifndef QUICKWEBP_ANALYZE_CHROMA_H
#define QUICKWEBP_ANALYZE_CHROMA_H
#include <arm_neon.h>
#include <stdint.h>

#include "vp8/forward.h"

/* Coefficient magnitudes in steps of eight. */
static inline uint8x16x2_t qw_magnitudes(int16x8_t r[4]) {
  qw_forward_pair(r);
  uint8x8_t s[4];
  for (int i = 0; i < 4; ++i)
    s[i] = vqshrn_n_u16(vreinterpretq_u16_s16(vabsq_s16(r[i])), 3);
  const uint8x16x2_t out = {{vcombine_u8(s[0], s[1]), vcombine_u8(s[2], s[3])}};
  return out;
}

static inline int qw_count(const uint8x16_t c[8], int value) {
  const uint8x16_t v = vdupq_n_u8((uint8_t)value);
  uint8x16_t n = vceqq_u8(c[0], v);
  for (int i = 1; i < 8; ++i) n = vaddq_u8(n, vceqq_u8(c[i], v));
  return vaddvq_u8(vsubq_u8(vdupq_n_u8(0), n)); /* at most 128 */
}

/* The largest magnitude over the most common one's count. Prediction that
 * leaves a few strong coefficients scores low, a broad spectrum scores high.
 * The result is zero for a flat residual and at most 15810. */
static inline int qw_spread(const uint8x16_t c[8]) {
  uint8x16_t top = c[0];
  for (int i = 1; i < 8; ++i) top = vmaxq_u8(top, c[i]);
  const int last = vmaxvq_u8(top);
  int most = qw_count(c, 0), left = 128 - most;
  /* Bin 31 collects every value >= 31. Stop earlier if even all
   * remaining samples together cannot beat the current mode. */
  for (int i = 1; left > most && i < 31; ++i) {
    const int n = qw_count(c, i);
    left -= n;
    if (n > most) most = n;
  }
  return 510 * (last > 31 ? 31 : last) / (left > most ? left : most);
}

typedef struct {
  uint8x8_t row[8];
} qw_tile;

static inline uint8x8_t qw_last_column(const qw_tile *t) {
  uint16x4_t a[4];
  for (int i = 0; i < 4; ++i)
    a[i] = vreinterpret_u16_u8(vtrn2_u8(t->row[2 * i], t->row[2 * i + 1]));
  const uint32x2_t b = vreinterpret_u32_u16(vtrn2_u16(a[0], a[1]));
  const uint32x2_t c = vreinterpret_u32_u16(vtrn2_u16(a[2], a[3]));
  return vreinterpret_u8_u32(vtrn2_u32(b, c));
}

/* Both predictions are exact when every sample and both predictor edges
 * match the shared corner. Reject unequal edges before scanning the tile. */
static inline int qw_matches(const qw_tile *src, uint8x8_t above, uint8x8_t left,
                             int corner) {
  if (vget_lane_u64(vreinterpret_u64_u8(above), 0) !=
      vget_lane_u64(vreinterpret_u64_u8(left), 0)) return 0;
  const uint8x8_t ref = vdup_n_u8((uint8_t)corner);
  uint8x8_t d = veor_u8(above, ref);
  for (int i = 0; i < 8; ++i) d = vorr_u8(d, veor_u8(src->row[i], ref));
  return !vget_lane_u64(vreinterpret_u64_u8(d), 0);
}

/* One 8x8 plane tile and its source neighbours. The frame has 127 above it
 * and 129 to its left, and the corner belongs to the row above except in the
 * first column (RFC 6386 section 12.2). */
static inline void qw_residuals(const qw_tile *src, uint8x8_t above,
                                uint8x8_t left, int corner, int has_up,
                                int has_left, uint8x16_t dc[4],
                                uint8x16_t tm[4]) {
  int sum = 0;
  if (has_up) sum += vaddlv_u8(above);
  if (has_left) sum += vaddlv_u8(left);
  const int mean = has_up && has_left   ? (sum + 8) >> 4
                   : has_up || has_left ? (sum + 4) >> 3
                                        : 128;
  const uint8x8_t flat = vdup_n_u8((uint8_t)mean);
  const int16x8_t base = vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(above)),
                                   vdupq_n_s16((int16_t)corner));
  uint8_t side[8];
  vst1_u8(side, left);
  for (int half = 0; half < 2; ++half) {
    int16x8_t a[4], b[4];
    for (int i = 0; i < 4; ++i) {
      const int y = 4 * half + i;
      const uint8x8_t guess =
          vqmovun_s16(vaddq_s16(base, vdupq_n_s16(side[y])));
      a[i] = vreinterpretq_s16_u16(vsubl_u8(src->row[y], flat));
      b[i] = vreinterpretq_s16_u16(vsubl_u8(src->row[y], guess));
    }
    const uint8x16x2_t s = qw_magnitudes(a), t = qw_magnitudes(b);
    dc[2 * half] = s.val[0];
    dc[2 * half + 1] = s.val[1];
    tm[2 * half] = t.val[0];
    tm[2 * half + 1] = t.val[1];
  }
}
#endif
