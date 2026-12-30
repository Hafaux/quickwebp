/* Forward integer transforms and coefficient selection. The two rotations
 * use sqrt(2)*cos(pi/8) and sqrt(2)*sin(pi/8) in Q12. The intermediate
 * scale keeps the first pass within signed 16-bit SIMD lanes. */
#ifndef QUICKWEBP_WRITE_TRANSFORM_H
#define QUICKWEBP_WRITE_TRANSFORM_H
#include <stdlib.h>

#include "vp8/pixels.h"
#include "vp8/forward.h"
#include "vp8/analyze.h"
#include "vp8/tables.h"
#include "vp8/write_types.h"
#include "core/parallel.h"

typedef struct {
  uint16x8_t mult[2];
  uint32x4_t add[4];
  int16x8_t step[2];
  int dc, ac;
} Scale;

typedef struct {
  Scale y, y2, uv;
} Scales;

enum { PLAIN, SEPARATE, COMBINED, COLOR };

static Scale make_scale(int dc, int ac, int plane) {
  Scale s = {.dc = dc, .ac = ac};
  unsigned bias_dc = plane == COLOR ? 110 : 96;
  unsigned bias_ac = plane == COLOR ? 115 : plane == COMBINED ? 108 : 110;
  uint16_t mult[16];
  uint32_t add[16];
  int16_t step[16];
  for (int i = 0; i < 16; ++i) {
    unsigned size = i ? ac : dc;
    unsigned bias = i ? bias_ac : bias_dc;
    unsigned lift = 0;
    if (plane == PLAIN || plane == SEPARATE) {
      unsigned radius = (i >> 2) + (i & 3);
      lift = (30 * (radius < 3 ? radius : 3) * size) >> 11;
    }
    mult[i] = (uint16_t)(131072 / size);
    add[i] = (bias << 9) + lift * mult[i];
    step[i] = (int16_t)size;
  }
  if (plane == SEPARATE) mult[0] = 0;
  for (int j = 0; j < 2; j++) {
    s.mult[j] = vld1q_u16(mult + 8 * j);
    s.step[j] = vld1q_s16(step + 8 * j);
  }
  for (int j = 0; j < 4; j++) s.add[j] = vld1q_u32(add + 4 * j);
  return s;
}

static int quant_id(int q) { return q < 0 ? 0 : q > 127 ? 127 : q; }

static inline Scales prepare_scales(const qw_settings *s, int group) {
  const int base = s->q[group];
  int uvdc = qw_qdc[quant_id(base + s->uvdc)];
  int uvac = qw_qac[quant_id(base + s->uvac)];
  int y2ac = qw_qac[quant_id(base + s->y2ac)] * 155 / 100;
  Scales result;
  result.y = make_scale(qw_qdc[quant_id(base + s->ydc)], qw_qac[base], PLAIN);
  result.y2 = make_scale(2 * qw_qdc[quant_id(base + s->y2dc)],
                         qw_max(8, y2ac), COMBINED);
  result.uv = make_scale(qw_min(132, uvdc), uvac, COLOR);
  return result;
}

/* Keep both halves in vector registers when widening byte differences.
 * On x86, extracting 64-bit halves first can introduce extra shuffles. */
static inline void residual_pair(uint8x16_t src, uint8x16_t pred, int16x8_t rows[2]) {
#if defined(SIMDE_X86_SSE2_NATIVE)
  const __m128i x = simde_uint8x16_to_m128i(src), p = simde_uint8x16_to_m128i(pred);
  const __m128i zero = _mm_setzero_si128();
  rows[0] = simde_int16x8_from_m128i(
      _mm_sub_epi16(_mm_unpacklo_epi8(x, zero), _mm_unpacklo_epi8(p, zero)));
  rows[1] = simde_int16x8_from_m128i(
      _mm_sub_epi16(_mm_unpackhi_epi8(x, zero), _mm_unpackhi_epi8(p, zero)));
#else
  rows[0] = vreinterpretq_s16_u16(vsubl_u8(vget_low_u8(src), vget_low_u8(pred)));
  rows[1] = vreinterpretq_s16_u16(vsubl_u8(vget_high_u8(src), vget_high_u8(pred)));
#endif
}

