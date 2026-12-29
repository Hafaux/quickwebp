/* Shared prediction and reconstruction primitives, RFC 6386 §§12 and 14. */
#ifndef QUICKWEBP_VP8_PIXELS_H
#define QUICKWEBP_VP8_PIXELS_H

#include <arm_neon.h>
#include <stdint.h>
#include <string.h>

typedef struct {
  int16x4_t a, b, c, d;
} Matrix;

static inline Matrix transpose4(Matrix m) {
#if defined(__SSE2__) || defined(_M_X64)
  /* Two rows per SSE register. Interleave pairs and then columns. */
  int16x8_t ac = vcombine_s16(m.a, m.c), bd = vcombine_s16(m.b, m.d);
  int32x4_t ab = vreinterpretq_s32_s16(vzip1q_s16(ac, bd));
  int32x4_t cd = vreinterpretq_s32_s16(vzip2q_s16(ac, bd));
  int16x8_t left = vreinterpretq_s16_s32(vzip1q_s32(ab, cd));
  int16x8_t right = vreinterpretq_s16_s32(vzip2q_s32(ab, cd));
  return (Matrix){vget_low_s16(left), vget_high_s16(left),
                  vget_low_s16(right), vget_high_s16(right)};
#else
  int16x4x2_t ac = vtrn_s16(m.a, m.b), bd = vtrn_s16(m.c, m.d);
  int32x2x2_t x =
      vtrn_s32(vreinterpret_s32_s16(ac.val[0]), vreinterpret_s32_s16(bd.val[0]));
  int32x2x2_t y =
      vtrn_s32(vreinterpret_s32_s16(ac.val[1]), vreinterpret_s32_s16(bd.val[1]));
  return (Matrix){vreinterpret_s16_s32(x.val[0]), vreinterpret_s16_s32(y.val[0]),
                  vreinterpret_s16_s32(x.val[1]), vreinterpret_s16_s32(y.val[1])};
#endif
}

static inline Matrix load4(const int16_t *p) {
  return (Matrix){vld1_s16(p), vld1_s16(p + 4), vld1_s16(p + 8), vld1_s16(p + 12)};
}

static inline Matrix walsh(Matrix m) {
  int16x4_t sum = vadd_s16(m.a, m.d), dif = vsub_s16(m.a, m.d);
  int16x4_t mid = vadd_s16(m.b, m.c), off = vsub_s16(m.b, m.c);
  return (Matrix){vadd_s16(sum, mid), vadd_s16(dif, off), vsub_s16(sum, mid),
                  vsub_s16(dif, off)};
}

/* The cosine's fractional part has an odd numerator. Use full 16x16
 * products there. The sine product fits a doubling high multiply exactly. */
static inline Matrix cosine(Matrix m) {
#if defined(SIMDE_X86_SSE2_NATIVE)
  const __m128i ac = simde_int16x8_to_m128i(vcombine_s16(m.a, m.c));
  const __m128i bd = simde_int16x8_to_m128i(vcombine_s16(m.b, m.d));
  const __m128i sum = _mm_add_epi16(ac, _mm_srli_si128(ac, 8));
  const __m128i dif = _mm_sub_epi16(ac, _mm_srli_si128(ac, 8));
  const __m128i cosine = _mm_add_epi16(bd, _mm_mulhi_epi16(bd, _mm_set1_epi16(20091)));
  /* 35468 = 65536 - 30068, so a signed high multiply plus the input
   * gives floor(x * 35468 / 65536) for every signed 16-bit x. */
  const __m128i sine = _mm_add_epi16(bd, _mm_mulhi_epi16(bd, _mm_set1_epi16(-30068)));
  const __m128i odd = _mm_add_epi16(cosine, _mm_srli_si128(sine, 8));
  const __m128i alt = _mm_sub_epi16(sine, _mm_srli_si128(cosine, 8));
  return (Matrix){vget_low_s16(simde_int16x8_from_m128i(_mm_add_epi16(sum, odd))),
                  vget_low_s16(simde_int16x8_from_m128i(_mm_add_epi16(dif, alt))),
                  vget_low_s16(simde_int16x8_from_m128i(_mm_sub_epi16(dif, alt))),
                  vget_low_s16(simde_int16x8_from_m128i(_mm_sub_epi16(sum, odd)))};
#else
  int16x4_t sum = vadd_s16(m.a, m.c), dif = vsub_s16(m.a, m.c);
  int16x4_t cb = vadd_s16(m.b, vshrn_n_s32(vmull_n_s16(m.b, 20091), 16));
  int16x4_t cd = vadd_s16(m.d, vshrn_n_s32(vmull_n_s16(m.d, 20091), 16));
  int16x4_t odd = vadd_s16(cb, vqdmulh_n_s16(m.d, 17734));
  int16x4_t alt = vsub_s16(vqdmulh_n_s16(m.b, 17734), cd);
  return (Matrix){vadd_s16(sum, odd), vadd_s16(dif, alt), vsub_s16(dif, alt),
                  vsub_s16(sum, odd)};
#endif
}

static inline uint8x16_t add_delta(uint8x16_t p, int16x8_t lo, int16x8_t hi) {
  int16x8_t a =
      vreinterpretq_s16_u16(vaddw_u8(vreinterpretq_u16_s16(lo), vget_low_u8(p)));
  int16x8_t b =
      vreinterpretq_s16_u16(vaddw_u8(vreinterpretq_u16_s16(hi), vget_high_u8(p)));
  return vcombine_u8(vqmovun_s16(a), vqmovun_s16(b));
}

