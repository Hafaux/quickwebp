/* SPDX-License-Identifier: Apache-2.0 */
/* Compact VP8 can choose the color under a zero alpha independently.
 * Treat a chroma cell as visible if any of its four pixels is visible.
 * Extending visible colors keeps the chroma upsampler from mixing hidden
 * RGB into the edge. Constant-color cutouts can become flat blocks. */
#ifndef QUICKWEBP_COVERAGE_H
#define QUICKWEBP_COVERAGE_H

#include <arm_neon.h>
#include <string.h>
#include "native/parallel.h"

/* Work on four 4x4 transform blocks in parallel. First copy a visible
 * sample to its missing neighbor, then extend the inner end of each
 * filled pair into the other pair if it is empty. */
static inline uint8x16_t extend_across(uint8x16_t row, uint8x16_t mask) {
  uint8x16_t pair = vbslq_u8(mask, row, vrev16q_u8(row));
  uint16x8_t empty = vceqq_u16(vreinterpretq_u16_u8(mask), vdupq_n_u16(0));
#if defined(__SSE2__) && !defined(__SSSE3__)
  /* SSE2 lacks a byte shuffle. Spread the two inner samples of each
   * 32-bit lane into opposite halves without a scalar table lookup. */
  uint32x4_t p = vreinterpretq_u32_u8(pair);
  uint32x4_t inner = vorrq_u32(vandq_u32(vshrq_n_u32(p, 16), vdupq_n_u32(255)),
                               vandq_u32(vshlq_n_u32(p, 8), vdupq_n_u32(255 << 16)));
  uint8x16_t fill = vreinterpretq_u8_u32(vorrq_u32(inner, vshlq_n_u32(inner, 8)));
#else
  const uint8x16_t from = {2, 2, 1, 1, 6, 6, 5, 5, 10, 10, 9, 9, 14, 14, 13, 13};
  uint8x16_t fill = vqtbl1q_u8(pair, from);
#endif
  return vbslq_u8(vreinterpretq_u8_u16(empty), fill, pair);
}

static inline void extend_down(uint8x16_t p[4], const uint8x16_t mask[4]) {
  uint8x16_t a = vbslq_u8(mask[0], p[0], p[1]);
  uint8x16_t b = vbslq_u8(mask[1], p[1], p[0]);
  uint8x16_t c = vbslq_u8(mask[2], p[2], p[3]);
  uint8x16_t d = vbslq_u8(mask[3], p[3], p[2]);
  uint8x16_t top = vorrq_u8(mask[0], mask[1]);
  uint8x16_t bottom = vorrq_u8(mask[2], mask[3]);
  p[0] = vbslq_u8(top, a, c);
  p[1] = vbslq_u8(top, b, c);
  p[2] = vbslq_u8(bottom, c, b);
  p[3] = vbslq_u8(bottom, d, b);
}

/* Average row-first and column-first extension to avoid an axis bias.
 * A fully hidden 4x4 keeps the visible mean of its macroblock. */
