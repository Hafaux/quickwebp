/* SPDX-License-Identifier: Apache-2.0 */
/* Rate and distortion estimates used only by the compact VP8 preset. */
#ifndef QUICKWEBP_WRITE_COMPACT_H
#define QUICKWEBP_WRITE_COMPACT_H

#include "vp8/write_transform.h"

/* In integer transform units, a level n that rounds up can overshoot the
 * source by at most half a step. Reducing this allowance by the estimated
 * price of a symbol lets a slightly less accurate level use fewer bits.
 * Prices are fractions of a step in units of 1/256. */
typedef struct {
  int16x8_t gain[2], one[2], few[2], many[2];
  unsigned tail[16], dc;
} Trim;

typedef struct {
  Trim y, y2;
} LumaTrim;

typedef struct {
  const uint16_t (*rates)[10];
  uint32_t prices[100][12];
  uint8_t cheap[100];
  unsigned weight, header;
  int split, smooth;
  LumaTrim texture, flat;
  Trim color;
} Search;

static void price_levels(Trim *t, const Scale *s, int plane, int smooth, int fine) {
  const int chroma = plane == COLOR;
  const int weight = smooth ? 64 : 256;
  const int base = chroma && fine ? 6 : 24;
  const int run = chroma ? (fine ? 3 : 5) : (fine || (s->ac >= 28 && s->ac < 36) ? 7 : 9);
  /* VP8 scan position of each coefficient in transform order. */
  static const uint8_t position[16] = {0,1,5,6,2,4,7,12,3,8,11,13,9,10,14,15};
  int16_t gain[16], one[16], few[16], many[16];
  for (int i = 0; i < 16; ++i) {
    const int size = i ? s->ac : s->dc;
    const int j = position[i];
    int price = chroma ? (fine ? 9 : 12) : 16;
    if (plane == PLAIN && j < 3) price = 12;
    if (plane == PLAIN && j >= 6 && !fine) price += 10;
    const int regular = i ? 1 : chroma ? 0 : 7;
    const int light = i ? qw_max(1, (weight * price) >> 8) : regular;
    const int medium = chroma || !i ? regular : ((!fine && s->ac < 28 ? 18 : 14) * weight) >> 8;
    gain[i] = (int16_t)((32767 + size) / size);
    one[i] = (int16_t)((size * (128 - light)) >> 8);
    few[i] = (int16_t)((size * (128 - medium)) >> 8);
    many[i] = (int16_t)((size * (128 - regular)) >> 8);
    /* The final coefficient also pays for the run of zeroes before it. */
    const int charge = (weight * (base + i * run)) >> 8;
    t->tail[i] = (s->ac * (128 + charge) + 255) >> 8;
  }
  t->dc = (s->dc * (128 + ((12 * weight) >> 8)) + 255) >> 8;
  for (int i = 0; i < 2; ++i) {
    t->gain[i] = vld1q_s16(gain + 8 * i);
    t->one[i] = vld1q_s16(one + 8 * i);
    t->few[i] = vld1q_s16(few + 8 * i);
    t->many[i] = vld1q_s16(many + 8 * i);
  }
}

static inline void prepare_search(Search *search, const Scales *scale, int quality,
                                  const uint16_t (*rates)[10]) {
  search->rates = rates;
  const int fine = quality >= 85;
  const int ac = scale->y.ac;
  const int limit = qw_max(8, qw_min(14, (ac + 1) / 3));
  search->smooth = 256 * limit * limit;
  /* At fine steps, tiny differences rarely justify sixteen extra modes. */
  search->split = qw_max(700, (ac * ac * 15) >> 1);
  search->weight = qw_max(18, (ac * ac * (fine ? 160 : 148) + 128) >> 8);
  search->header = qw_max(29, (search->weight * (fine ? 18 : 17) + 8) >> 4);
  const unsigned cost = (ac * ac * (fine ? 17 : 38) + 512) >> 10;
  for (int i = 0; i < 100; ++i) {
    int cheap = 0;
    for (int j = 0; j < 10; ++j) {
      if (rates[i][j] < rates[i][cheap]) cheap = j;
      search->prices[i][j] = ((cost * rates[i][j]) << 4) + j;
    }
    search->prices[i][10] = search->prices[i][11] = UINT32_MAX;
    search->cheap[i] = (uint8_t)cheap;
  }
  price_levels(&search->texture.y, &scale->y, PLAIN, 0, fine);
  price_levels(&search->texture.y2, &scale->y2, COMBINED, 0, fine);
  price_levels(&search->flat.y, &scale->y, PLAIN, 1, fine);
  price_levels(&search->flat.y2, &scale->y2, COMBINED, 1, fine);
  price_levels(&search->color, &scale->uv, COLOR, 0, fine);
}

