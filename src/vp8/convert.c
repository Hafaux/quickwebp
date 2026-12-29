/* RGBA to limited-range BT.601 4:2:0. Chroma is averaged in a linear light
 * space (see convert_tables.h) and weighted by alpha. */
#include "convert.h"

#include <arm_neon.h>
#include <stdatomic.h>
#include <string.h>

#include "core/parallel.h"
#include "convert_tables.h"

enum {
  COLS = 16,   /* pixels per block, two rows high */
  SPAN = 512,  /* pixels whose chroma sums are kept before the second pass */
  SLICE = 32,  /* fewest rows a worker takes at a time */
  SLICES = 1024,
  SHARE = 1 << 16 /* fewest pixels worth another worker */
};

typedef struct {
  uint8x16x2_t coarse, offset, slope, phase;
  uint8x16x4_t ripple;
} Curve;

typedef uint16_t Sums[3][SPAN / 2];

static inline uint8x16x2_t load32(const uint8_t *p) {
  uint8x16x2_t r;
  r.val[0] = vld1q_u8(p);
  r.val[1] = vld1q_u8(p + 16);
  return r;
}

static inline uint8x16x4_t load64(const uint8_t *p) {
  uint8x16x4_t r;
  for (int i = 0; i < 4; i++) r.val[i] = vld1q_u8(p + 16 * i);
  return r;
}

static inline Curve load_curve(void) {
  Curve c;
  c.coarse = load32(qw_coarse);
  c.offset = load32(qw_offset);
  c.slope = load32(qw_slope);
  c.phase = load32(qw_phase);
  c.ripple = load64(qw_ripple);
  return c;
}

/* linear(x) == 16 * val[0] + val[1] + val[2] */
static inline __attribute__((always_inline)) uint8x16x3_t linear(const Curve *c, uint8x16_t x) {
  uint8x16_t k = vshrq_n_u8(x, 3);
  uint8x16_t line = vmlaq_u8(vqtbl2q_u8(c->offset, k), vqtbl2q_u8(c->slope, k), x);
  uint8x16_t at = vaddq_u8(x, vqtbl2q_u8(c->phase, k));
  uint8x16x3_t r;
  r.val[0] = vqtbl2q_u8(c->coarse, k);
  r.val[1] = line;
  r.val[2] = vqtbl4q_u8(c->ripple, at);
  return r;
}

/* (16839 r + 33059 g + 6420 b + 16.5 * 65536) >> 16. Splitting each factor into
 * its two bytes keeps everything in 16 bits without changing the floor. */
static inline __attribute__((always_inline)) uint8x16_t luma(uint8x16x4_t p) {
  const uint8x16_t r1 = vdupq_n_u8(65), g1 = vdupq_n_u8(129), b1 = vdupq_n_u8(25);
  const uint8x16_t r0 = vdupq_n_u8(199), g0 = vdupq_n_u8(35), b0 = vdupq_n_u8(20);
  const uint16x8_t bias = vdupq_n_u16(16 * 256 + 128);
  uint16x8_t lo = vmlal_u8(bias, vget_low_u8(p.val[0]), vget_low_u8(r1));
  uint16x8_t hi = vmlal_high_u8(bias, p.val[0], r1);
  lo = vmlal_u8(lo, vget_low_u8(p.val[1]), vget_low_u8(g1));
  hi = vmlal_high_u8(hi, p.val[1], g1);
  lo = vmlal_u8(lo, vget_low_u8(p.val[2]), vget_low_u8(b1));
  hi = vmlal_high_u8(hi, p.val[2], b1);
  uint16x8_t lf = vmull_u8(vget_low_u8(p.val[0]), vget_low_u8(r0));
  uint16x8_t hf = vmull_high_u8(p.val[0], r0);
  lf = vmlal_u8(lf, vget_low_u8(p.val[1]), vget_low_u8(g0));
  hf = vmlal_high_u8(hf, p.val[1], g0);
  lf = vmlal_u8(lf, vget_low_u8(p.val[2]), vget_low_u8(b0));
  hf = vmlal_high_u8(hf, p.val[2], b0);
  lo = vsraq_n_u16(lo, lf, 8);
  hi = vsraq_n_u16(hi, hf, 8);
  return vuzp2q_u8(vreinterpretq_u8_u16(lo), vreinterpretq_u8_u16(hi));
}

