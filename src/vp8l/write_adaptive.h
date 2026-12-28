/* SPDX-License-Identifier: Apache-2.0 */
/* Mode choice and spatial entropy modelling. */
#ifndef QUICKWEBP_WRITE_ADAPTIVE_H
#define QUICKWEBP_WRITE_ADAPTIVE_H
#include "write_tune.h"

typedef struct {
  int red, green, blue, alpha;
} Feature;

static inline uint8x8_t gradient8(uint8x8_t a, uint8x8_t b, uint8x8_t c, int half) {
  int16x8_t diff = vreinterpretq_s16_u16(vsubl_u8(a, c));
  if (half) {
    /* C division truncates toward zero, signed right shift rounds down. */
    diff = vshrq_n_s16(vsubq_s16(diff, vshrq_n_s16(diff, 15)), 1);
  }
  return vqmovun_s16(vreinterpretq_s16_u16(vaddw_u8(vreinterpretq_u16_s16(diff), b)));
}

static inline uint8x16_t gradient(uint8x16_t a, uint8x16_t b, uint8x16_t c, int half) {
  if (half) a = b = vhaddq_u8(a, b);
  return vcombine_u8(gradient8(vget_low_u8(a), vget_low_u8(b), vget_low_u8(c), half),
                     gradient8(vget_high_u8(a), vget_high_u8(b), vget_high_u8(c), half));
}

static inline uint8x16_t predict(int mode, uint8x16_t l, uint8x16_t t, uint8x16_t d,
                                 uint8x16_t r) {
  switch (mode) {
    case 1:
      return l;
    case 2:
      return t;
    case 3:
      return r;
    case 4:
      return d;
    case 5:
      return vhaddq_u8(vhaddq_u8(l, r), t);
    case 6:
      return vhaddq_u8(l, d);
    case 7:
      return vhaddq_u8(l, t);
    case 8:
      return vhaddq_u8(d, t);
    case 9:
      return vhaddq_u8(t, r);
    case 10:
      return vhaddq_u8(vhaddq_u8(l, d), vhaddq_u8(t, r));
    case 11:
      return choose(l, t, d);
    case 12:
      return gradient(l, t, d, 0);
    default:
      return gradient(l, t, d, 1);
  }
}

static inline uint8x16_t precision(uint8x16_t residual) {
  uint8x16_t mag = vreinterpretq_u8_s8(vabsq_s8(vreinterpretq_s8_u8(residual)));
  return vclzq_u8(mag);
}

static inline uint16x8_t tally(uint16x8_t acc, uint8x16_t x) {
  return vaddw_u8(vaddw_u8(acc, vget_low_u8(x)), vget_high_u8(x));
}

/* Estimate the cost of each mode from equally spaced rows. The number of
 * leading zero bits in the signed residual magnitude approximates how many
 * bits a short code will save over a flat 8-bit alphabet. */
static int pick_mode(const uint8_t *rgba, size_t stride, int x0, int x1, int y0, int y1,
                     int step, int green) {
  static const int modes[6] = {11, 1, 2, 7, 12, 13};
  uint16x8_t score[6] = {0};
  for (int y = qw_max(1, y0); y < y1; y += step) {
    const uint8_t *p = rgba + y * stride;
    const uint8_t *t = p - stride;
    for (int x = qw_max(1, x0); x + 4 <= x1; x += 4) {
      uint8x16_t pixel = vld1q_u8(p + 4 * x);
      uint8x16_t left = vld1q_u8(p + 4 * x - 4);
      uint8x16_t above = vld1q_u8(t + 4 * x);
      uint8x16_t corner = vld1q_u8(t + 4 * x - 4);
      WRITE_UNROLL
      for (int k = 0; k < 6; k++) {
        uint8x16_t pred = predict(modes[k], left, above, corner, above);
        uint8x16_t v = vsubq_u8(pixel, pred);
        if (green) v = subtract_green(v);
        score[k] = tally(score[k], precision(v));
      }
    }
  }
  int mode = 11;
  unsigned best = 0;
  for (int k = 0; k < 6; k++) {
    unsigned benefit = vaddlvq_u16(score[k]);
    if (benefit > best) {
      mode = modes[k];
      best = benefit;
    }
  }
  return mode;
}