/* Occupied coefficients in zigzag order. SSE2 cannot shuffle bytes, so
 * assign each nonzero lane its bit in the result and sum the disjoint bits.
 * NEON can pack the shuffled byte masks; SSSE3 uses a movemask. */
#if defined(SIMDE_X86_SSSE3_NATIVE)
static inline __m128i scan_order(void) {
  return _mm_setr_epi8(0, 1, 4, 8, 5, 2, 3, 6, 9, 12, 13, 10, 7, 11, 14, 15);
}

enum { BITS_PER_COEFF = 1 };
static inline uint64_t occupied(int16x8_t lo, int16x8_t hi) {
  const __m128i zero = _mm_setzero_si128();
  const __m128i order = scan_order();
  __m128i mask = _mm_packs_epi16(_mm_cmpeq_epi16(simde_int16x8_to_m128i(lo), zero),
                                 _mm_cmpeq_epi16(simde_int16x8_to_m128i(hi), zero));
  return (uint64_t)(0xffffu ^ (unsigned)_mm_movemask_epi8(_mm_shuffle_epi8(mask, order)))
         << 48;
}
#elif (defined(__SSE2__) || defined(_M_X64)) && !defined(__SSSE3__)
enum { BITS_PER_COEFF = 1 };
static inline uint64_t occupied(int16x8_t lo, int16x8_t hi) {
  const uint16x8_t a = {1, 2, 32, 64, 4, 16, 128, 4096};
  const uint16x8_t b = {8, 256, 2048, 8192, 512, 1024, 16384, 32768};
  uint16x8_t lower = vandq_u16(vtstq_s16(lo, lo), a);
  uint16x8_t upper = vandq_u16(vtstq_s16(hi, hi), b);
  return (uint64_t)vaddvq_u16(vorrq_u16(lower, upper)) << 48;
}
#else
enum { BITS_PER_COEFF = 4 };
static inline uint64_t occupied(int16x8_t lo, int16x8_t hi) {
  const uint8x16_t order = {0,1,4,8,5,2,3,6,9,12,13,10,7,11,14,15};
  uint8x16_t mask = vcombine_u8(vmovn_u16(vtstq_s16(lo, lo)), vmovn_u16(vtstq_s16(hi, hi)));
  uint16x8_t pairs = vreinterpretq_u16_u8(vqtbl1q_u8(mask, order));
  return vget_lane_u64(vreinterpret_u64_u8(vshrn_n_u16(pairs, 4)), 0);
}
#endif

static inline int occupied_end(uint64_t mask) {
  return mask ? 16 - __builtin_clzll(mask) / BITS_PER_COEFF : 0;
}

static inline int16x8_t trim8(int16x8_t x, const Scale *s, const Trim *t, int i) {
  /* The upward-rounded reciprocal can overshoot by at most one level.
   * Check the actual quantization error before restoring the sign. */
  int16x8_t a = vabsq_s16(x);
  int16x8_t n = vqrdmulhq_s16(a, t->gain[i]);
  int16x8_t error = vsubq_s16(vmulq_s16(n, s->step[i]), a);
  int16x8_t limit = vbslq_s16(vcgtq_s16(n, vdupq_n_s16(4)), t->many[i], t->few[i]);
  limit = vbslq_s16(vceqq_s16(n, vdupq_n_s16(1)), t->one[i], limit);
  n = vaddq_s16(n, vreinterpretq_s16_u16(vcgtq_s16(error, limit)));
  int16x8_t sign = vshrq_n_s16(x, 15);
  return vsubq_s16(veorq_s16(n, sign), sign);
}

static inline int quantize(Matrix input, const Scale *s, const Trim *t,
                           int16_t *coded, int16_t *dequant) {
  if (!t) return reduce_levels(input, s, coded, dequant);
  int16x8_t lo = trim8(vcombine_s16(input.a, input.b), s, t, 0);
  int16x8_t hi = trim8(vcombine_s16(input.c, input.d), s, t, 1);
  uint64_t mask = occupied(lo, hi);
  if (!mask) return 0;
  scan_levels(coded, lo, hi);
  vst1q_s16(dequant, vmulq_s16(lo, s->step[0]));
  vst1q_s16(dequant + 8, vmulq_s16(hi, s->step[1]));
  int16_t raw[16];
  vector_store(raw, input);
  static const uint8_t position[16] = {0,1,4,8,5,2,3,6,9,12,13,10,7,11,14,15};
  for (;;) {
    int k = occupied_end(mask) - 1;
    int i = position[k];
    if (!k) return (unsigned)abs(raw[0]) >= t->dc;
    uint64_t earlier = mask & (UINT64_MAX >> ((16 - k) * BITS_PER_COEFF));
    int run = k - occupied_end(earlier);
    if ((unsigned)abs(raw[i]) >= t->tail[run]) return 1;
    coded[k] = dequant[i] = 0;
    if (!earlier) return 0;
    mask = earlier;
  }
}