/* Adds the four byte products in each 32-bit lane. */
static inline uint32x4_t dot(uint32x4_t sum, uint8x16_t a, uint8x16_t b) {
#if defined(__ARM_FEATURE_DOTPROD)
  return vdotq_u32(sum, a, b);
#else
  uint32x4_t lo = vpaddlq_u16(vmull_u8(vget_low_u8(a), vget_low_u8(b)));
  uint32x4_t hi = vpaddlq_u16(vmull_high_u8(a, b));
  return vaddq_u32(sum, vpaddq_u32(lo, hi));
#endif
}

/* The sum of the linear values in each 2x2 cell. */
static inline __attribute__((always_inline)) uint16x8_t plain(const Curve *c, uint8x16_t x0,
                                                              uint8x16_t x1) {
  uint8x16x3_t g0 = linear(c, x0), g1 = linear(c, x1);
  uint16x8_t s = vshlq_n_u16(vpadalq_u8(vpaddlq_u8(g0.val[0]), g1.val[0]), 4);
  s = vpadalq_u8(vpadalq_u8(s, g0.val[1]), g1.val[1]);
  return vpadalq_u8(vpadalq_u8(s, g0.val[2]), g1.val[2]);
}

/* Puts the four samples of each 2x2 cell next to each other. */
static inline uint8x16x2_t cells(uint8x16_t x0, uint8x16_t x1) {
  uint16x8_t a = vreinterpretq_u16_u8(x0), b = vreinterpretq_u16_u8(x1);
  uint8x16x2_t r;
  r.val[0] = vreinterpretq_u8_u16(vzip1q_u16(a, b));
  r.val[1] = vreinterpretq_u8_u16(vzip2q_u16(a, b));
  return r;
}

/* As plain(), but each cell holds four times its alpha-weighted mean:
 * total * floor(2^19 / alpha) >> 17. Cells which are entirely opaque or
 * entirely clear use the plain sum, here as four weights of one. */
static inline __attribute__((always_inline)) void weighted(const Curve *c, const uint8x16x4_t p[2],
                                                           Sums sums, int at) {
  const uint8x16_t one = vdupq_n_u8(1);
  uint8x16x2_t alpha = cells(p[0].val[3], p[1].val[3]);
  uint32x4_t inverse[2];
  for (int i = 0; i < 2; i++) {
    uint32x4_t total = dot(vdupq_n_u32(0), alpha.val[i], one);
    uint32x4_t even = vcgeq_u32(vsubq_u32(total, vdupq_n_u32(1)), vdupq_n_u32(1019));
    alpha.val[i] = vbslq_u8(vreinterpretq_u8_u32(even), one, alpha.val[i]);
    total = vbslq_u32(even, vdupq_n_u32(4), total);
    /* Exact: the quotient is never within a rounding error below an integer. */
    inverse[i] = vcvtq_u32_f32(vdivq_f32(vdupq_n_f32(1 << 19), vcvtq_f32_u32(total)));
  }
  for (int k = 0; k < 3; k++) {
    uint8x16x2_t x = cells(p[0].val[k], p[1].val[k]);
    uint32x4_t s[2];
    for (int i = 0; i < 2; i++) {
      uint8x16x3_t g = linear(c, x.val[i]);
      s[i] = vshlq_n_u32(dot(vdupq_n_u32(0), alpha.val[i], g.val[0]), 4);
      s[i] = dot(dot(s[i], alpha.val[i], g.val[1]), alpha.val[i], g.val[2]);
      s[i] = vmulq_u32(s[i], inverse[i]);
    }
    uint16x8_t top = vuzp2q_u16(vreinterpretq_u16_u32(s[0]), vreinterpretq_u16_u32(s[1]));
    vst1q_u16(sums[k] + at, vshrq_n_u16(top, 1));
  }
}

