/* SPDX-License-Identifier: Apache-2.0 */
/* A bounded survey of the source guides transform and dictionary choices. */
#ifndef QUICKWEBP_WRITE_TUNE_H
#define QUICKWEBP_WRITE_TUNE_H
#include "write_strip.h"

typedef struct {
  int kind; /* See attempt(). */
  int decorrelate;
  int cross;
  int cache;
  int sparse;
  int local;
  int raw;
  int full;
  int noisy;  /* Errors are about as large as the values. */
  int flat;   /* Mostly equal to what prediction gives. */
  int refine; /* 1 or 2: finish with refine(), if that takes less than `limit` bytes. */
  size_t limit;
  size_t enough; /* If not refined: only find the size if it is less than this. */
  int smooth; /* Mostly gradients: many steps, and few larger than one. */
} Survey;

/* Piecewise-linear interpolation of n log2(n). */
static unsigned weight(unsigned n) {
  if (n < 2) return 0;
  unsigned k = 31 - __builtin_clz(n);
  return n * k + ((n - (1u << k)) << 1);
}

static Survey survey(const uint8_t *rgba, int width, int height, size_t stride) {
  Survey s = {.decorrelate = 1};
  if (width < 2 || height < 2) return s;
  unsigned counts[5][256] = {{0}};
  int equal = 0, grey = 0, small = 0, total = 0, alpha = 0;
  /* Compare repetition of colours and their surroundings with the number
   * of prediction errors. Periodic patterns can be cheaper in source space. */
  uint32_t colours[2048] = {0}, pairs[2048] = {0};
  int misses = 0, repeated = 0, magnitude = 0;
  int samples = qw_min(height - 1, 16);
  int span = qw_min(width - 1, 128);
  for (int i = 0; i < samples; i++) {
    int y = 1 + (height - 1) * (2 * i + 1) / (2 * samples);
    int x0 = 1 + ((i * 13 + 5) & 15) * (width - 1 - span) / 15;
    const uint8_t *p = rgba + (size_t)y * stride + 4 * x0;
    for (int x = 0; x < span; x++, p += 4) {
      uint32_t cur = read_pixel(p), left = read_pixel(p - 4);
      uint32_t top = read_pixel(p - stride);
      uint32_t corner = read_pixel(p - stride - 4);
      uint32_t pred = gap(left, corner) > gap(top, corner) ? left : top;
      uint32_t delta = minus_pixel(cur, pred);
      uint32_t diff = decorrelate(delta);
      int r = (int8_t)diff, g = (int8_t)(diff >> 8), b = (int8_t)(diff >> 16);
      int ci = (cur * 0x9e3779b9u) >> 21;
      int pi = ((cur * 197u + left * 17u + corner) * 0x9e3779b9u) >> 21;
      misses += colours[ci] != cur;
      colours[ci] = cur;
      repeated += pairs[pi] == cur;
      pairs[pi] = cur;
      magnitude += abs(r) + abs(g) + abs(b);
      equal += cur == pred;
      grey += !(r | b);
      small += abs(r) + abs(g) + abs(b) < 4;
      alpha |= (cur >> 24) != 255;
      counts[0][delta & 255]++;
      counts[1][(delta >> 16) & 255]++;
      counts[2][r & 255]++;
      counts[3][b & 255]++;
      counts[4][(b - ((r * 12) >> 5)) & 255]++;
      total++;
    }
  }
  int gain[5] = {0};
  for (int i = 0; i < 5; i++)
    for (int x = 0; x < 256; x++) gain[i] += weight(counts[i][x]);
  int benefit = gain[4] - gain[3];
  s.decorrelate = gain[0] + gain[1] <= gain[2] + qw_max(gain[3], gain[4]);
  s.cross = (s.decorrelate && benefit > total / 40) ? 12 : 0;

  const int changes = total - equal;
  const int fine = small - equal;
  const int neutral = grey - equal;
  const int large = width * height > 4096;
  s.noisy = magnitude > 150 * total;
  s.flat = 5 * equal > 3 * total;
  s.smooth = 20 * small >= 19 * total && 4 * changes > total;
  if (total >= 128 && changes > 0) {
    /* Repeated colour triples, sharp flat artwork and sparse outlines often
     * lose useful repetitions after prediction. Parse these directly. */
    if ((10 * misses < 3 * changes && 2 * neutral < changes && 5 * fine < changes) ||
        ((repeated - equal) * 12 > total && 2 * misses < changes && 2 * fine < changes) ||
        (12 * changes < total && 6 * fine < changes && magnitude > changes * 35 && !alpha)) {
      s.raw = 1;
      s.cache = 11;
      return s;
    }
    /* Estimate colour variety among changing pixels. Smooth shading
     * revisits nearby colours, so allow more cache hits when the steps
     * are small. Transparent borders also leave fewer samples to judge. */
    int shaded = alpha && 3 * changes > total && 3 * fine > changes;
    /* Local colour maps start from green-subtracted errors. Leave
     * smooth, independent channels to the global predictor. */
    int textured = s.decorrelate ? 5 * fine < 3 * changes : 2 * fine < changes;
    if (large && textured && (5 * changes > 3 * total || shaded) &&
        5 * misses + fine > 4 * changes && 4 * neutral < changes) {
      s.local = 1;
      return s;
    }
    /* Where flat fills alternate with smooth gradients, repeated short
     * residuals cost fewer bits as cache hits than as length-distance
     * pairs. Regular ramps and grids have very few distinct errors.
     * Keep searching for long stretches that repeat verbatim there. */
    if (!alpha && 2 * equal > total && 2 * neutral < changes && 2 * fine >= changes) {
      /* Fine chroma errors alone span at most seven values (-3 to 3).
       * Require more than that, ignoring isolated outliers. */
      int variety = 0;
      for (int x = 0; x < 256; x++) variety += counts[2][x] + counts[3][x] >= 2;
      if (variety >= 8) {
        if (2 * misses > changes && 4 * fine > 3 * changes) s.decorrelate = 1;
        s.local = large && 3 * fine < 2 * changes;
        s.cache = 9;
        return s;
      }
    }
    if (grey * 100 > total * 97 && 5 * small > 4 * total) {
      s.cache = 9;
      return s;
    }
  }
  int recurring = misses * 2 < total && (5 * equal < total || repeated > 2 * equal);
  int limited = grey * 3 > total || equal * 4 > total || small * 5 > total * 2 ||
                (small * 4 > total && grey * 5 > total);
  s.cache = recurring || limited ? 11 : 0;
  s.sparse = 2 * equal > total;
  s.local = large && (grey * 8 < total || (alpha && !s.decorrelate));
  if (recurring && neutral * 4 < changes && !alpha) s.local = 0;
  if (alpha && changes * 5 > 2 * total && 3 * fine < changes && 5 * neutral < changes) {
    s.cache = equal * 3 > total && fine * 10 < changes ? 11 : 0;
    s.local = large;
  }
  if (alpha && changes * 5 < total && large) s.local = fine * 3 < changes;
  return s;
}