/* Compare predictions in transform space. Estimate the coefficient bits
 * from the magnitude widths and the last occupied position. Distortion
 * and rate use the same fixed scale for both candidates. */
static inline unsigned estimate(Matrix f, const Scale *s, const Trim *t, unsigned weight) {
  int16x8_t l = vabsq_s16(vcombine_s16(f.a, f.b));
  int16x8_t h = vabsq_s16(vcombine_s16(f.c, f.d));
  int16x8_t a = vqrdmulhq_s16(l, t->gain[0]), b = vqrdmulhq_s16(h, t->gain[1]);
  int16x8_t d0 = vmlsq_s16(l, a, s->step[0]);
  int16x8_t d1 = vmlsq_s16(h, b, s->step[1]);
#if defined(SIMDE_X86_SSE2_NATIVE)
  const __m128i x = simde_int16x8_to_m128i(d0), y = simde_int16x8_to_m128i(d1);
  int32x4_t sum =
      simde_int32x4_from_m128i(_mm_add_epi32(_mm_madd_epi16(x, x), _mm_madd_epi16(y, y)));
#else
  int32x4_t sum = vmull_s16(vget_low_s16(d0), vget_low_s16(d0));
  sum = vmlal_s16(sum, vget_high_s16(d0), vget_high_s16(d0));
  sum = vmlal_s16(sum, vget_low_s16(d1), vget_low_s16(d1));
  sum = vmlal_s16(sum, vget_high_s16(d1), vget_high_s16(d1));
#endif
  uint64_t mask = occupied(a, b);
  unsigned end = occupied_end(mask);
  unsigned widths = 256 - vaddvq_s16(vaddq_s16(vclzq_s16(a), vclzq_s16(b)));
  return (unsigned)vaddvq_s32(sum) * 32 + weight * (widths * 17 + end * 9);
}

#if defined(SIMDE_X86_AVX2_NATIVE)
/* Compare the two already paired transforms without splitting them into
 * scalar candidates. Each 128-bit lane produces exactly one estimate. */
static inline __m256i estimate_both_rows(int16x8_t a, int16x8_t b) {
  const __m128i x = simde_int16x8_to_m128i(a), y = simde_int16x8_to_m128i(b);
  return _mm256_set_m128i(_mm_unpackhi_epi64(x, y), _mm_unpacklo_epi64(x, y));
}
static inline __m256i estimate_widths(__m256i a) {
  const __m256i nibble = _mm256_set1_epi8(15);
  const __m256i lut = _mm256_broadcastsi128_si256(
      _mm_setr_epi8(0, 1, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 4, 4, 4, 4));
  const __m256i hi = _mm256_and_si256(_mm256_srli_epi16(a, 4), nibble);
  const __m256i lo = _mm256_and_si256(a, nibble);
  __m256i widths = _mm256_blendv_epi8(
      _mm256_add_epi8(_mm256_shuffle_epi8(lut, hi), _mm256_set1_epi8(4)),
      _mm256_shuffle_epi8(lut, lo), _mm256_cmpeq_epi8(hi, _mm256_setzero_si256()));
  const __m256i upper = _mm256_srli_epi16(widths, 8);
  const __m256i lower = _mm256_and_si256(widths, _mm256_set1_epi16(255));
  return _mm256_blendv_epi8(_mm256_add_epi16(upper, _mm256_set1_epi16(8)), lower,
                            _mm256_cmpeq_epi16(upper, _mm256_setzero_si256()));
}
static inline void estimate_both(const int16x8_t r[4], const Scale *s, const Trim *t,
                                 unsigned weight, unsigned result[2]) {
  __m256i l = _mm256_abs_epi16(estimate_both_rows(r[0], r[1]));
  __m256i h = _mm256_abs_epi16(estimate_both_rows(r[2], r[3]));
  __m256i a =
      _mm256_mulhrs_epi16(l, _mm256_broadcastsi128_si256(simde_int16x8_to_m128i(t->gain[0])));
  __m256i b =
      _mm256_mulhrs_epi16(h, _mm256_broadcastsi128_si256(simde_int16x8_to_m128i(t->gain[1])));
  __m256i d0 = _mm256_sub_epi16(
      l,
      _mm256_mullo_epi16(a, _mm256_broadcastsi128_si256(simde_int16x8_to_m128i(s->step[0]))));
  __m256i d1 = _mm256_sub_epi16(
      h,
      _mm256_mullo_epi16(b, _mm256_broadcastsi128_si256(simde_int16x8_to_m128i(s->step[1]))));
  __m256i err = _mm256_add_epi32(_mm256_madd_epi16(d0, d0), _mm256_madd_epi16(d1, d1));
  err = _mm256_hadd_epi32(err, err);
  err = _mm256_hadd_epi32(err, err);
  __m256i widths = _mm256_sad_epu8(_mm256_add_epi16(estimate_widths(a), estimate_widths(b)),
                                   _mm256_setzero_si256());
  widths = _mm256_add_epi32(widths, _mm256_srli_si256(widths, 8));
  const __m256i order = _mm256_broadcastsi128_si256(scan_order());
  __m256i zero = _mm256_setzero_si256();
  __m256i present = _mm256_shuffle_epi8(
      _mm256_packs_epi16(_mm256_cmpeq_epi16(a, zero), _mm256_cmpeq_epi16(b, zero)), order);
  unsigned mask = ~(unsigned)_mm256_movemask_epi8(present);
  unsigned lo = mask & 65535, hi = mask >> 16;
  unsigned end0 = lo ? 32 - __builtin_clz(lo) : 0;
  unsigned end1 = hi ? 32 - __builtin_clz(hi) : 0;
  result[0] = (unsigned)_mm256_extract_epi32(err, 0) * 32 +
              weight * ((unsigned)_mm256_extract_epi32(widths, 0) * 17 + end0 * 9);
  result[1] = (unsigned)_mm256_extract_epi32(err, 4) * 32 +
              weight * ((unsigned)_mm256_extract_epi32(widths, 4) * 17 + end1 * 9);
}
#endif

