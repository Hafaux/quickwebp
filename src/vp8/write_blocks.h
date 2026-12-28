/* Each reconstructed edge is written once. A worker consumes the bottom
 * edges north of it and retains the right edge locally for the next block. */
#ifndef QUICKWEBP_WRITE_BLOCKS_H
#define QUICKWEBP_WRITE_BLOCKS_H
#include "vp8/write_compact.h"

typedef struct {
  uint8_t sample[32];  /* 16 luma, 8 U, 8 V */
  uint8_t mode[4];
  Presence nz;
} Border;

typedef struct {
  const uint8_t *y, *u, *v, *coverage, *alpha;
  int width, height, cols, rows;
  int dense, quality;
  Scales scale[4];
  Search *search;
  const uint32_t (*prices)[12];
  const qw_choice *choice;
  Prediction *map;
  Border *edge;
} Picture;

static inline uint8x16_t motion_row(uint8x16_t top, int shift) {
  int16x8_t delta = vdupq_n_s16((int16_t)shift);
  return add_delta(top, delta, delta);
}

static inline uint32x4_t add_squares(uint32x4_t sum, uint8x16_t d) {
#if defined(__ARM_FEATURE_DOTPROD)
  return vdotq_u32(sum, d, d);
#elif defined(SIMDE_X86_SSE2_NATIVE)
  /* Pairwise squares are a single pmaddwd after widening bytes. */
  const __m128i x = simde_uint8x16_to_m128i(d), zero = _mm_setzero_si128();
  const __m128i lo = _mm_unpacklo_epi8(x, zero), hi = _mm_unpackhi_epi8(x, zero);
  return simde_uint32x4_from_m128i(_mm_add_epi32(simde_uint32x4_to_m128i(sum),
      _mm_add_epi32(_mm_madd_epi16(lo, lo), _mm_madd_epi16(hi, hi))));
#else
  uint8x8_t a = vget_low_u8(d), b = vget_high_u8(d);
  return vpadalq_u16(vpadalq_u16(sum, vmull_u8(a, a)), vmull_u8(b, b));
#endif
}

static inline int mean_edges(int top, int left, int a, int b, int n) {
  if (a && b) return (top + left + n) / (2 * n);
  if (!a && !b) return 128;
  return ((a ? top : left) + n / 2) / n;
}

static int choose_luma(const uint8_t *src, int pitch, const uint8_t *up,
                       const uint8_t *side, int corner, int x, int y,
                       uint8_t *pred, int forced, const Search *search,
                       const LumaTrim **trim) {
  uint8x16_t north = vld1q_u8(up);
  uint8x16_t west = vld1q_u8(side);
  int dc = mean_edges(vaddlvq_u8(north), vaddlvq_u8(west), y, x, 16);
  uint8x16_t flat = vdupq_n_u8((uint8_t)dc);
  uint32x4_t accum[4] = {{0}};
  uint16x8_t total = vdupq_n_u16(0);
  if (!forced) {
    for (int i = 0; i < 16; ++i) {
      uint8x16_t row = vld1q_u8(src + i * pitch);
      if (search) total = vpadalq_u8(total, row);
      uint8x16_t delta = motion_row(north, side[i] - corner);
      accum[0] = add_squares(accum[0], vabdq_u8(row, flat));
      accum[1] = add_squares(accum[1], vabdq_u8(row, delta));
      accum[2] = add_squares(accum[2], vabdq_u8(row, north));
      accum[3] = add_squares(accum[3], vabdq_u8(row, vdupq_n_u8(side[i])));
    }
  }
  /* The mode prices are rounded to whole squared pixel units. On a tie
   * horizontal must precede vertical: a gain of exactly 20 units is enough
   * for horizontal. DC and true motion still take priority over both. */
  unsigned best = vaddvq_u32(accum[0]);
  int mode = 0;
  static const unsigned bias[] = {0, 106, 86, 106};
  static const int order[] = {1, 3, 2};
  for (int j = 0; j < 3; ++j) {
    int i = order[j];
    unsigned value = vaddvq_u32(accum[i]) + bias[i];
    if (value < best) {
      mode = i;
      best = value;
    }
  }
  if (search) {
    /* Subtract the DC component of the residual energy to obtain the
     * source variance. Smooth areas retain more weak coefficients. */
    int sum = (int)vaddvq_u16(total) - dc * 256;
    int err = (int)(vaddvq_u32(accum[0]) - ((sum * (unsigned)sum) >> 8));
    *trim = err < search->smooth ? &search->flat : &search->texture;
    if (best > (unsigned)search->split) return 4;
  }
  if ((!x || !y) && !forced) {
    uint8x16_t first = vdupq_n_u8(*src), diff = vdupq_n_u8(0);
    for (int i = 0; i < 16; ++i)
      diff = vorrq_u8(diff, veorq_u8(first, vld1q_u8(src + i * pitch)));
    if (vmaxvq_u8(diff) == 0) mode = x ? 2 : 0;
  }
  for (int i = 0; i < 16; ++i) {
    uint8x16_t row = mode == 0 ? flat : mode == 2 ? north :
                     mode == 3 ? vdupq_n_u8(side[i]) : motion_row(north, side[i] - corner);
    vst1q_u8(pred + 16 * i, row);
  }
  return mode;
}