static uint32_t filter_tile(const uint8_t *rgba, size_t stride, int width, int x0, int x1,
                            int y0, int y1, uint32_t *p, int mode, int green, int cross,
                            Feature *f) {
  uint8x16_t seen = vdupq_n_u8(0);
  uint16x8_t scores = vdupq_n_u16(0);
  for (int y = y0; y < y1; y++) {
    const uint8_t *src = rgba + y * stride;
    const uint8_t *top = y ? src - stride : src;
    for (int x = x0; x < x1; x += 4) {
      uint8x16_t c, u, l, d, r;
      if (x + 4 <= x1) {
        c = vld1q_u8(src + 4 * x);
        u = vld1q_u8(top + 4 * x);
      } else {
        uint8_t tail[32] = {0};
        memcpy(tail, src + 4 * x, (size_t)(x1 - x) * 4);
        memcpy(tail + 16, top + 4 * x, (size_t)(x1 - x) * 4);
        c = vld1q_u8(tail);
        u = vld1q_u8(tail + 16);
      }
      if (!x || x + 4 > x1) {
        uint32_t left = x ? read_pixel(src + 4 * x - 4) : 0xff000000u;
        uint32_t corner = x ? read_pixel(top + 4 * x - 4) : left;
        l = vextq_u8(vreinterpretq_u8_u32(vdupq_n_u32(left)), c, 12);
        d = vextq_u8(vreinterpretq_u8_u32(vdupq_n_u32(corner)), u, 12);
      } else {
        l = vld1q_u8(src + 4 * x - 4);
        d = vld1q_u8(top + 4 * x - 4);
      }
      if (x + 5 <= width) {
        r = vld1q_u8(top + 4 * x + 4);
      } else {
        /* The format takes the first pixel of this row for the one beyond the end above. */
        uint8_t next[16];
        for (int i = 0; i < 4; i++)
          memcpy(next + 4 * i, x + i + 1 < width ? top + 4 * (x + i + 1) : src, 4);
        r = vld1q_u8(next);
      }
      uint8x16_t pred = y ? predict(mode, l, u, d, r) : l;
      if (y && !x) {
        pred = vreinterpretq_u8_u32(
            vsetq_lane_u32(read_pixel(top), vreinterpretq_u32_u8(pred), 0));
      }
      uint8x16_t v = vsubq_u8(c, pred);
      if (green) v = subtract_green(v);
      if (cross) v = rotate_colour(v, cross);
      if (x + 4 <= x1) {
        vst1q_u32(p + width * y + x, vreinterpretq_u32_u8(v));
      } else {
        uint8_t tail[16];
        vst1q_u8(tail, v);
        memcpy(p + width * y + x, tail, (size_t)(x1 - x) * 4);
        memset(tail + (x1 - x) * 4, 0, (size_t)(4 - x1 + x) * 4);
        v = vld1q_u8(tail);
      }
      seen = vorrq_u8(seen, v);
      scores = tally(scores, precision(v));
    }
  }
  uint16x4_t sum = vadd_u16(vget_low_u16(scores), vget_high_u16(scores));
  int n = (x1 - x0) * (y1 - y0);
  int padded = ((x1 - x0 + 3) & ~3) * (y1 - y0);
  f->red = (8 * padded - vget_lane_u16(sum, 0)) * 16 / n;
  f->green = (8 * padded - vget_lane_u16(sum, 1)) * 16 / n;
  f->blue = (8 * padded - vget_lane_u16(sum, 2)) * 16 / n;
  f->alpha = (8 * padded - vget_lane_u16(sum, 3)) * 16 / n;
  uint32x4_t a = vreinterpretq_u32_u8(seen);
  uint32x2_t b = vorr_u32(vget_low_u32(a), vget_high_u32(a));
  return vget_lane_u32(b, 0) | vget_lane_u32(b, 1);
}

#if defined(SIMDE_X86_AVX2_NATIVE)
/* Process a complete interior tile row (eight RGBA pixels). These predictors
 * have the same byte arithmetic and per-pixel ties as predict(). */
static inline __m256i avg8_wide(__m256i a, __m256i b) {
  const __m256i odd = _mm256_and_si256(_mm256_xor_si256(a, b), _mm256_set1_epi8(1));
  return _mm256_sub_epi8(_mm256_avg_epu8(a, b), odd);
}