/* Signed 3.5 coefficient red -> blue, with the multiplication done before
 * reducing modulo 256. At this stage red and blue are chroma residuals. */
static inline uint8x16_t rotate_colour(uint8x16_t c, int amount) {
  int32x4_t old = vreinterpretq_s32_u8(c);
  int32x4_t red = vshrq_n_s32(vshlq_n_s32(old, 24), 24);
  int32x4_t db = vshrq_n_s32(vmulq_n_s32(red, amount), 5);
  uint32x4_t shifted =
      vandq_u32(vshlq_n_u32(vreinterpretq_u32_s32(db), 16), vdupq_n_u32(0xff0000u));
  return vsubq_u8(c, vreinterpretq_u8_u32(shifted));
}

/* Fractional coefficients use signed 3.5 fixed point. Each product is
 * rounded down independently, before the two blue corrections are added. */
static inline int8x8_t scale8(int8x8_t x, int coeff) {
  return vshrn_n_s16(vmull_s8(x, vdup_n_s8((int8_t)coeff)), 5);
}

static inline uint8x8_t short_loss(int8x8_t x) {
  return vmin_u8(vreinterpret_u8_s8(vabs_s8(x)), vdup_n_u8(8));
}

/* Test independent colour predictors for the red and blue residuals. The
 * clipped error limits the influence of a sharp edge on the rest of a
 * block. The all-zero tuple gets a small preference to keep the map cheap. */
static uint32_t colour_tile(uint32_t *p, int width) {
  static const int8_t green[] = {0, -32, -16, -8, 8, 16};
  static const int8_t red[] = {12, 32, -16, -32, 24};
  uint8x8_t sr[6] = {0}, sb[11] = {0};
  for (int i = 0; i < 8; i++) {
    int8x8x4_t c = vld4_s8((const int8_t *)(p + i * width));
    WRITE_UNROLL
    for (int k = 0; k < 6; k++) {
      int8x8_t d = scale8(c.val[1], green[k]);
      sr[k] = vadd_u8(sr[k], short_loss(vsub_s8(c.val[0], d)));
      sb[k] = vadd_u8(sb[k], short_loss(vsub_s8(c.val[2], d)));
    }
    WRITE_UNROLL
    for (int k = 0; k < 5; k++) {
      int8x8_t d = scale8(c.val[0], red[k]);
      sb[6 + k] = vadd_u8(sb[6 + k], short_loss(vsub_s8(c.val[2], d)));
    }
  }
  int ir = 0, ib = 0, best_r = vaddlv_u8(sr[0]) - 7, best_b = vaddlv_u8(sb[0]) - 7;
  WRITE_UNROLL
  for (int k = 1; k < 6; k++) {
    int cost = vaddlv_u8(sr[k]);
    if (cost < best_r) best_r = cost, ir = k;
  }
  WRITE_UNROLL
  for (int k = 1; k < 11; k++) {
    int cost = vaddlv_u8(sb[k]);
    if (cost < best_b) best_b = cost, ib = k;
  }
  if (!(ir | ib)) return 0;
  int gr = green[ir], gb = ib < 6 ? green[ib] : 0, rb = ib < 6 ? 0 : red[ib - 6];
  for (int i = 0; i < 8; i++) {
    int8x8x4_t c = vld4_s8((const int8_t *)(p + i * width));
    int8x8_t db = vadd_s8(scale8(c.val[1], gb), scale8(c.val[0], rb));
    c.val[0] = vsub_s8(c.val[0], scale8(c.val[1], gr));
    c.val[2] = vsub_s8(c.val[2], db);
    vst4_s8((int8_t *)(p + i * width), c);
  }
  return ((uint32_t)(uint8_t)gr << 16) | ((uint32_t)(uint8_t)gb << 8) | (uint8_t)rb;
}
#endif