static inline void edge4(uint8x16_t block, uint8_t *bottom, uint8_t *right,
                         int last_y, int last_x) {
  if (last_y) {
    uint32_t v = vgetq_lane_u32(vreinterpretq_u32_u8(block), 3);
    memcpy(bottom, &v, 4);
  }
  if (last_x) {
    const uint8x8_t pattern = {3,7,11,15,0,0,0,0};
    uint8x8_t bytes = vqtbl1_u8(block, pattern);
    uint32_t v = vget_lane_u32(vreinterpret_u32_u8(bytes), 0);
    memcpy(right, &v, 4);
  }
}

static void big_luma(const uint8_t *src, int pitch, const uint8_t *pred,
                     const Scales *scale, uint8_t *bottom, uint8_t *right,
                     Levels *levels, const LumaTrim *t) {
  int16_t dc[16], freq[16][16], low[16];
  uint32_t active = 0;
  for (int k = 0; k < 16; k += 2) {
    const int row = k & 12, col = (k & 3) * 4;
    Matrix f[2];
    horizontal_pair(src + row * pitch + col, pitch, pred + row * 16 + col, 16, f);
    for (int j = 0; j < 2; ++j) {
      dc[k+j] = vget_lane_s16(f[j].a, 0);
      f[j].a = vset_lane_s16(0, f[j].a, 0);
      int present = quantize(f[j], &scale->y, t ? &t->y : NULL,
                             levels->v[k+j], freq[k+j]);
      active |= (uint32_t)present << (k+j);
    }
  }
  int has_dc = quantize(fwht(dc), &scale->y2, t ? &t->y2 : NULL,
                        levels->v[24], low);
  active |= (uint32_t)has_dc << 24;
  levels->nonempty = active;
  if (has_dc) inverse_dc(low, dc);
  else memset(dc, 0, sizeof(dc));
  /* Only the outside seven squares affect any future prediction. */
  for (int k = 3; k < 16; k += k < 11 ? 4 : 1) {
    const int row = k & 12, col = (k & 3) * 4;
    uint8x16_t v = read_square(pred + row * 16 + col, 16);
    if (active) v = correct(v, freq[k], dc[k], (active >> k) & 1);
    edge4(v, bottom + col, right + row, row == 12, col == 12);
  }
}

/* Score all directions from the same boundary. Four-way reduction keeps
 * the sums in SIMD registers. The low nibble orders ties by mode number. */