static inline __m256i sad4_wide(__m256i a, __m256i b) {
  __m256i diff = _mm256_sub_epi8(_mm256_max_epu8(a, b), _mm256_min_epu8(a, b));
  return _mm256_madd_epi16(_mm256_maddubs_epi16(diff, _mm256_set1_epi8(1)),
                           _mm256_set1_epi16(1));
}

static inline __m256i gradient_wide(__m256i a, __m256i b, __m256i c, int half) {
  const __m256i zero = _mm256_setzero_si256();
  if (half) a = b = avg8_wide(a, b);
  __m256i lo = _mm256_sub_epi16(_mm256_unpacklo_epi8(a, zero),
                                 _mm256_unpacklo_epi8(c, zero));
  __m256i hi = _mm256_sub_epi16(_mm256_unpackhi_epi8(a, zero),
                                 _mm256_unpackhi_epi8(c, zero));
  if (half) {
    lo = _mm256_srai_epi16(_mm256_sub_epi16(lo, _mm256_srai_epi16(lo, 15)), 1);
    hi = _mm256_srai_epi16(_mm256_sub_epi16(hi, _mm256_srai_epi16(hi, 15)), 1);
  }
  return _mm256_packus_epi16(_mm256_add_epi16(lo, _mm256_unpacklo_epi8(b, zero)),
                             _mm256_add_epi16(hi, _mm256_unpackhi_epi8(b, zero)));
}

static inline __m256i predict_wide(int mode, __m256i l, __m256i t, __m256i d, __m256i r) {
  switch (mode) {
    case 1: return l;
    case 2: return t;
    case 3: return r;
    case 4: return d;
    case 5: return avg8_wide(avg8_wide(l, r), t);
    case 6: return avg8_wide(l, d);
    case 7: return avg8_wide(l, t);
    case 8: return avg8_wide(d, t);
    case 9: return avg8_wide(t, r);
    case 10: return avg8_wide(avg8_wide(l, d), avg8_wide(t, r));
    case 11: return _mm256_blendv_epi8(t, l, _mm256_cmpgt_epi32(sad4_wide(l, d),
                                                              sad4_wide(t, d)));
    case 12: return gradient_wide(l, t, d, 0);
    default: return gradient_wide(l, t, d, 1);
  }
}

static inline __m256i green_wide(__m256i residual) {
  const __m128i mask = _mm_setr_epi8(1, -128, 1, -128, 5, -128, 5, -128,
                                    9, -128, 9, -128, 13, -128, 13, -128);
  return _mm256_sub_epi8(residual, _mm256_shuffle_epi8(residual, _mm256_broadcastsi128_si256(mask)));
}

static inline __m256i precision_wide(__m256i residual) {
  const __m256i mag = _mm256_abs_epi8(residual);
  const __m256i nibble = _mm256_set1_epi8(15);
  const __m128i lut = _mm_setr_epi8(4, 3, 2, 2, 1, 1, 1, 1,
                                   0, 0, 0, 0, 0, 0, 0, 0);
  const __m256i table = _mm256_broadcastsi128_si256(lut);
  const __m256i hi = _mm256_and_si256(_mm256_srli_epi16(mag, 4), nibble);
  const __m256i lo = _mm256_and_si256(mag, nibble);
  const __m256i high = _mm256_shuffle_epi8(table, hi);
  const __m256i low = _mm256_add_epi8(_mm256_shuffle_epi8(table, lo), _mm256_set1_epi8(4));
  return _mm256_blendv_epi8(high, low, _mm256_cmpeq_epi8(hi, _mm256_setzero_si256()));
}