/* Apply the optional alpha transform before both chroma weighting and mask
 * compression. There is no second RGBA image or write to the source. */
static inline uint8x16_t mapped_alpha(uint8x16_t x, const uint8_t *map) {
#if defined(__aarch64__)
  uint8x16_t v = vqtbl4q_u8(load64(map), x);
  for (int i = 64; i < 256; i += 64)
    v = vqtbx4q_u8(v, load64(map + i), vsubq_u8(x, vdupq_n_u8((uint8_t)i)));
  return v;
#else
  /* A 256-entry lookup is cheaper than emulating four 64-byte shuffles. */
  uint8_t samples[16];
  vst1q_u8(samples, x);
  for (int i = 0; i < 16; ++i) samples[i] = map[samples[i]];
  return vld1q_u8(samples);
#endif
}

#if defined(SIMDE_X86_AVX2_NATIVE)
/* Opaque images can gather linear-light values directly from a small L1
 * table. The packed RGBA layout also avoids the emulated four-way deinterleave
 * before luma computation. Keep the general weighted-alpha path unchanged. */
static inline __m256i channel8(__m256i p, unsigned shift) {
  return _mm256_and_si256(_mm256_srlv_epi32(p, _mm256_set1_epi32((int)shift)),
                          _mm256_set1_epi32(255));
}

static inline __m256i luma8(__m256i r, __m256i g, __m256i b) {
  __m256i y = _mm256_add_epi32(_mm256_mullo_epi32(r, _mm256_set1_epi32(16839)),
                               _mm256_mullo_epi32(g, _mm256_set1_epi32(33059)));
  y = _mm256_add_epi32(y, _mm256_mullo_epi32(b, _mm256_set1_epi32(6420)));
  return _mm256_srli_epi32(_mm256_add_epi32(y, _mm256_set1_epi32(1081344)), 16);
}

static inline __m128i pack16_y(__m256i a, __m256i b) {
  __m128i x = _mm_packus_epi32(_mm256_castsi256_si128(a), _mm256_extracti128_si256(a, 1));
  __m128i y = _mm_packus_epi32(_mm256_castsi256_si128(b), _mm256_extracti128_si256(b, 1));
  return _mm_packus_epi16(x, y);
}

static inline __m128i sum_cells_wide(__m256i a, __m256i b) {
  __m256i sums = _mm256_hadd_epi32(a, b);
  sums = _mm256_permute4x64_epi64(sums, _MM_SHUFFLE(3, 1, 2, 0));
  return _mm_packus_epi32(_mm256_castsi256_si128(sums), _mm256_extracti128_si256(sums, 1));
}

static inline int opaque_block_wide(const uint8_t *s0, const uint8_t *s1, uint8_t *y0,
                                    uint8_t *y1, uint8_t *a0, uint8_t *a1, int keep,
                                    Sums sums, int at) {
  __m256i p[2][2] = {{_mm256_loadu_si256((const __m256i *)s0),
                      _mm256_loadu_si256((const __m256i *)(s0 + 32))},
                     {_mm256_loadu_si256((const __m256i *)s1),
                      _mm256_loadu_si256((const __m256i *)(s1 + 32))}};
  __m256i both = _mm256_and_si256(_mm256_and_si256(p[0][0], p[0][1]),
                                  _mm256_and_si256(p[1][0], p[1][1]));
  if ((unsigned)_mm256_movemask_epi8(_mm256_cmpeq_epi32(
          _mm256_srli_epi32(both, 24), _mm256_set1_epi32(255))) != UINT32_MAX)
    return 0;
  __m256i linear_sum[2][3], y[2][2];
  for (int row = 0; row < 2; ++row) {
    for (int i = 0; i < 2; ++i) {
      __m256i r = channel8(p[row][i], 0), g = channel8(p[row][i], 8),
              b = channel8(p[row][i], 16);
      y[row][i] = luma8(r, g, b);
      __m256i channels[3] = {r, g, b};
      for (int k = 0; k < 3; ++k) {
        __m256i v = _mm256_i32gather_epi32(qw_linear_gather, channels[k], 4);
        linear_sum[i][k] = row ? _mm256_add_epi32(linear_sum[i][k], v) : v;
      }
    }
  }
  _mm_storeu_si128((__m128i *)y0, pack16_y(y[0][0], y[0][1]));
  _mm_storeu_si128((__m128i *)y1, pack16_y(y[1][0], y[1][1]));
  if (keep) {
    memset(a0, 255, 16);
    memset(a1, 255, 16);
  }
  for (int k = 0; k < 3; ++k)
    _mm_storeu_si128((__m128i *)(sums[k] + at),
                     sum_cells_wide(linear_sum[0][k], linear_sum[1][k]));
  return 1;
}
#endif