static inline void small_predictions(uint32_t left, uint32_t top, uint32_t ext,
                                     uint32_t corner, uint8x16_t pred[10]) {
  const uint8x8_t sides = vcreate_u8((uint64_t)left << 32 | top);
  pred[0] = vdupq_n_u8((vaddlv_u8(sides) + 4) >> 3);
  const uint8x16_t raw = vcombine_u8(vcreate_u8((uint64_t)corner << 32 | left),
                                     vcreate_u8((uint64_t)ext << 32 | top));
  const uint8x16_t repeat = {0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3};
  const uint8x16_t side = vqtbl1q_u8(raw, repeat);
  const uint8x8_t pivot = vdup_n_u8(corner);
  const uint8x16_t north = vreinterpretq_u8_u32(vdupq_n_u32(top));
  pred[1] = add_delta(north, vreinterpretq_s16_u16(vsubl_u8(vget_low_u8(side), pivot)),
                      vreinterpretq_s16_u16(vsubl_u8(vget_high_u8(side), pivot)));
  const uint8x16_t index = {3,3,3,3,2,1,0,4,8,9,10,11,12,13,14,15};
  const uint8x16_t edge = vqtbl1q_u8(raw, index);
  for (int k = 2; k < 10; ++k) pred[k] = directional(edge, k);
}

static inline uint32x4_t add_four(uint32x4_t a, uint32x4_t b, uint32x4_t c,
                                  uint32x4_t d) {
  return vpaddq_u32(vpaddq_u32(a,b), vpaddq_u32(c,d));
}

static inline int best_small(uint8x16_t src, const uint8x16_t pred[10],
                              const uint32_t *prices, int compact) {
  const uint32x4_t zero = vdupq_n_u32(0);
  uint32x4_t d[10];
  for (int k = 0; k < 10; ++k)
    d[k] = add_squares(zero, vabdq_u8(src, pred[k]));
  uint32x4_t a = add_four(d[0], d[1], d[2], d[3]);
  uint32x4_t b = add_four(d[4], d[5], d[6], d[7]);
  uint32x4_t c = add_four(d[8], d[9], zero, zero);
  if (compact) {
    /* A constant shift is cheap to code with the DC coefficient. Discount
     * three quarters of its squared error when comparing directions. */
    uint32_t dc[12] = {0};
    int sum = vaddlvq_u8(src);
    for (int j = 0; j < 10; ++j) {
      int delta = sum - (int)vaddlvq_u8(pred[j]);
      dc[j] = (unsigned)(3 * delta * delta) >> 6;
    }
    a = vsubq_u32(a, vld1q_u32(dc));
    b = vsubq_u32(b, vld1q_u32(dc + 4));
    c = vsubq_u32(c, vld1q_u32(dc + 8));
  }
  uint32x4_t scores = vaddq_u32(vld1q_u32(prices), vshlq_n_u32(a, 12));
  scores = vminq_u32(scores, vaddq_u32(vld1q_u32(prices + 4), vshlq_n_u32(b, 12)));
  scores = vminq_u32(scores, vaddq_u32(vld1q_u32(prices + 8), vshlq_n_u32(c, 12)));
  return (int)(vminvq_u32(scores) & 15);
}

/* A fully transparent luma square can use its DC prediction without
 * residuals. Pass a raster-ordered bit mask to the dependency walk. */
static inline unsigned hidden_squares(const Picture *pic, int x, int y) {
  if (!pic->coverage || pic->coverage[y * pic->cols + x] == 255 ||
      (x + 1) * 16 > pic->width || (y + 1) * 16 > pic->height) return 0;
  unsigned mask = 0;
  const uint32x4_t weights = {1, 2, 4, 8};
  const uint8_t *alpha = pic->alpha + (y * pic->width + x) * 16;
  for (int j = 0; j < 4; ++j) {
    uint8x16_t row = vdupq_n_u8(0);
    for (int k = 0; k < 4; ++k)
      row = vorrq_u8(row, vld1q_u8(alpha + (j * 4 + k) * pic->width));
    uint32x4_t empty = vceqq_u32(vreinterpretq_u32_u8(row), vdupq_n_u32(0));
    mask |= vaddvq_u32(vandq_u32(weights, empty)) << (4 * j);
  }
  return mask;
}