static void extend_color(uint8x16_t p[4], const uint8x16_t mask[4]) {
  uint8x16_t horizontal[4], rows[4], columns = vdupq_n_u8(0);
  for (int i = 0; i < 4; ++i) {
    horizontal[i] = extend_across(p[i], mask[i]);
    rows[i] = vreinterpretq_u8_u32(
        vcgtq_u32(vreinterpretq_u32_u8(mask[i]), vdupq_n_u32(0)));
    columns = vorrq_u8(columns, mask[i]);
  }
  extend_down(horizontal, rows);
  extend_down(p, mask);
  for (int i = 0; i < 4; ++i)
    p[i] = vrhaddq_u8(horizontal[i], extend_across(p[i], columns));

  /* A single four-neighbor average softens the joins between extensions.
   * Clamp the taps at each 4x4 boundary, preserving every visible sample. */
  uint8x16_t above = p[0];
  for (int i = 0; i < 4; ++i) {
    uint8x16_t row = p[i];
#if defined(__SSE2__) && !defined(__SSSE3__)
    uint32x4_t r = vreinterpretq_u32_u8(row);
    uint32x4_t l = vorrq_u32(vshlq_n_u32(r, 8), vandq_u32(r, vdupq_n_u32(255)));
    uint32x4_t z = vorrq_u32(vshrq_n_u32(r, 8), vandq_u32(r, vdupq_n_u32(255u << 24)));
    uint8x16_t h = vhaddq_u8(vreinterpretq_u8_u32(l), vreinterpretq_u8_u32(z));
#else
    const uint8x16_t left = {0, 0, 1, 2, 4, 4, 5, 6, 8, 8, 9, 10, 12, 12, 13, 14};
    const uint8x16_t right = {1, 2, 3, 3, 5, 6, 7, 7, 9, 10, 11, 11, 13, 14, 15, 15};
    uint8x16_t h = vhaddq_u8(vqtbl1q_u8(row, left), vqtbl1q_u8(row, right));
#endif
    uint8x16_t v = vhaddq_u8(above, p[qw_min(i + 1, 3)]);
    p[i] = vbslq_u8(mask[i], row, vrhaddq_u8(h, v));
    above = row;
  }
}

static inline unsigned cover_full(uint8_t *y, uint8_t *u, uint8_t *v,
                                  const uint8_t *a, int width, unsigned pixels) {
  const int half = (width + 1) / 2;
  uint16x8_t opacity = vdupq_n_u16(0);
  uint8x16_t any = vdupq_n_u8(0), keep[16];
  for (int j = 0; j < 16; ++j) {
    uint8x16_t alpha = vld1q_u8(a + j * width);
    opacity = vpadalq_u8(opacity, alpha);
    keep[j] = vcgtq_u8(alpha, vdupq_n_u8(0));
    any = vsubq_u8(any, keep[j]);
  }
  unsigned count = vaddlvq_u8(any);
  if (!count) return 0;
  unsigned mean = (vaddvq_u16(opacity) + pixels - 1) / pixels;
  if (count == pixels) return mean;

  uint16x8_t sum = vdupq_n_u16(0);
  for (int j = 0; j < 16; ++j)
    sum = vpadalq_u8(sum, vandq_u8(keep[j], vld1q_u8(y + j * width)));
  uint8x16_t value = vdupq_n_u8((uint8_t)((vaddvq_u16(sum) + count / 2) / count));
  for (int i = 0; i < 16; i += 4) {
    uint8x16_t p[4];
    for (int j = 0; j < 4; ++j)
      p[j] = vbslq_u8(keep[i + j], vld1q_u8(y + (i + j) * width), value);
    extend_color(p, keep + i);
    for (int j = 0; j < 4; ++j) vst1q_u8(y + (i + j) * width, p[j]);
  }
  uint8x8_t cells[8], used = vdup_n_u8(0);
  uint16x8_t su = vdupq_n_u16(0), sv = vdupq_n_u16(0);
  for (int j = 0; j < 8; ++j) {
    uint8x16_t row = vorrq_u8(keep[2 * j], keep[2 * j + 1]);
    cells[j] = vpmax_u8(vget_low_u8(row), vget_high_u8(row));
    used = vsub_u8(used, cells[j]);
    su = vaddw_u8(su, vand_u8(cells[j], vld1_u8(u + j * half)));
    sv = vaddw_u8(sv, vand_u8(cells[j], vld1_u8(v + j * half)));
  }
  unsigned n = vaddv_u8(used);
  uint8x8_t cu = vdup_n_u8((uint8_t)((vaddvq_u16(su) + n / 2) / n));
  uint8x8_t cv = vdup_n_u8((uint8_t)((vaddvq_u16(sv) + n / 2) / n));
  /* Pack two U and two V squares together for the same extension. */
  for (int i = 0; i < 8; i += 4) {
    uint8x16_t p[4], mask[4];
    for (int j = 0; j < 4; ++j) {
      int pos = (i + j) * half;
      mask[j] = vcombine_u8(cells[i + j], cells[i + j]);
      uint8x16_t uv = vcombine_u8(vld1_u8(u + pos), vld1_u8(v + pos));
      p[j] = vbslq_u8(mask[j], uv, vcombine_u8(cu, cv));
    }
    extend_color(p, mask);
    for (int j = 0; j < 4; ++j) {
      vst1_u8(u + (i + j) * half, vget_low_u8(p[j]));
      vst1_u8(v + (i + j) * half, vget_high_u8(p[j]));
    }
  }
  return mean;
}

