/* SPDX-License-Identifier: Apache-2.0 */
/* What all parts of the writer share: the layout of an image, and the strips that it is divided
 * into, whose borders do not depend on the number of workers. */
#ifndef QUICKWEBP_WRITE_STRIP_H
#define QUICKWEBP_WRITE_STRIP_H
#include <arm_neon.h>
#include <stdlib.h>
#include <string.h>
#include "core/frame.h"
#include "core/parallel.h"

#if defined(__clang__)
#define WRITE_UNROLL _Pragma("clang loop unroll(full)")
#define WRITE_FOUR _Pragma("clang loop unroll_count(4)")
#elif defined(__GNUC__)
#define WRITE_UNROLL _Pragma("GCC unroll 16")
#define WRITE_FOUR _Pragma("GCC unroll 4")
#else
#define WRITE_UNROLL
#define WRITE_FOUR
#endif
#if defined(__GNUC__) || defined(__clang__)
#define WRITE_INLINE static inline __attribute__((always_inline))
#else
#define WRITE_INLINE static inline
#endif

#include "format.h"
#include "write_codes.h"
#include "write_filter.h"

/* Width and height describe the original frame. Pitch describes the
 * entropy image, whose width changes when several indices share a byte. */
typedef struct {
  int width, height, pitch;
  const uint8_t *mask;
  int transparency;
  int green, predictor, cross, packed;
  int entries;
  const uint32_t *palette;
  int tile_bits, columns, blocks;
  int region_shift; /* Tiles of `regions` are larger by so many bits. */
  int refined;
  const uint8_t *modes;
  const uint32_t *coefficients;
  int groups, cache_bits;
  const uint8_t *regions;
  uint16_t *alpha_symbols;
  size_t enough, limit; /* Only emit sizes in [enough, limit). Zero means no bound. */
} Layout;

static inline int slots(const Layout *fmt) {
  return fmt->cache_bits ? 1 << fmt->cache_bits : 0;
}

static inline int region_bits(const Layout *fmt) {
  return fmt->tile_bits + fmt->region_shift;
}

static inline int region_columns(const Layout *fmt) {
  return (fmt->pitch + (1 << region_bits(fmt)) - 1) >> region_bits(fmt);
}

static inline int region_count(const Layout *fmt) {
  return region_columns(fmt) * ((fmt->height + (1 << region_bits(fmt)) - 1) >> region_bits(fmt));
}

enum { MAX_STRIPS = 32 };

typedef struct {
  int at;
  unsigned item;
} Command;

typedef struct {
  int start, end;
  uint32_t mask;
  Command *begin, *cursor;
  uint32_t *hist;
  size_t bits;
  uint64_t cost; /* See write_refine.h. */
  Sink tail;
} Strip;

#ifndef QUICKWEBP_NO_LOSSLESS
static inline void count_pixel(uint32_t *h, unsigned x, int rgb, int alpha) {
  h[GREEN + ((x >> 8) & 255)]++;
  if (rgb) {
    h[RED + (x & 255)]++;
    h[BLUE + ((x >> 16) & 255)]++;
  }
  if (alpha) h[ALPHA + (x >> 24)]++;
}
#endif

static inline void copy_pixels(Strip *strip, uint32_t *h, int pos, int n, unsigned distance) {
  if (strip->cursor)
    *strip->cursor++ = (Command){pos, ((distance - 1) << 12) | (unsigned)(n - 1)};
  int a = prefix(n), b = prefix(distance);
  h[LENGTH + a]++;
  h[DIST + b]++;
  strip->bits += payload(a) + payload(b);
}

#ifndef QUICKWEBP_NO_LOSSLESS
/* A four-pixel run is two identical pairs of identical colours. */
static inline int same_four(const uint32_t *p) {
  uint64_t a, b;
  memcpy(&a, p, sizeof(a));
  memcpy(&b, p + 2, sizeof(b));
  return a == b && (uint32_t)a == (uint32_t)(a >> 32);
}

/* A run is known to have three matching pixels already. Long stretches
 * of zero residuals dominate the margins of cutouts and icons. */
static inline int long_run(const uint32_t *p, int max) {
  int n = 3;
  const uint32_t word = p[0];
  const uint32x4_t ref = vdupq_n_u32(word);
  if (!word) {
    while (n + 16 <= max) {
      uint32x4_t a = vorrq_u32(vld1q_u32(p + n), vld1q_u32(p + n + 4));
      uint32x4_t b = vorrq_u32(vld1q_u32(p + n + 8), vld1q_u32(p + n + 12));
      if (vmaxvq_u32(vorrq_u32(a, b))) break;
      n += 16;
    }
  }
  while (n + 4 <= max && !vmaxvq_u32(veorq_u32(vld1q_u32(p + n), ref))) n += 4;
  while (n < max && p[n] == word) n++;
  return n;
}

/* The first pair already matched. For each four pixels, the first
 * unequal word tells us which pair to examine. Its low half is the
 * earlier pixel on all supported targets. */
static inline int repeat_length(const uint32_t *p, const uint32_t *q, int max) {
  int n = 2;
  while (n + 4 <= max) {
    uint64_t a[2], b[2];
    memcpy(a, p + n, sizeof(a));
    memcpy(b, q + n, sizeof(b));
    const uint64_t x = a[0] ^ b[0], y = a[1] ^ b[1];
    if (x | y) return n + (x ? !(uint32_t)x : 2 + !(uint32_t)y);
    n += 4;
  }
  while (n < max && p[n] == q[n]) n++;
  return n;
}
#endif

#endif