static void small_luma(const uint8_t *src, int pitch, const Border *up,
                       uint32_t extension, uint8_t corner, Border *left,
                       Border *bottom, const Scale *scale, Prediction *mode,
                       Levels *levels, const Search *search, const Trim *trim,
                       unsigned hidden, const uint32_t (*prices)[12]) {
  /* Each square only needs the four samples facing it from each side.
   * Preserve the old upper-right pixel as the next square's corner. */
  uint32_t upper[5], west[4], diagonal[4];
  memcpy(upper, up->sample, 16);
  upper[4] = extension;
  memcpy(west, left->sample, 16);
  diagonal[0] = corner;
  for (int i = 1; i < 4; ++i) diagonal[i] = west[i - 1] >> 24;
  memcpy(bottom->mode, up->mode, 4);
  uint32_t mask = 0;
  /* Visit by increasing 2*r + c. Squares at the same depth are independent,
   * even with the upper-right dependency. Output indices remain raster ordered. */
  static const uint8_t order[16] = {0,1,2,4,3,5,8,6,9,7,12,10,13,11,14,15};
  for (int z = 0; z < 16; ++z) {
    int k = order[z], r = k >> 2, c = k & 3;
    if ((hidden >> k) & 1) {
      const uint8x8_t edges = vcreate_u8((uint64_t)west[r] << 32 | upper[c]);
      diagonal[r] = upper[c] >> 24;
      upper[c] = west[r] = ((vaddlv_u8(edges) + 4u) >> 3) * 0x01010101u;
      bottom->mode[c] = left->mode[r] = mode->small[k] = 0;
      continue;
    }
    uint8x16_t source = read_square(src + 4 * (r * pitch + c), pitch);
    const int ctx = 10 * bottom->mode[c] + left->mode[r];
    uint8x16_t pred[10];
    small_predictions(west[r], upper[c], upper[c + 1], diagonal[r], pred);
    diagonal[r] = upper[c] >> 24;
    int m = best_small(source, pred, prices[ctx],
                       search != NULL);
    Matrix f = search ? alternate(source, pred, ctx, scale, trim, search, &m)
                      : forward_matrix(source, pred[m]);
    uint8x16_t v = pred[m];
    bottom->mode[c] = left->mode[r] = mode->small[k] = (uint8_t)m;
    int16_t dequant[16];
    if (quantize(f, scale, trim, levels->v[k], dequant)) {
      mask |= 1u << k;
      v = correct(v, dequant, dequant[0], 1);
    }
    upper[c] = vgetq_lane_u32(vreinterpretq_u32_u8(v), 3);
    const uint8x8_t index = {3,7,11,15,0,0,0,0};
    west[r] = vget_lane_u32(vreinterpret_u32_u8(vqtbl1_u8(v, index)), 0);
  }
  memcpy(bottom->sample, upper, 16);
  memcpy(left->sample, west, 16);
  levels->nonempty = mask;
}

static inline void chroma_prediction(uint8_t *pred, int mode, int x, int y,
                                     const uint8_t *up, const uint8_t *side,
                                     int corner) {
  uint8x8_t top = vld1_u8(up);
  if (!mode) {
    int dc = mean_edges(vaddlv_u8(top), vaddlv_u8(vld1_u8(side)), y, x, 8);
    memset(pred, dc, 64);
  } else if (mode == 1) {
    for (int i = 0; i < 8; ++i) {
      int16x8_t d = vdupq_n_s16(side[i] - corner);
      vst1_u8(pred + 8 * i, vqmovun_s16(vreinterpretq_s16_u16(
                      vaddw_u8(vreinterpretq_u16_s16(d), top))));
    }
  } else {
    for (int i = 0; i < 8; ++i)
      vst1_u8(pred + 8 * i, mode == 2 ? top : vdup_n_u8(side[i]));
  }
}