/* Converts one block. Returns whether any alpha was below 255; alpha is
 * written then, or when it was already needed. */
static inline __attribute__((always_inline)) int block(const Curve *c, const uint8_t *s0,
                                                       const uint8_t *s1, uint8_t *y0,
                                                       uint8_t *y1, uint8_t *a0, uint8_t *a1,
                                                       int keep, Sums sums, int at,
                                                       const uint8_t *map) {
#if defined(SIMDE_X86_AVX2_NATIVE)
  if (!map && opaque_block_wide(s0, s1, y0, y1, a0, a1, keep, sums, at)) return 0;
#endif
  uint8x16x4_t p[2] = {vld4q_u8(s0), vld4q_u8(s1)};
  if (__builtin_expect(map != NULL, 0)) {
    p[0].val[3] = mapped_alpha(p[0].val[3], map);
    p[1].val[3] = mapped_alpha(p[1].val[3], map);
  }
  vst1q_u8(y0, luma(p[0]));
  vst1q_u8(y1, luma(p[1]));
  int seen = vminvq_u8(vandq_u8(p[0].val[3], p[1].val[3])) != 255;
  if (__builtin_expect(seen | keep, 0)) {
    vst1q_u8(a0, p[0].val[3]);
    vst1q_u8(a1, p[1].val[3]);
    if (seen && vmaxvq_u8(vorrq_u8(p[0].val[3], p[1].val[3]))) {
      weighted(c, p, sums, at);
      return 1;
    }
  }
  for (int k = 0; k < 3; k++)
    vst1q_u16(sums[k] + at, plain(c, p[0].val[k], p[1].val[k]));
  return seen;
}

/* Two bits of fraction remain in the result. */
static inline __attribute__((always_inline)) int16x8x2_t gamma4(
    uint8x16x2_t knot, uint8x16x2_t rise,
                                                                const uint16_t *s) {
  const uint16x8_t low = vdupq_n_u16(511);
  uint16x8_t a = vld1q_u16(s), b = vld1q_u16(s + 8);
  uint8x16_t i = vshrq_n_u8(vuzp2q_u8(vreinterpretq_u8_u16(a), vreinterpretq_u8_u16(b)), 1);
  uint8x16_t base = vqtbl2q_u8(knot, i), step = vqtbl2q_u8(rise, i), zero = vdupq_n_u8(0);
  /* (fraction * rise + 64) >> 7, as a rounding high product */
  int16x8_t fa = vqrdmulhq_s16(vreinterpretq_s16_u16(vandq_u16(a, low)),
                               vreinterpretq_s16_u8(vzip1q_u8(zero, step)));
  int16x8_t fb = vqrdmulhq_s16(vreinterpretq_s16_u16(vandq_u16(b, low)),
                               vreinterpretq_s16_u8(vzip2q_u8(zero, step)));
  uint16x8_t ka = vshll_n_u8(vget_low_u8(base), 2), kb = vshll_high_n_u8(base, 2);
  int16x8x2_t r;
  r.val[0] = vaddq_s16(vreinterpretq_s16_u16(ka), fa);
  r.val[1] = vaddq_s16(vreinterpretq_s16_u16(kb), fb);
  return r;
}

