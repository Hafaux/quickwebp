/* SPDX-License-Identifier: Apache-2.0 */
/* Literal coding with runs of one colour: counts for the prefix codes of a strip. */
#ifndef QUICKWEBP_WRITE_COUNT_H
#define QUICKWEBP_WRITE_COUNT_H
#include "write_search.h"
#include "write_stream.h"

/* Only stop the dense histogram loop when one aligned group of four
 * has a constant value. Shorter repeats are cheap to leave as literals. */
static inline int constant_group(const uint32_t *p) {
  uint32x4_t a = vld1q_u32(p), b = vld1q_u32(p + 4);
  uint32x4_t c = vld1q_u32(p + 8), d = vld1q_u32(p + 12);
  uint32x4_t hi = vpmaxq_u32(vpmaxq_u32(a, b), vpmaxq_u32(c, d));
  uint32x4_t lo = vpminq_u32(vpminq_u32(a, b), vpminq_u32(c, d));
  return vmaxvq_u32(vceqq_u32(hi, lo)) != 0;
}

WRITE_INLINE void tokenize(Strip *strip, const uint32_t *p, int rgb, int alpha) {
  uint32_t *h = strip->hist;
  uint32_t banks[4][CACHE] = {{0}};
  int i = strip->start, end = strip->end;
  count_pixel(h, p[i++], rgb, alpha);
  while (i < end) {
    if (i + 16 <= end && !constant_group(p + i)) {
      WRITE_FOUR
      for (int j = 0; j < 16; j++) count_pixel(banks[j & 3], p[i + j], rgb, alpha);
      i += 16;
      continue;
    }
    int stop = qw_min(i + 16, end);
    while (i < stop) {
      if (i + 2 < end && same_four(p + i - 1) &&
          (rgb || (i + 4 < end && p[i + 3] == p[i] && p[i + 4] == p[i]))) {
        int n = long_run(p + i, qw_min(end - i, 4096));
        copy_pixels(strip, h, i, n, 2);
        i += n;
        break;
      }
      count_pixel(h, p[i++], rgb, alpha);
    }
  }
  for (int j = 0; j < 4; j++)
    for (int k = 0; k < CACHE; k++) h[k] += banks[j][k];
  /* An omitted plane can be live in the global table. */
  if (!rgb || !alpha) {
    unsigned total = 0;
    for (int j = GREEN; j < LENGTH; j++) total += h[j];
    if (!rgb) h[RED] = h[BLUE] = total;
    if (!alpha) h[ALPHA] = total;
  }
}

WRITE_INLINE void regional_counts(const Layout *fmt, Strip *st, const uint32_t *p, int rgb,
                                  int alpha, int fast) {
  /* Fast has two groups, selected solely by alpha activity. In dense
   * spans, alternate histograms keep consecutive identical residuals
   * from waiting on the same counter. */
  uint32_t alternate[2][CACHE];
  if (fast) memset(alternate, 0, sizeof(alternate));
  int w = fmt->pitch, block = 1 << fmt->tile_bits;
  int pos = st->start;
  int size_one = CACHE + slots(fmt);
  for (int y = pos / w; y * w < st->end; y++) {
    const uint8_t *region = fmt->regions + (y >> fmt->tile_bits) * fmt->columns;
    for (int x = 0; x < w; x += block) {
      if (pos >= y * w + x + block) continue;
      uint32_t *h = st->hist + region[x >> fmt->tile_bits] * size_one;
      int end = y * w + span_end(fmt, region, &x, block);
      if (pos >= end) continue;
      int active = alpha && (fmt->modes || h != st->hist);
      uint32_t *other = fast ? alternate[active] : h;
      while (pos + 8 <= end && p[pos] != p[pos + 1]) {
        WRITE_FOUR
        for (int j = 0; j < 8; j++) count_pixel(j & 1 ? other : h, p[pos + j], rgb, active);
        pos += 8;
      }
      while (pos < end) {
        if (pos > st->start && pos + 2 < st->end && same_four(p + pos - 1)) {
          int n = long_run(p + pos, qw_min(st->end - pos, 4096));
          copy_pixels(st, h, pos, n, 2);
          pos += n;
        } else {
          count_pixel(h, p[pos++], rgb, active);
        }
      }
    }
  }
  if (fast)
    for (int group = 0; group < 2; group++)
      for (int i = 0; i < CACHE; i++) st->hist[group * CACHE + i] += alternate[group][i];
}

WRITE_INLINE void packed_counts(const Layout *fmt, Strip *st, uint32_t *p, int alpha) {
  uint32_t cache[2048];
  clear_cache(cache, fmt->cache_bits);
  int w = fmt->pitch, block = 1 << fmt->tile_bits;
  int pos = st->start;
  int size_one = CACHE + slots(fmt);
  for (int y = pos / w; y * w < st->end; y++) {
    const uint8_t *region = fmt->regions + (y >> fmt->tile_bits) * fmt->columns;
    for (int x = 0; x < w; x += block) {
      int end = y * w + qw_min(x + block, w);
      if (pos >= end) continue;
      uint32_t *h = st->hist + region[x >> fmt->tile_bits] * size_one;
      if (end - pos == 8 && p[pos] != p[pos + 1]) {
        WRITE_UNROLL
        for (int j = 0; j < 8; j++)
          packed_one(p + pos + j, p[pos + j], h, cache, fmt->cache_bits,
                     alpha ? fmt->alpha_symbols + pos + j : NULL);
        pos = end;
        continue;
      }
      while (pos < end) {
        if (pos + 3 < st->end && same_four(p + pos) && pos + 1 < end) {
          int n = long_run(p + pos + 1, qw_min(st->end - pos - 1, 4096));
          packed_one(p + pos, p[pos], h, cache, fmt->cache_bits,
                     alpha ? fmt->alpha_symbols + pos : NULL);
          pos++;
          copy_pixels(st, h, pos, n, 2);
          pos += n;
        } else {
          packed_one(p + pos, p[pos], h, cache, fmt->cache_bits,
                     alpha ? fmt->alpha_symbols + pos : NULL);
          pos++;
        }
      }
    }
  }
}

#endif