static inline int best_chroma(const uint8_t *u, const uint8_t *v, int stride,
                              int x, int y, const uint8_t *north, const uint8_t *left,
                              const uint8_t *corner) {
  uint8x16_t top = vld1q_u8(north), side = vld1q_u8(left);
  int dc_u = mean_edges(vaddlv_u8(vget_low_u8(top)), vaddlv_u8(vget_low_u8(side)), y, x, 8);
  int dc_v = mean_edges(vaddlv_u8(vget_high_u8(top)), vaddlv_u8(vget_high_u8(side)), y, x, 8);
  uint8x16_t flat = vcombine_u8(vdup_n_u8((uint8_t)dc_u), vdup_n_u8((uint8_t)dc_v));
  uint32x4_t accum[4] = {{0}};
  for (int i = 0; i < 8; ++i) {
    uint8x16_t row = vcombine_u8(vld1_u8(u + i * stride), vld1_u8(v + i * stride));
    uint8x16_t s = vcombine_u8(vdup_n_u8(left[i]), vdup_n_u8(left[i+8]));
    uint8x16_t tm = add_delta(top, vdupq_n_s16(left[i] - corner[7]),
                              vdupq_n_s16(left[i+8] - corner[15]));
    accum[0] = add_squares(accum[0], vabdq_u8(row, flat));
    accum[1] = add_squares(accum[1], vabdq_u8(row, tm));
    accum[2] = add_squares(accum[2], vabdq_u8(row, top));
    accum[3] = add_squares(accum[3], vabdq_u8(row, s));
  }
  unsigned best = vaddvq_u32(accum[0]);
  int mode = 0;
  for (int i = 1; i < 4; ++i) {
    unsigned score = vaddvq_u32(accum[i]);
    if (score < best) {
      best = score;
      mode = i;
    }
  }
  return mode;
}

static void encode_chroma(const uint8_t *src, int pitch, const uint8_t *pred,
                          const Scale *scale, const Trim *trim, int spread, int offset,
                          uint8_t *bottom, uint8_t *right, Levels *levels) {
  Matrix f[4];
  int16_t dc[4];
  horizontal_pair(src, pitch, pred, 8, f);
  horizontal_pair(src + pitch * 4, pitch, pred + 32, 8, f + 2);
  for (int i = 0; i < 4; ++i) dc[i] = vget_lane_s16(f[i].a, 0);
  if (spread) {
    int residual = diffuse(dc, 0, scale);
    int from_top = diffuse(dc + 1, residual, scale);
    int from_left = diffuse(dc + 2, (7 * residual) >> 3, scale);
    dc[3] += from_left + ((7 * from_top) >> 3);
  }
  for (int i = 0; i < 4; ++i) {
    int16_t dequant[16];
    const int k = i + offset;
    f[i].a = vset_lane_s16(dc[i], f[i].a, 0);
    int nz = quantize(f[i], scale, trim, levels->v[k], dequant);
    levels->nonempty |= (uint32_t)nz << k;
    if (i) {
      uint8x16_t v = read_square(pred + (i >> 1) * 32 + (i & 1) * 4, 8);
      if (nz) v = correct(v, dequant, dequant[0], 1);
      edge4(v, bottom + 4 * (i & 1), right + 4 * (i >> 1), i >> 1, i & 1);
    }
  }
}

/* Make a padded square only for incomplete blocks. */
static const uint8_t *get_square(const uint8_t *plane, int width, int height,
                                 int x, int y, int n, uint8_t *buf, int *pitch) {
  int w = qw_min(width - x * n, n), h = qw_min(height - y * n, n);
  const uint8_t *base = plane + (size_t)y * n * width + x * n;
  if (w == n && h == n) {
    *pitch = width;
    return base;
  }
  for (int j = 0; j < n; ++j) {
    const uint8_t *src = base + qw_min(j, h - 1) * width;
    memcpy(buf + n * j, src, (size_t)w);
    if (n != w) memset(buf + n * j + w, src[w - 1], (size_t)(n - w));
  }
  *pitch = n;
  return buf;
}

/* If both neighbors and the entire source are the same color, DC has
 * zero error. Verify every sample before skipping the transforms. In
 * 4x4 mode we also require DC neighbors, for which DC has the shortest
 * code. Even the far right predictor then cannot win on a tie. */
static inline int solid_y(const uint8_t *src, int stride, const Border *up,
                          const Border *side, int small) {
  uint32_t first = src[0] * 0x01010101u;
  if (word4(src) != first || word4(up->sample) != first ||
      word4(side->sample) != first) return 0;
  if (small && (word4(up->mode) | word4(side->mode))) return 0;
  uint8x16_t color = vdupq_n_u8(src[0]);
  uint8x16_t different = vorrq_u8(veorq_u8(color, vld1q_u8(up->sample)),
                                 veorq_u8(color, vld1q_u8(side->sample)));
  for (int j = 0; j < 16; ++j)
    different = vorrq_u8(different, veorq_u8(color, vld1q_u8(src + j * stride)));
  return !vmaxvq_u8(different);
}