static inline Matrix alternate(uint8x16_t src, const uint8x16_t pred[10], int ctx,
                               const Scale *s, const Trim *t,
                               const Search *search, int *best) {
  int cheap = search->cheap[ctx];
  if (*best == cheap) return forward_matrix(src, pred[*best]);
  int16x8_t r[4];
  uint8x16_t a = pred[*best], b = pred[cheap];
#if defined(SIMDE_X86_SSE2_NATIVE)
  const __m128i pixels = simde_uint8x16_to_m128i(src);
  const __m128i pa = simde_uint8x16_to_m128i(a), pb = simde_uint8x16_to_m128i(b);
  const __m128i zero = _mm_setzero_si128();
  __m128i x0 = _mm_unpacklo_epi32(pixels, pixels), x1 = _mm_unpackhi_epi32(pixels, pixels);
  __m128i p0 = _mm_unpacklo_epi32(pa, pb), p1 = _mm_unpackhi_epi32(pa, pb);
  r[0] = simde_int16x8_from_m128i(
      _mm_sub_epi16(_mm_unpacklo_epi8(x0, zero), _mm_unpacklo_epi8(p0, zero)));
  r[1] = simde_int16x8_from_m128i(
      _mm_sub_epi16(_mm_unpackhi_epi8(x0, zero), _mm_unpackhi_epi8(p0, zero)));
  r[2] = simde_int16x8_from_m128i(
      _mm_sub_epi16(_mm_unpacklo_epi8(x1, zero), _mm_unpacklo_epi8(p1, zero)));
  r[3] = simde_int16x8_from_m128i(
      _mm_sub_epi16(_mm_unpackhi_epi8(x1, zero), _mm_unpackhi_epi8(p1, zero)));
#else
  for (int i = 0; i < 4; i++) {
    uint32x2_t u = vreinterpret_u32_u8(vget_low_u8(src));
    uint32x2_t p = vzip1_u32(vreinterpret_u32_u8(vget_low_u8(a)),
                             vreinterpret_u32_u8(vget_low_u8(b)));
    r[i] = vreinterpretq_s16_u16(vsubl_u8(vreinterpret_u8_u32(vzip1_u32(u, u)),
                                          vreinterpret_u8_u32(p)));
    src = vextq_u8(src, src, 4);
    a = vextq_u8(a, a, 4);
    b = vextq_u8(b, b, 4);
  }
#endif
  qw_forward_pair(r);
  Matrix x = {vget_low_s16(r[0]), vget_low_s16(r[1]), vget_low_s16(r[2]), vget_low_s16(r[3])};
  Matrix y = {vget_high_s16(r[0]), vget_high_s16(r[1]), vget_high_s16(r[2]), vget_high_s16(r[3])};
  unsigned weight = search->weight;
  unsigned extra = (search->header * (search->rates[ctx][*best] - search->rates[ctx][cheap])) >> 5;
#if defined(SIMDE_X86_AVX2_NATIVE)
  unsigned score[2];
  estimate_both(r, s, t, weight, score);
  if (score[1] < score[0] + extra) {
#else
  if (estimate(y, s, t, weight) < estimate(x, s, t, weight) + extra) {
#endif
    *best = cheap;
    return y;
  }
  return x;
}
#endif