WRITE_INLINE int interior_mode_wide(const uint8_t *src, size_t stride, int green,
                                    Feature *feature, int full) {
  static const int modes[] = {11, 1, 2, 7, 12, 13, 3, 4, 5, 6, 8, 9, 10};
  __m256i wide[13] = {0};
  for (int y = 0; y < 8; ++y) {
    const uint8_t *a = src + y * stride;
    const __m256i p = _mm256_loadu_si256((const __m256i *)a);
    const __m256i l = _mm256_loadu_si256((const __m256i *)(a - 4));
    const __m256i t = _mm256_loadu_si256((const __m256i *)(a - stride));
    const __m256i d = _mm256_loadu_si256((const __m256i *)(a - stride - 4));
    const __m256i r = _mm256_loadu_si256((const __m256i *)(a - stride + 4));
    WRITE_UNROLL
    for (int k = 0; k < (full ? 13 : 9); ++k) {
      __m256i v = _mm256_sub_epi8(p, predict_wide(modes[k], l, t, d, r));
      if (green) v = green_wide(v);
      wide[k] = _mm256_add_epi8(wide[k], precision_wide(v));
    }
  }
  int best = 0, index = 0;
  uint8x16_t scores[13];
  WRITE_UNROLL
  for (int k = 0; k < (full ? 13 : 9); ++k) {
    /* Exactly the same lane sums as the narrow path, at most 128 each. */
    scores[k] = simde_uint8x16_from_m128i(_mm_add_epi8(_mm256_castsi256_si128(wide[k]),
                                                       _mm256_extracti128_si256(wide[k], 1)));
    int score = vaddlvq_u8(scores[k]);
    if (score > best) index = k, best = score;
  }
  uint16x8_t sums = tally(vdupq_n_u16(0), scores[index]);
  uint16x4_t sum = vadd_u16(vget_low_u16(sums), vget_high_u16(sums));
  feature->red = 128 - (vget_lane_u16(sum, 0) >> 2);
  feature->green = 128 - (vget_lane_u16(sum, 1) >> 2);
  feature->blue = 128 - (vget_lane_u16(sum, 2) >> 2);
  feature->alpha = 128 - (vget_lane_u16(sum, 3) >> 2);
  return modes[index];
}
#endif

/* The interior of an 8x8 prediction block has neither padding nor edge
 * predictors. Accumulate per-lane scores without widening: at most
 * 16 candidate vectors contribute eight leading zeros in any lane. */
WRITE_INLINE int interior_mode_narrow(const uint8_t *src, size_t stride, int green,
                                      Feature *feature, int full) {
  static const int modes[] = {11, 1, 2, 7, 12, 13, 3, 4, 5, 6, 8, 9, 10};
  uint8x16_t scores[13] = {0};
  for (int y = 0; y < 8; y++) {
    const uint8_t *line = src + y * stride;
    for (int j = 0; j < 2; j++) {
      const uint8_t *a = line + 16 * j;
      uint8x16_t pixel = vld1q_u8(a);
      uint8x16_t l = vld1q_u8(a - 4);
      uint8x16_t u = vld1q_u8(a - stride);
      uint8x16_t d = vld1q_u8(a - stride - 4);
      WRITE_UNROLL
      for (int k = 0; k < (full ? 13 : 9); k++) {
        uint8x16_t v = vsubq_u8(pixel, predict(modes[k], l, u, d, vld1q_u8(a - stride + 4)));
        if (green) v = subtract_green(v);
        scores[k] = vaddq_u8(scores[k], precision(v));
      }
    }
  }
  int best = 0, index = 0;
  WRITE_UNROLL
  for (int k = 0; k < (full ? 13 : 9); k++) {
    int score = vaddlvq_u8(scores[k]);
    if (score > best) index = k, best = score;
  }
  uint16x8_t sums = tally(vdupq_n_u16(0), scores[index]);
  uint16x4_t sum = vadd_u16(vget_low_u16(sums), vget_high_u16(sums));
  feature->red = 128 - (vget_lane_u16(sum, 0) >> 2);
  feature->green = 128 - (vget_lane_u16(sum, 1) >> 2);
  feature->blue = 128 - (vget_lane_u16(sum, 2) >> 2);
  feature->alpha = 128 - (vget_lane_u16(sum, 3) >> 2);
  return modes[index];
}

WRITE_INLINE int interior_mode(const uint8_t *src, size_t stride, int green, Feature *feature,
                               int full) {
#if defined(SIMDE_X86_AVX2_NATIVE)
  return interior_mode_wide(src, stride, green, feature, full);
#else
  return interior_mode_narrow(src, stride, green, feature, full);
#endif
}