static inline uint8x16_t correct(uint8x16_t p, const int16_t *coeff, int dc, int ac) {
#if defined(SIMDE_X86_SSE2_NATIVE)
  /* A DC-only block reconstructs the same constant offset as the
   * complete inverse transform. Ignore the separately supplied DC lane. */
  if (ac) {
    __m128i a = _mm_loadu_si128((const __m128i *)(const void *)coeff);
    __m128i b = _mm_loadu_si128((const __m128i *)(const void *)(coeff + 8));
    a = _mm_and_si128(a, _mm_setr_epi16(0, -1, -1, -1, -1, -1, -1, -1));
    ac = _mm_movemask_epi8(_mm_cmpeq_epi8(_mm_or_si128(a, b), _mm_setzero_si128())) != 0xffff;
    dc = (int16_t)dc;
  }
#endif
  if (!ac) {
    int16x8_t v = vdupq_n_s16((dc + 4) >> 3);
    return add_delta(p, v, v);
  }
  Matrix m = load4(coeff);
  m.a = vset_lane_s16((int16_t)dc, m.a, 0);
  m = transpose4(cosine(transpose4(cosine(m))));
  return add_delta(p, vrshrq_n_s16(vcombine_s16(m.a, m.b), 3),
                   vrshrq_n_s16(vcombine_s16(m.c, m.d), 3));
}

static inline uint32_t word4(const uint8_t *p) {
  uint32_t w;
  memcpy(&w, p, 4);
  return w;
}

static inline uint8x16_t read_square(const uint8_t *p, int step) {
  uint32x4_t words = vdupq_n_u32(word4(p));
  words = vsetq_lane_u32(word4(p + step), words, 1);
  words = vsetq_lane_u32(word4(p + 2 * step), words, 2);
  words = vsetq_lane_u32(word4(p + 3 * step), words, 3);
  return vreinterpretq_u8_u32(words);
}

static inline void put_square(uint8_t *p, int step, uint8x16_t data) {
  uint32x4_t words = vreinterpretq_u32_u8(data);
  uint32_t a = vgetq_lane_u32(words, 0), b = vgetq_lane_u32(words, 1);
  uint32_t c = vgetq_lane_u32(words, 2), d = vgetq_lane_u32(words, 3);
  memcpy(p, &a, 4);
  memcpy(p + step, &b, 4);
  memcpy(p + 2 * step, &c, 4);
  memcpy(p + 3 * step, &d, 4);
}

/* Index the smoothed boundary (0..15) and its half-pixel samples (16..31).
 * The boundary runs up the left edge, around the corner (7), then across
 * the top and the four top-right pixels. Extend the end samples. */
static inline uint8x16_t directional(uint8x16_t edge, int mode) {
  static const uint8_t index[8][16] = {
      {8, 9, 10, 11, 8, 9, 10, 11, 8, 9, 10, 11, 8, 9, 10, 11}, /* vertical */
      {6, 6, 6, 6, 5, 5, 5, 5, 4, 4, 4, 4, 3, 3, 3, 3},         /* horizontal */
      {9, 10, 11, 12, 10, 11, 12, 13, 11, 12, 13, 14, 12, 13, 14, 15},
      {7, 8, 9, 10, 6, 7, 8, 9, 5, 6, 7, 8, 4, 5, 6, 7},
      {23, 24, 25, 26, 7, 8, 9, 10, 6, 23, 24, 25, 5, 7, 8, 9},
      {24, 25, 26, 27, 9, 10, 11, 12, 25, 26, 27, 13, 10, 11, 12, 14},
      {22, 7, 8, 9, 21, 6, 22, 7, 20, 5, 21, 6, 19, 4, 20, 5},
      {21, 5, 20, 4, 20, 4, 19, 3, 19, 3, 2, 2, 2, 2, 2, 2},
  };
  uint8x16_t prev = vextq_u8(edge, edge, 15);
  uint8x16_t next = vextq_u8(edge, vdupq_laneq_u8(edge, 15), 1);
  uint8x16x2_t samples;
  samples.val[0] = vrhaddq_u8(edge, vhaddq_u8(prev, next));
  samples.val[1] = vrhaddq_u8(edge, next);
  return vqtbl2q_u8(samples, vld1q_u8(index[mode - 2]));
}

static inline uint8x16_t intra4(const uint8_t *p, const uint8_t *above,
                                const uint8_t *extra, int step, int mode) {
  const unsigned l0 = p[-1], l1 = p[step - 1];
  const unsigned l2 = p[2 * step - 1], l3 = p[3 * step - 1];
  const uint32_t top = word4(above);
  if (mode == 0) {
    uint8x8_t t = vcreate_u8(top);
    return vdupq_n_u8((vaddlv_u8(t) + l0 + l1 + l2 + l3 + 4) >> 3);
  }
  if (mode == 1) {
    uint8x16_t up = vreinterpretq_u8_u32(vdupq_n_u32(top));
    uint32x4_t sides = vdupq_n_u32(l0);
    sides = vsetq_lane_u32(l1, sides, 1);
    sides = vsetq_lane_u32(l2, sides, 2);
    sides = vsetq_lane_u32(l3, sides, 3);
    uint8x16_t left = vreinterpretq_u8_u32(vmulq_n_u32(sides, 0x01010101));
    uint8x8_t corner = vdup_n_u8(above[-1]);
    return add_delta(up, vreinterpretq_s16_u16(vsubl_u8(vget_low_u8(left), corner)),
                     vreinterpretq_s16_u16(vsubl_u8(vget_high_u8(left), corner)));
  }
  const uint32_t corner = (unsigned)above[-1] << 24 | l0 << 16 | l1 << 8 | l2;
  uint64_t a = (uint64_t)corner << 32 | l3 * 0x01010101;
  uint64_t b = (uint64_t)word4(extra) << 32 | top;
  return directional(vcombine_u8(vcreate_u8(a), vcreate_u8(b)), mode);
}

#endif