/* Transparent padding lets the last transform in an odd-sized image
 * use the same visible samples and extension rules as interior blocks. */
static unsigned cover_partial(uint8_t *y, uint8_t *u, uint8_t *v, const uint8_t *a,
                              int width, int cols, int rows) {
  uint8_t py[256] = {0}, pa[256] = {0}, pu[64] = {0}, pv[64] = {0};
  int half = (width + 1) / 2, cells = (cols + 1) / 2;
  for (int j = 0; j < rows; ++j) {
    memcpy(pa + 16 * j, a + width * j, cols);
    memcpy(py + 16 * j, y + width * j, cols);
  }
  for (int j = 0; j * 2 < rows; ++j) {
    memcpy(pu + 8 * j, u + half * j, cells);
    memcpy(pv + 8 * j, v + half * j, cells);
  }
  unsigned mean = cover_full(py, pu, pv, pa, 16, (unsigned)(cols * rows));
  for (int j = 0; j < rows; ++j) memcpy(y + width * j, py + 16 * j, cols);
  for (int j = 0; j * 2 < rows; ++j) {
    memcpy(u + half * j, pu + 8 * j, cells);
    memcpy(v + half * j, pv + 8 * j, cells);
  }
  return mean;
}

typedef struct {
  uint8_t *y, *u, *v, *coverage;
  const uint8_t *a;
  int width, height, cols, rows, jobs;
} CoverJob;

static void cover_rows(void *context, size_t rank) {
  const CoverJob *p = context;
  int first = (int)rank * p->rows / p->jobs;
  int end = (int)(rank + 1) * p->rows / p->jobs;
  const int width = p->width;
  for (int r = first; r < end; ++r) {
    int h = qw_min(p->height - r * 16, 16);
    for (int c = 0; c < p->cols; ++c) {
      int w = qw_min(width - c * 16, 16);
      int y = (r * width + c) * 16;
      int uv = (r * ((width + 1) / 2) + c) * 8;
      unsigned mean = w == 16 && h == 16
          ? cover_full(p->y + y, p->u + uv, p->v + uv, p->a + y, width, 256)
          : cover_partial(p->y + y, p->u + uv, p->v + uv, p->a + y, width, w, h);
      p->coverage[r * p->cols + c] = (uint8_t)mean;
      if (!mean) {
        /* Quantizer analysis also sees the hidden samples. Keep random
         * invisible input from changing the settings of visible tiles. */
        for (int j = 0; j < h; ++j) memset(p->y + y + j * width, 16, w);
        for (int j = 0; j * 2 < h; ++j) {
          int i = uv + j * ((width + 1) / 2);
          memset(p->u + i, 128, (w + 1) / 2);
          memset(p->v + i, 128, (w + 1) / 2);
        }
      }
    }
  }
}

static void cover_image(uint8_t *y, uint8_t *u, uint8_t *v, const uint8_t *a,
                        int width, int height, int workers, uint8_t *coverage) {
  int cols = (width + 15) / 16, rows = (height + 15) / 16;
  int jobs = qw_min(rows, qw_workers(workers, cols * rows, 128));
  CoverJob job = {y, u, v, coverage, a, width, height, cols, rows, jobs};
  qw_parallel(jobs, &job, cover_rows);
}

#endif