static inline Matrix differences(uint8x16_t src, uint8x16_t pred) {
  int16x8_t r[2];
  residual_pair(src, pred, r);
  return (Matrix){vget_low_s16(r[0]), vget_high_s16(r[0]),
                  vget_low_s16(r[1]), vget_high_s16(r[1])};
}

static inline Matrix forward_matrix(uint8x16_t src, uint8x16_t pred) {
#if defined(SIMDE_X86_SSE2_NATIVE)
  /* Reuse the full-register pair transform for one block. The upper half
   * is independent, so duplicating the input preserves the lower result. */
  Matrix d = differences(src, pred);
  int16x8_t rows[4] = {vcombine_s16(d.a, d.a), vcombine_s16(d.b, d.b), vcombine_s16(d.c, d.c),
                       vcombine_s16(d.d, d.d)};
  qw_forward_pair(rows);
  return (Matrix){vget_low_s16(rows[0]), vget_low_s16(rows[1]), vget_low_s16(rows[2]),
                  vget_low_s16(rows[3])};
#else
  Matrix x = transpose4(differences(src, pred));
  int16x4_t a = vadd_s16(x.a, x.d), b = vadd_s16(x.b, x.c);
  int16x4_t t = vsub_s16(x.b, x.c), z = vsub_s16(x.a, x.d);
  int32x4_t p = vmlal_n_s16(vmull_n_s16(z, 5352), t, 2217);
  int32x4_t r = vmlsl_n_s16(vmull_n_s16(z, 2217), t, 5352);
  x = transpose4((Matrix){
      vshl_n_s16(vadd_s16(a,b), 3),
      vshrn_n_s32(vaddq_s32(p, vdupq_n_s32(1812)), 9),
      vshl_n_s16(vsub_s16(a,b), 3),
      vshrn_n_s32(vaddq_s32(r, vdupq_n_s32(937)), 9)});
  a = vadd_s16(vadd_s16(x.a, x.d), vdup_n_s16(7));
  b = vadd_s16(x.b, x.c);
  t = vsub_s16(x.b, x.c);
  z = vsub_s16(x.a, x.d);
  p = vmlal_n_s16(vmull_n_s16(z, 5352), t, 2217);
  r = vmlsl_n_s16(vmull_n_s16(z, 2217), t, 5352);
  int16x4_t odd = vshrn_n_s32(vaddq_s32(p, vdupq_n_s32(12000)), 16);
  odd = vsub_s16(odd, vreinterpret_s16_u16(vtst_s16(z, z)));
  return (Matrix){vshr_n_s16(vadd_s16(a, b), 4), odd,
                   vshr_n_s16(vsub_s16(a, b), 4),
                   vshrn_n_s32(vaddq_s32(r, vdupq_n_s32(51000)), 16)};
#endif
}

/* Load eight columns per row so the two transforms can share each
 * transpose and rotation. Split the rows only at quantization. */
static inline void horizontal_pair(const uint8_t *src, int pitch,
                                   const uint8_t *base, int step, Matrix *out) {
  int16x8_t rows[4];
  for (int i = 0; i < 4; ++i) {
    uint8x8_t a = vld1_u8(src + i * pitch), b = vld1_u8(base + i * step);
    rows[i] = vreinterpretq_s16_u16(vsubl_u8(a, b));
  }
  qw_forward_pair(rows);
  out[0] = (Matrix){vget_low_s16(rows[0]), vget_low_s16(rows[1]),
                    vget_low_s16(rows[2]), vget_low_s16(rows[3])};
  out[1] = (Matrix){vget_high_s16(rows[0]), vget_high_s16(rows[1]),
                    vget_high_s16(rows[2]), vget_high_s16(rows[3])};
}