static inline int solid_uv(const uint8_t *u, const uint8_t *v, int stride,
                           const uint8_t *up, const uint8_t *side) {
  uint8x16_t color = vcombine_u8(vdup_n_u8(u[0]), vdup_n_u8(v[0]));
  uint8x16_t different = vorrq_u8(veorq_u8(color, vld1q_u8(up)),
                                 veorq_u8(color, vld1q_u8(side)));
  for (int j = 0; j < 8; ++j) {
    uint8x16_t row = vcombine_u8(vld1_u8(u + j * stride), vld1_u8(v + j * stride));
    different = vorrq_u8(different, veorq_u8(color, row));
  }
  return !vmaxvq_u8(different);
}

/* A transparent 16x16 square still contributes one row or column of
 * chroma to visible pixels next to it. Estimate a border color only when
 * there are non-zero pixels in the one-pixel ring around the square. */
typedef struct {
  unsigned u, v, weight;
} Rim;

static inline void add_rim(const Picture *pic, int x, int y, Rim *rim) {
  unsigned a = pic->alpha[y * pic->width + x];
  if (!a) return;
  int i = (y >> 1) * ((pic->width + 1) >> 1) + (x >> 1);
  rim->u += a * pic->u[i];
  rim->v += a * pic->v[i];
  rim->weight += a;
}

static int rim_color(const Picture *pic, int x, int y, int *u, int *v) {
  const int w = pic->width, h = pic->height;
  int a = 16 * x, b = 16 * y;
  int right = qw_min(w, a + 16), below = qw_min(h, b + 16);
  const uint8_t *map = pic->coverage + y * pic->cols + x;
  Rim rim = {0};
  /* Diagonal samples still contribute to the upsampled chroma at a
   * corner, even if none of the four adjacent blocks is visible. */
  for (int dy = -1; dy <= 1; dy += 2) {
    int py = dy < 0 ? b - 1 : below;
    if (py < 0 || py == h) continue;
    if (a && map[dy * pic->cols - 1]) add_rim(pic, a - 1, py, &rim);
    if (right < w && map[dy * pic->cols + 1]) add_rim(pic, right, py, &rim);
  }
  if (!rim.weight && (!x || !map[-1]) && (right == w || !map[1]) &&
      (!y || !map[-pic->cols]) && (below == h || !map[pic->cols])) return 0;
  for (int i = a; i < right; ++i) {
    if (b) add_rim(pic, i, b - 1, &rim);
    if (below < h) add_rim(pic, i, below, &rim);
  }
  for (int i = b; i < below; ++i) {
    if (a) add_rim(pic, a - 1, i, &rim);
    if (right < w) add_rim(pic, right, i, &rim);
  }
  if (!rim.weight) return 0;
  *u = (int)((rim.u + rim.weight / 2) / rim.weight);
  *v = (int)((rim.v + rim.weight / 2) / rim.weight);
  return 1;
}

static void clear_tile(const Picture *pic, int x, int y, Border *side,
                       const Border *up, Border *down, Levels *l, Prediction *m) {
  m->y = m->uv = m->seg = 0;
  l->nonempty = 0;
  memset(down->mode, 0, 4);
  memset(side->mode, 0, 4);
  int dc = mean_edges(vaddlvq_u8(vld1q_u8(up->sample)),
                      vaddlvq_u8(vld1q_u8(side->sample)), y, x, 16);
  memset(down->sample, dc, 16);
  memset(side->sample, dc, 16);
  int u, v;
  int touched = rim_color(pic, x, y, &u, &v);
  for (int i = 0; i < 2; ++i) {
    int pos = 16 + 8 * i;
    int a = vaddlv_u8(vld1_u8(up->sample + pos));
    int b = vaddlv_u8(vld1_u8(side->sample + pos));
    int value = mean_edges(a, b, y, x, 8);
    if (touched && abs((i ? v : u) - value) > 4) {
      uint8_t pred[64], src[64];
      memset(pred, value, 64);
      memset(src, i ? v : u, 64);
      encode_chroma(src, 8, pred, &pic->scale[0].uv, &pic->search[0].color, 0,
                    16 + 4 * i, down->sample + pos, side->sample + pos, l);
    } else {
      memset(down->sample + pos, value, 8);
      memset(side->sample + pos, value, 8);
    }
  }
}