/* (m * a + n * b + 128.5 * 2^18) >> 16 */
static inline __attribute__((always_inline)) uint16x8_t mix(int16x8_t a, int16_t m, int16x8_t b,
                                                            int16_t n) {
  const int32x4_t bias = vdupq_n_s32((128 << 18) + (1 << 17));
  int32x4_t lo = vmlal_n_s16(bias, vget_low_s16(a), m);
  int32x4_t hi = vmlal_high_n_s16(bias, a, m);
  lo = vmlal_n_s16(lo, vget_low_s16(b), n);
  hi = vmlal_high_n_s16(hi, b, n);
  return vuzp2q_u16(vreinterpretq_u16_s32(lo), vreinterpretq_u16_s32(hi));
}

/* U = -9719 r - 19081 g + 28800 b and V = 28800 r - 24116 g - 4684 b. Each row
 * of factors sums to zero, so two differences are enough. */
static void chroma(const Sums sums, int n, uint8_t *u, uint8_t *v) {
  const uint8x16x2_t knot = load32(qw_knot), rise = load32(qw_rise);
  for (int x = 0; x < n; x += 16) {
    int16x8x2_t r = gamma4(knot, rise, sums[0] + x), g = gamma4(knot, rise, sums[1] + x),
                b = gamma4(knot, rise, sums[2] + x);
    uint16x8_t cu[2], cv[2];
    for (int i = 0; i < 2; i++) {
      int16x8_t bg = vsubq_s16(b.val[i], g.val[i]), br = vsubq_s16(b.val[i], r.val[i]),
                rg = vsubq_s16(r.val[i], g.val[i]);
      cu[i] = mix(bg, 19081, br, 9719);
      cv[i] = mix(rg, 24116, br, -4684);
    }
    uint8x16_t pu = vshrn_high_n_u16(vshrn_n_u16(cu[0], 2), cu[1], 2);
    uint8x16_t pv = vshrn_high_n_u16(vshrn_n_u16(cv[0], 2), cv[1], 2);
    if (x + 16 <= n) {
      vst1q_u8(u + x, pu);
      vst1q_u8(v + x, pv);
    } else {
      uint8_t t[32];
      vst1q_u8(t, pu);
      vst1q_u8(t + 16, pv);
      memcpy(u + x, t, n - x);
      memcpy(v + x, t + 16, n - x);
    }
  }
}

typedef struct {
  const uint8_t *rgba;
  size_t stride;
  int width, height;
  uint8_t *y, *u, *v, *a;
  const uint8_t *map;
} Image;

/* Two rows of pixels, or the last one taken twice. Alpha is written from the
 * first block which needs it, with everything before it in these rows. */
static int rows(const Image *m, const Curve *c, int row, int keep) {
  const size_t w = m->width, down = row + 1 < m->height;
  const uint8_t *s0 = m->rgba + row * m->stride, *s1 = s0 + down * m->stride;
  uint8_t *y0 = m->y + row * w, *y1 = y0 + down * w;
  uint8_t *a0 = m->a + row * w, *a1 = a0 + down * w;
  uint8_t *u = m->u + row / 2 * ((w + 1) / 2), *v = m->v + row / 2 * ((w + 1) / 2);
  Sums sums;
  for (size_t at = 0; at < w; at += SPAN) {
    size_t n = w - at < SPAN ? w - at : SPAN, x = 0;
    for (; x + COLS <= n; x += COLS) {
      size_t i = at + x;
      if (block(c, s0 + 4 * i, s1 + 4 * i, y0 + i, y1 + i, a0 + i, a1 + i, keep, sums,
                x / 2, m->map) &&
          !keep) {
        memset(a0, 255, i);
        memset(a1, 255, i);
        keep = 1;
      }
    }
    if (x < n) {
      size_t i = at + x, left = n - x;
      uint32_t p[2][COLS];
      uint8_t t[4][COLS];
      memcpy(p[0], s0 + 4 * i, 4 * left);
      memcpy(p[1], s1 + 4 * i, 4 * left);
      for (size_t k = left; k < COLS; k++) p[0][k] = p[0][left - 1], p[1][k] = p[1][left - 1];
      if (block(c, (uint8_t *)p[0], (uint8_t *)p[1], t[0], t[1], t[2], t[3], keep, sums, x / 2,
                m->map) &&
          !keep) {
        memset(a0, 255, i);
        memset(a1, 255, i);
        keep = 1;
      }
      memcpy(y0 + i, t[0], left);
      memcpy(y1 + i, t[1], left);
      if (keep) {
        memcpy(a0 + i, t[2], left);
        memcpy(a1 + i, t[3], left);
      }
    }
    /* The second pass takes two blocks at once. */
    const size_t filled = (n + COLS - 1) / COLS * (COLS / 2);
    if (filled % COLS)
      for (int k = 0; k < 3; k++) memset(sums[k] + filled, 0, COLS / 2 * sizeof(sums[k][0]));
    chroma(sums, (int)(n + 1) / 2, u + at / 2, v + at / 2);
  }
  return keep;
}