static inline void vector_store(int16_t *d, Matrix x) {
  vst1q_s16(d, vcombine_s16(x.a, x.b));
  vst1q_s16(d + 8, vcombine_s16(x.c, x.d));
}

static inline int16x8_t assign8(int16x8_t x, const Scale *s, int i) {
  const uint16x8_t a = vreinterpretq_u16_s16(vabsq_s16(x));
  const uint16x8_t mult = s->mult[i];
  const uint32x4_t lo = vmlal_u16(s->add[2*i], vget_low_u16(a), vget_low_u16(mult));
  const uint32x4_t hi = vmlal_u16(s->add[2*i+1], vget_high_u16(a), vget_high_u16(mult));
  const uint16x8_t n = vshrq_n_u16(vcombine_u16(vshrn_n_u32(lo, 16),
                                               vshrn_n_u32(hi, 16)), 1);
  int16x8_t sign = vshrq_n_s16(x, 15);
  return vsubq_s16(veorq_s16(vreinterpretq_s16_u16(n), sign), sign);
}

/* One byte permutation collects pairs in diagonal scan order. */
static inline void scan_levels(int16_t *dst, int16x8_t lo, int16x8_t hi) {
  uint8x16x2_t lut = {{vreinterpretq_u8_s16(lo), vreinterpretq_u8_s16(hi)}};
  uint8x16_t a = {0,1,2,3,8,9,16,17,10,11,4,5,6,7,12,13};
  uint8x16_t b = {18,19,24,25,26,27,20,21,14,15,22,23,28,29,30,31};
  vst1q_u8((uint8_t *)dst, vqtbl2q_u8(lut, a));
  vst1q_u8((uint8_t *)(dst + 8), vqtbl2q_u8(lut, b));
}

static inline int reduce_levels(Matrix input, const Scale *s, int16_t *coded,
                                int16_t *dequant) {
  int16x8_t lo = assign8(vcombine_s16(input.a, input.b), s, 0);
  int16x8_t hi = assign8(vcombine_s16(input.c, input.d), s, 1);
  scan_levels(coded, lo, hi);
  vst1q_s16(dequant, vmulq_s16(lo, s->step[0]));
  vst1q_s16(dequant + 8, vmulq_s16(hi, s->step[1]));
  return vmaxvq_u16(vreinterpretq_u16_s16(vorrq_s16(lo,hi))) != 0;
}

static inline Matrix fwht(const int16_t values[16]) {
  Matrix x = walsh(transpose4(walsh(transpose4(load4(values)))));
  return (Matrix){vshr_n_s16(x.a, 1), vshr_n_s16(x.b, 1),
                   vshr_n_s16(x.c, 1), vshr_n_s16(x.d, 1)};
}

static inline void inverse_dc(const int16_t *levels, int16_t dc[16]) {
  Matrix x = walsh(transpose4(walsh(transpose4(load4(levels)))));
  const int16x8_t three = vdupq_n_s16(3);
  vst1q_s16(dc, vshrq_n_s16(vaddq_s16(vcombine_s16(x.a,x.b), three), 3));
  vst1q_s16(dc + 8, vshrq_n_s16(vaddq_s16(vcombine_s16(x.c,x.d), three), 3));
}

/* Share the low-frequency chroma rounding error locally, never across a
 * row boundary. The last square sees the residuals of its two neighbors. */
static inline int diffuse(int16_t *x, int delta, const Scale *scale) {
  const int value = *x + delta;
  int level = (abs(value) * vgetq_lane_u16(scale->mult[0], 0) +
               vgetq_lane_u32(scale->add[0], 0)) >> 17;
  if (value < 0) level = -level;
  *x = (int16_t)value;
  return (value - level * scale->dc) >> 1;
}
#endif