WRITE_INLINE uint8x16_t interior_residuals(const uint8_t *src, size_t stride, uint32_t *out,
                                           int width, int mode, int green, int cross) {
  uint8x16_t seen = vdupq_n_u8(0);
  for (int y = 0; y < 8; y++) {
    const uint8_t *line = src + y * stride;
    for (int x = 0; x < 8; x += 4) {
      const uint8_t *a = line + 4 * x;
      uint8x16_t pred = predict(mode, vld1q_u8(a - 4), vld1q_u8(a - stride),
                                vld1q_u8(a - stride - 4), vld1q_u8(a - stride + 4));
      uint8x16_t v = vsubq_u8(vld1q_u8(a), pred);
      if (green) v = subtract_green(v);
      if (cross) v = rotate_colour(v, cross);
      seen = vorrq_u8(seen, v);
      vst1q_u32(out + y * width + x, vreinterpretq_u32_u8(v));
    }
  }
  return seen;
}

static uint32_t interior(const uint8_t *src, size_t stride, uint32_t *out, int width,
                         int mode, int green, int cross) {
  uint8x16_t mask;
#define TILE(m)                                                          \
  case m:                                                                \
    mask = interior_residuals(src, stride, out, width, m, green, cross); \
    break
  switch (mode) {
    TILE(1);
    TILE(2);
    TILE(7);
    TILE(11);
    TILE(12);
    TILE(13);
    TILE(3);
    TILE(4);
    TILE(5);
    TILE(6);
    TILE(8);
    TILE(9);
    TILE(10);
    default:
      __builtin_unreachable();
  }
#undef TILE
  uint32x4_t a = vreinterpretq_u32_u8(mask);
  uint32x2_t b = vorr_u32(vget_low_u32(a), vget_high_u32(a));
  return vget_lane_u32(b, 0) | vget_lane_u32(b, 1);
}

static inline int square(int x) {
  return x * x;
}

static int distance(const Feature *a, const Feature *b) {
  return square(a->green - b->green) + square(a->red - b->red) + square(a->blue - b->blue) +
         square(a->alpha - b->alpha);
}

enum { MAX_GROUPS = 48 };

/* Seed cluster centres by farthest point sampling. Integer centroids keep
 * ties identical across architectures. */
static int cluster(const Feature *features, int n, int k, uint8_t *regions,
                   Feature *centres) {
  centres[0] = features[0];
  for (int i = 0; i < n; i++) regions[i] = 0;
  int step = n / 700 + 1;
  for (int j = 1; j < k; j++) {
    int farthest = 0;
    for (int i = 0; i < n; i += step) {
      int old = distance(features + i, centres + regions[i]);
      int d = distance(features + i, centres + j - 1);
      if (d < old) regions[i] = (uint8_t)(j - 1);
      int nearest = qw_min(old, d);
      if (nearest > farthest) farthest = nearest, centres[j] = features[i];
    }
    if (farthest < 64) {
      k = j;
      break;
    }
  }
  for (int pass = 0; pass < 3; pass++) {
    Feature sums[MAX_GROUPS] = {{0}};
    int count[MAX_GROUPS] = {0};
    for (int i = 0; i < n; i += step) {
      Feature x = features[i];
      int nearest = 0, best = distance(&x, centres);
      for (int j = 1; j < k; j++) {
        int d = distance(&x, centres + j);
        if (d < best) nearest = j, best = d;
      }
      regions[i] = (uint8_t)nearest;
      count[nearest]++;
      sums[nearest].red += x.red;
      sums[nearest].green += x.green;
      sums[nearest].blue += x.blue;
      sums[nearest].alpha += x.alpha;
    }
    for (int j = 0; j < k; j++) {
      int m = count[j];
      if (!m) continue;
      centres[j].red = (sums[j].red + m / 2) / m;
      centres[j].green = (sums[j].green + m / 2) / m;
      centres[j].blue = (sums[j].blue + m / 2) / m;
      centres[j].alpha = (sums[j].alpha + m / 2) / m;
    }
  }
  return k;
}

/* Assign the full-resolution grid in parallel, immediately before
 * computing each strip's frequency tables. */
static void assign_regions(const Feature *features, const Feature *centres, int k,
                           uint8_t *regions, int first, int end) {
  if (k == 1) return;
  for (int i = first; i < end; i++) {
    int nearest = 0, best = distance(features + i, centres);
    for (int j = 1; j < k; j++) {
      int d = distance(features + i, centres + j);
      if (d < best) nearest = j, best = d;
    }
    regions[i] = (uint8_t)nearest;
  }
}

#endif