typedef struct {
  const Image *image;
  int size, slices;
  uint8_t *written;
  atomic_int next, seen;
} ImportJob;

static void import_job(void *ctx, size_t worker) {
  (void)worker;
  ImportJob *j = (ImportJob *)ctx;
  const Image *image = j->image;
  const int size = j->size, slices = j->slices;
  const int width = image->width, height = image->height;
  uint8_t *a = image->a;
  const Curve curve = load_curve();
  for (int s; (s = atomic_fetch_add_explicit(&j->next, 1, memory_order_relaxed)) < slices;) {
    const int top = s * size, end = qw_min(height, top + size);
    int keep = atomic_load_explicit(&j->seen, memory_order_relaxed);
    for (int row = top; row < end; row += 2) {
      int now = rows(image, &curve, row, keep);
      if (now && !keep) {
        memset(a + (size_t)top * width, 255, (size_t)(row - top) * width);
        atomic_store_explicit(&j->seen, 1, memory_order_relaxed);
      }
      keep = now;
    }
    j->written[s] = (uint8_t)keep;
  }
}

int qw_import_mapped(const uint8_t *rgba, size_t stride, int width, int height,
                     int workers, uint8_t *y, uint8_t *u, uint8_t *v, uint8_t *a,
                     const uint8_t *map) {
  if (width <= 0 || height <= 0) return 0;
  const Image m = {rgba, stride, width, height, y, u, v, a, map};
  const size_t useful = (size_t)width * height / SHARE + 1;
  /* Slices are an even number of rows, and few enough to keep a flag each. */
  const int size = qw_max(SLICE, 2 * ((height - 1) / (2 * SLICES) + 1));
  const int slices = (height - 1) / size + 1;
#ifdef QUICKWEBP_NO_THREADS
  (void)useful;
  workers = 1;
#else
  workers = qw_max(1, qw_min(workers, slices));
  if ((size_t)workers > useful) workers = (int)useful;
#endif

  /* Alpha is left alone while everything is opaque. The first slice to see
   * transparency fills the rows it skipped, and slices which finished without
   * writing any are filled at the end. */
  uint8_t flags[SLICES] = {0};
  ImportJob job;
  job.image = &m;
  job.size = size;
  job.slices = slices;
  job.written = flags;
  atomic_init(&job.next, 0);
  atomic_init(&job.seen, 0);
  qw_parallel(workers, &job, import_job);
  if (!atomic_load_explicit(&job.seen, memory_order_relaxed)) return 0;
  for (int s = 0; s < slices; s++) {
    const int top = s * size, end = qw_min(height, top + size);
    if (!flags[s]) memset(a + (size_t)top * width, 255, (size_t)(end - top) * width);
  }
  return 1;
}

int qw_import(const uint8_t *rgba, size_t stride, int width, int height,
              int workers, uint8_t *y, uint8_t *u, uint8_t *v, uint8_t *a) {
  return qw_import_mapped(rgba, stride, width, height, workers, y, u, v, a, NULL);
}
