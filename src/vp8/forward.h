/* SPDX-License-Identifier: Apache-2.0 */
#ifndef QUICKWEBP_FORWARD_H
#define QUICKWEBP_FORWARD_H
#include <arm_neon.h>

/* sqrt(2) times cos(pi/8) and sin(pi/8) in 4.12 fixed point, the basis of the
 * inverse transform in RFC 6386 section 14.3. */
enum { QW_COS = 5352, QW_SIN = 2217 };

/* Transpose two 4x4 matrices held side by side. */
static inline void qw_flip(int16x8_t r[4]) {
#if defined(__SSE2__) || defined(_M_X64)
  /* Each zip maps to a single SSE2 unpack. Interleave 16-bit lanes,
   * then pairs, then the matching columns from the left and right blocks. */
  int32x4_t a = vreinterpretq_s32_s16(vzip1q_s16(r[0], r[1]));
  int32x4_t b = vreinterpretq_s32_s16(vzip2q_s16(r[0], r[1]));
  int32x4_t c = vreinterpretq_s32_s16(vzip1q_s16(r[2], r[3]));
  int32x4_t d = vreinterpretq_s32_s16(vzip2q_s16(r[2], r[3]));
  int64x2_t ac0 = vreinterpretq_s64_s32(vzip1q_s32(a, c));
  int64x2_t ac1 = vreinterpretq_s64_s32(vzip2q_s32(a, c));
  int64x2_t bd0 = vreinterpretq_s64_s32(vzip1q_s32(b, d));
  int64x2_t bd1 = vreinterpretq_s64_s32(vzip2q_s32(b, d));
  r[0] = vreinterpretq_s16_s64(vzip1q_s64(ac0, bd0));
  r[1] = vreinterpretq_s16_s64(vzip2q_s64(ac0, bd0));
  r[2] = vreinterpretq_s16_s64(vzip1q_s64(ac1, bd1));
  r[3] = vreinterpretq_s16_s64(vzip2q_s64(ac1, bd1));
#else
  const int32x4_t a = vreinterpretq_s32_s16(vtrn1q_s16(r[0], r[1]));
  const int32x4_t b = vreinterpretq_s32_s16(vtrn2q_s16(r[0], r[1]));
  const int32x4_t c = vreinterpretq_s32_s16(vtrn1q_s16(r[2], r[3]));
  const int32x4_t d = vreinterpretq_s32_s16(vtrn2q_s16(r[2], r[3]));
  r[0] = vreinterpretq_s16_s32(vtrn1q_s32(a, c));
  r[1] = vreinterpretq_s16_s32(vtrn1q_s32(b, d));
  r[2] = vreinterpretq_s16_s32(vtrn2q_s32(a, c));
  r[3] = vreinterpretq_s16_s32(vtrn2q_s32(b, d));
#endif
}

/* p * a + q * b + bias in 32 bits, then the top bits. */
#if defined(SIMDE_X86_SSE2_NATIVE)
static inline int16x8_t rotate_x86(int16x8_t p, int a, int16x8_t q, int b, int bias, int shift) {
  const __m128i x = simde_int16x8_to_m128i(p), y = simde_int16x8_to_m128i(q);
  const uint32_t packed = (uint16_t)a | ((uint32_t)(uint16_t)b << 16);
  const __m128i factors = _mm_set1_epi32((int32_t)packed), offset = _mm_set1_epi32(bias);
  const __m128i count = _mm_cvtsi32_si128(shift);
  __m128i lo = _mm_sra_epi32(_mm_add_epi32(_mm_madd_epi16(_mm_unpacklo_epi16(x, y), factors), offset), count);
  __m128i hi = _mm_sra_epi32(_mm_add_epi32(_mm_madd_epi16(_mm_unpackhi_epi16(x, y), factors), offset), count);
  /* Narrow with the original truncating semantics even outside the legal
   * residual range; signed saturation would change out-of-range values. */
#if defined(SIMDE_X86_SSE4_1_NATIVE)
  const __m128i mask = _mm_set1_epi32(65535);
  return simde_int16x8_from_m128i(_mm_packus_epi32(_mm_and_si128(lo, mask), _mm_and_si128(hi, mask)));
#else
  lo = _mm_srai_epi32(_mm_slli_epi32(lo, 16), 16);
  hi = _mm_srai_epi32(_mm_slli_epi32(hi, 16), 16);
  return simde_int16x8_from_m128i(_mm_packs_epi32(lo, hi));
#endif
}
#define QW_ROTATE(p, a, q, b, bias, shift) rotate_x86((p), (a), (q), (b), (bias), (shift))
#else
#define QW_ROTATE(p, a, q, b, bias, shift)                                   \
  vcombine_s16(                                                              \
      vshrn_n_s32(vmlal_n_s16(vmlal_n_s16(vdupq_n_s32(bias),                 \
                                          vget_low_s16(p), a),               \
                              vget_low_s16(q), b),                           \
                  shift),                                                    \
      vshrn_n_s32(vmlal_n_s16(vmlal_n_s16(vdupq_n_s32(bias),                 \
                                          vget_high_s16(p), a),              \
                              vget_high_s16(q), b),                          \
                  shift))
#endif

/* Transform two 4x4 blocks in parallel. The first pass on the rows keeps
 * three extra bits. The rounding offsets
 * reproduce the reference encoder. They were found by observing on which side
 * of a step it puts residuals that differ by one unit of the last place.
 * Residuals of +-255 reach 32640 in the second even sum, so 16 bits suffice. */
static inline void qw_forward_pair(int16x8_t r[4]) {
  int16x8_t outer, inner, p, q;
  qw_flip(r);
  outer = vaddq_s16(r[0], r[3]);
  inner = vaddq_s16(r[1], r[2]);
  p = vsubq_s16(r[0], r[3]);
  q = vsubq_s16(r[1], r[2]);
  r[0] = vshlq_n_s16(vaddq_s16(outer, inner), 3);
  r[1] = QW_ROTATE(p, QW_COS, q, QW_SIN, 1812, 9);
  r[2] = vshlq_n_s16(vsubq_s16(outer, inner), 3);
  r[3] = QW_ROTATE(p, QW_SIN, q, -QW_COS, 937, 9);

  qw_flip(r);
  outer = vaddq_s16(r[0], r[3]);
  inner = vaddq_s16(r[1], r[2]);
  p = vsubq_s16(r[0], r[3]);
  q = vsubq_s16(r[1], r[2]);
  const int16x8_t seven = vdupq_n_s16(7);
  r[0] = vshrq_n_s16(vaddq_s16(vaddq_s16(outer, inner), seven), 4);
  r[1] = QW_ROTATE(p, QW_COS, q, QW_SIN, 12000, 16);
  /* One more wherever the outer difference is nonzero. */
  r[1] = vsubq_s16(r[1], vreinterpretq_s16_u16(vtstq_s16(p, p)));
  r[2] = vshrq_n_s16(vaddq_s16(vsubq_s16(outer, inner), seven), 4);
  r[3] = QW_ROTATE(p, QW_SIN, q, -QW_COS, 51000, 16);
}
#undef QW_ROTATE
#endif
