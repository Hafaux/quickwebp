/* SPDX-License-Identifier: Apache-2.0
 * Straight-alpha RGBA8. Use exact integer rounding for the source-over rule.
 * The destination (including its hidden RGB) survives a zero coverage source.
 */
#ifndef QS_PIXEL_H
#define QS_PIXEL_H
#include "raster.h"

/* Each pixel over transparent black is either unchanged from the source
 * or transparent black when the source has zero coverage. */
enum { QS_ON_ZERO = 2 };

static inline unsigned qs_div255(unsigned x) {
  x += 128;
  return (x + (x >> 8)) >> 8;
}

static inline unsigned qs_channel(unsigned s, unsigned d, unsigned a,
                                  unsigned b, unsigned den) {
  return ((s & 255) * a + (d & 255) * b + den / 2) / den;
}

static inline uint32_t qs_over(uint32_t src, uint32_t dst, unsigned sa) {
  if (!sa) return dst;
  const unsigned da = dst >> 24;
  if (sa == 255 || !da) return (src & 0xffffff) | (sa << 24);
  const unsigned a = sa * 255, b = da * (255 - sa), den = a + b;
  return (qs_div255(den) << 24) | qs_channel(src, dst, a, b, den) |
         (qs_channel(src >> 8, dst >> 8, a, b, den) << 8) |
         (qs_channel(src >> 16, dst >> 16, a, b, den) << 16);
}

static inline void qs_store(uint8_t* p, uint32_t src, int over,
                            unsigned opacity) {
  if (over == QS_ON_ZERO) {
    qs_put(p, (src >> 24) ? src : 0);
    return;
  }
  if (!over && opacity == 255) {
    qs_put(p, src);
    return;
  }
  unsigned sa = src >> 24;
  if (opacity != 255) sa = qs_div255(sa * opacity);
  if (over) {
    if (sa) qs_put(p, qs_over(src, qs_get(p), sa));
  } else {
    qs_put(p, (src & 0xffffff) | (sa << 24));
  }
}

/* Clang maps these lane operations to NEON or SSE on the build target.
 * memcpy permits unaligned buffers without casting user pixels to word
 * pointers. */
typedef uint32_t qs_u4 __attribute__((ext_vector_type(4)));
typedef float qs_f4 __attribute__((ext_vector_type(4)));

static inline qs_u4 qs_load4(const uint8_t* p) {
  qs_u4 v;
  memcpy(&v, p, sizeof(v));
  return v;
}
static inline void qs_put4(uint8_t* p, qs_u4 v) { memcpy(p, &v, sizeof(v)); }

static inline qs_u4 qs_div4(qs_u4 x) {
  x += 128u;
  return (x + (x >> 8)) >> 8;
}

/* Two independent channels occupy the low byte of each 16-bit halfword.
 * Their weighted sums including the rounding carry are less than 65536. */
static inline qs_u4 qs_opaque_pair(qs_u4 s, qs_u4 d, qs_u4 a) {
  const uint32_t m = 0x00ff00ffu;
  const qs_u4 v = (s & m) * a + (d & m) * (255u - a) + 0x00800080u;
  return ((v + ((v >> 8) & m)) >> 8) & m;
}

static inline qs_u4 qs_channel4(qs_u4 s, qs_u4 d, qs_u4 a, qs_u4 b, qs_u4 half,
                                qs_f4 denom) {
  /* All numerators fit in 24 bits. The gap below an integer quotient is at
   * least 1/65025, larger than one float ULP below 256. A correctly rounded
   * division followed by truncation therefore gives the integer quotient.
   * Keep IEEE division enabled when building this file. */
  const qs_u4 n = (s & 255u) * a + (d & 255u) * b + half;
  return __builtin_convertvector(__builtin_convertvector(n, qs_f4) / denom,
                                 qs_u4);
}

static inline void qs_store4(uint8_t* dst, qs_u4 s, int over,
                             unsigned opacity) {
  if (over == QS_ON_ZERO) {
    qs_put4(dst, s & (qs_u4)(s >= 0x01000000u));
    return;
  }
  if (!over && opacity == 255) {
    qs_put4(dst, s);
    return;
  }
  qs_u4 sa = s >> 24;
  if (opacity != 255) sa = qs_div4(sa * opacity);
  s = (s & 0xffffffu) | (sa << 24);
  if (!over || __builtin_reduce_min(sa) == 255) {
    qs_put4(dst, s);
    return;
  }
  if (!__builtin_reduce_max(sa)) return;
  const qs_u4 d = qs_load4(dst);
  const qs_u4 da = d >> 24;
  const qs_u4 mask = (qs_u4)(sa == 0u);
  const qs_u4 b = da * (255u - sa);
  /* A lane needs arithmetic only when both layers contribute. This also
   * handles runs containing a mix of cutout and fully opaque pixels. */
  if (!__builtin_reduce_max(b & ~mask)) {
    qs_put4(dst, (mask & d) | (~mask & s));
    return;
  }
  if (__builtin_reduce_min(da) == 255) {
    qs_put4(dst, qs_opaque_pair(s, d, sa) |
                     (qs_opaque_pair(s >> 8, d >> 8, sa) << 8) | 0xff000000u);
    return;
  }
  const qs_u4 a = sa * 255u, den = a + b;
  const qs_u4 half = den >> 1;
  const qs_f4 divisor = __builtin_convertvector(den | (mask & 1u), qs_f4);
  const qs_u4 rgba = (qs_div4(den) << 24) |
                     qs_channel4(s, d, a, b, half, divisor) |
                     (qs_channel4(s >> 8, d >> 8, a, b, half, divisor) << 8) |
                     (qs_channel4(s >> 16, d >> 16, a, b, half, divisor) << 16);
  qs_put4(dst, (mask & d) | (~mask & rgba));
}
#endif