#ifndef QW_BLOCK_KERNEL
#define QW_BLOCK_KERNEL code_block
static
#endif
void QW_BLOCK_KERNEL(const Picture *pic, int x, int y, Border *side,
                     const Border *up, Border *down, Levels *l, int plan) {
  int id = y * pic->cols + x;
  qw_choice pick = pic->choice && plan != 2 ? pic->choice[id] : (qw_choice){0};
  if (pic->coverage) {
    int a = pic->coverage[id];
    if (!a) {
      clear_tile(pic, x, y, side, up, down, l, pic->map + id);
      return;
    }
    if (!pic->choice && plan != 2 && a < 212) pick.seg = 1;
  }
  const Scales *f = &pic->scale[pick.seg];
  Prediction *m = pic->map + id;
  m->seg = pick.seg;
  const uint8_t *corner = up[-1].sample;
  int stride;
  uint8_t tile[256], pred[256];
  const uint8_t *src = get_square(pic->y, pic->width, pic->height, x, y, 16, tile, &stride);
  const Search *search = pic->search ? &pic->search[pick.seg] : NULL;
  const LumaTrim *trim = search ? &search->texture : NULL;
  int small = pick.small && !plan && !search;
  const int solid = x && y && solid_y(src, stride, up, side, small);
  if (solid) {
    m->y = small ? 4 : 0;
    if (small) memset(m->small, 0, sizeof(m->small));
    memset(side->mode, 0, 4);
    memset(down->mode, 0, 4);
    memcpy(down->sample, side->sample, 16);
    l->nonempty = 0;
  } else {
    m->y = 4;
    if (!pick.small || plan || search) {
      m->y = (uint8_t)choose_luma(src, stride, up->sample, side->sample,
                                  corner[15], x, y, pred, plan == 2,
                                  plan ? NULL : search, &trim);
    }
    if (m->y != 4) {
      memset(side->mode, m->y, 4);
      memset(down->mode, m->y, 4);
      big_luma(src, stride, pred, f, down->sample, side->sample, l, trim);
    } else {
      const uint32_t extra = x + 1 < pic->cols ? word4(up[1].sample) :
                             up->sample[15] * 0x01010101u;
      small_luma(src, stride, up, extra, corner[15], side, down, &f->y, m, l,
                 search, trim ? &trim->y : NULL, hidden_squares(pic, x, y),
                 search ? search->prices : pic->prices);
    }
  }
  m->uv = plan == 2 ? 0 : pick.uv;
  uint8_t u[64], v[64];
  int cw = (pic->width + 1) >> 1, ch = (pic->height + 1) >> 1;
  const uint8_t *us = get_square(pic->u, cw, ch, x, y, 8, u, &stride);
  const uint8_t *vs = get_square(pic->v, cw, ch, x, y, 8, v, &stride);
  if (solid && (pic->dense || !m->uv ||
                (corner[23] == *us && corner[31] == *vs)) &&
      solid_uv(us, vs, stride, up->sample + 16, side->sample + 16)) {
    if (pic->dense) m->uv = 0;
    memcpy(down->sample + 16, side->sample + 16, 16);
    return;
  }
  if (pic->dense && plan != 2) {
    m->uv = best_chroma(us, vs, stride, x, y, up->sample + 16,
                         side->sample + 16, corner + 16);
  }
  chroma_prediction(pred, m->uv, x, y, up->sample + 16, side->sample + 16, corner[23]);
  chroma_prediction(pred + 64, m->uv, x, y, up->sample + 24, side->sample + 24, corner[31]);
  int spread = pic->quality < 99 && !search;
  const Trim *color = search ? &search->color : NULL;
  encode_chroma(us, stride, pred, &f->uv, color, spread, 16,
                down->sample + 16, side->sample + 16, l);
  encode_chroma(vs, stride, pred + 64, &f->uv, color, spread, 20,
                down->sample + 24, side->sample + 24, l);
}
#endif
