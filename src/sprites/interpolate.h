/* SPDX-License-Identifier: Apache-2.0
 * Premultiply sample weights by alpha before interpolation. The resulting
 * colors stay straight RGBA. No invisible channel can tint an edge. */
#ifndef QS_INTERPOLATE_H
#define QS_INTERPOLATE_H

#include "pixel.h"
#if !defined(QS_NO_TABLE) && defined(__aarch64__) && defined(__ARM_NEON)
#include <arm_neon.h>
#define QS_TABLE4 1
#elif !defined(QS_NO_TABLE) && defined(__SSSE3__)
#include <tmmintrin.h>
#define QS_TABLE4 1
#endif

/* A nonzero denominator is at most 255 * 2^16 and is exact in float.
 * The rounded numerator is below 2^32. The conversion, reciprocal and
 * product cost less than 0.001 in a quotient bounded by 256, even with
 * directed rounding. Adding .5 then truncating gives the integer quotient
 * or one higher. The integer product below fits in a word and removes an
 * excess unit, including at ties. */

static inline qs_u4 qs_filter_channel(qs_u4 rgb, qs_u4 den, qs_f4 reciprocal) {
  qs_u4 n = rgb + (den >> 1);
  qs_u4 q = __builtin_convertvector(
      __builtin_convertvector(n, qs_f4) * reciprocal + .5f, qs_u4);
  return q + (qs_u4)(q * den > n);
}
static inline qs_u4 qs_weighted4(qs_u4 a, qs_u4 b, qs_u4 c, qs_u4 d, qs_u4 wa,
                                 qs_u4 wb, qs_u4 wc, qs_u4 wd) {
  return (a & 255u) * wa + (b & 255u) * wb + (c & 255u) * wc + (d & 255u) * wd;
}
static inline qs_u4 qs_filter4(qs_u4 a, qs_u4 b, qs_u4 c, qs_u4 d, qs_u4 u,
                               qs_u4 v) {
  const qs_u4 zero = {0};
  if (!qs_reduce_max4((a | b | c | d) >> 24)) return zero;
  /* Four identical neighbors need only the transparent-black rule. */
  if (!qs_reduce_max4((a ^ b) | (a ^ c) | (a ^ d)))
    return a & (qs_u4)((a >> 24) != 0u);
  qs_u4 wa = (256u - u) * (256u - v), wb = u * (256u - v), wc = (256u - u) * v,
        wd = u * v;
  /* Where each output's four alphas are equal, the common factor
   * cancels. Different lanes can still have different alphas. */
  if (!qs_reduce_max4(((a ^ b) | (c ^ d) | (a ^ c)) >> 24)) {
    qs_u4 r = qs_weighted4(a, b, c, d, wa, wb, wc, wd);
    qs_u4 g = qs_weighted4(a >> 8, b >> 8, c >> 8, d >> 8, wa, wb, wc, wd);
    qs_u4 bl = qs_weighted4(a >> 16, b >> 16, c >> 16, d >> 16, wa, wb, wc, wd);
    return (a & 0xff000000u) |
           ((qs_u4)((a >> 24) != 0u) &
            (((r + 32768u) >> 16) | (((g + 32768u) >> 16) << 8) |
             ((bl + 32768u) & 0xff0000u)));
  }
  wa *= a >> 24;
  wb *= b >> 24;
  wc *= c >> 24;
  wd *= d >> 24;
  qs_u4 den = wa + wb + wc + wd;
  const qs_u4 alpha = (den + 32768u) >> 16;
  const qs_u4 active = (qs_u4)(alpha != 0u);
  const qs_f4 dv =
      __builtin_convertvector(qs_max4(den, qs_splat_u4(1u)), qs_f4);
  const qs_f4 inv = 1.0f / dv;
  const qs_u4 r = qs_weighted4(a, b, c, d, wa, wb, wc, wd);
  const qs_u4 g = qs_weighted4(a >> 8, b >> 8, c >> 8, d >> 8, wa, wb, wc, wd);
  const qs_u4 bl =
      qs_weighted4(a >> 16, b >> 16, c >> 16, d >> 16, wa, wb, wc, wd);
  return active & ((alpha << 24) | qs_filter_channel(r, den, inv) |
                   (qs_filter_channel(g, den, inv) << 8) |
                   (qs_filter_channel(bl, den, inv) << 16));
}

#ifdef QS_TABLE4
/* All four taps come from a four-pixel window. Load and select their
 * bytes with one shuffle, including flipped or repeated samples. */
static inline qs_u4 qs_table4(const uint8_t* src, qs_u4 map) {
#if defined(__aarch64__) && defined(__ARM_NEON)
#if defined(__clang__)
  return (qs_u4)vqtbl1q_u8(vld1q_u8(src), (uint8x16_t)map);
#else
  uint8x16_t idx;
  memcpy(&idx, &map, sizeof(idx));
  uint8x16_t res = vqtbl1q_u8(vld1q_u8(src), idx);
  qs_u4 out;
  memcpy(&out, &res, sizeof(out));
  return out;
#endif
#else
#if defined(__clang__)
  return (qs_u4)_mm_shuffle_epi8((__m128i)qs_load4(src), (__m128i)map);
#else
  __m128i v, idx;
  memcpy(&v, src, sizeof(v));
  memcpy(&idx, &map, sizeof(idx));
  __m128i res = _mm_shuffle_epi8(v, idx);
  qs_u4 out;
  memcpy(&out, &res, sizeof(out));
  return out;
#endif
#endif
}
#endif
#endif
