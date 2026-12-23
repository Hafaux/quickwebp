/* Original C11 + NEON/SIMDe ALPH chunk filtering and unfiltering per RFC 9649
 * Section 2.7.1.2 (None, Horizontal, Vertical, Gradient). */
#ifndef QUICKWEBP_OPACITY_FILTER_H
#define QUICKWEBP_OPACITY_FILTER_H

#include <arm_neon.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "core/parallel.h"
#ifndef QUICKWEBP_NO_DECODE
#include "vp8/gradient.h"
#endif

enum {
  QW_OPACITY_FILTER_NONE = 0,
  QW_OPACITY_FILTER_HORIZONTAL = 1,
  QW_OPACITY_FILTER_VERTICAL = 2,
  QW_OPACITY_FILTER_GRADIENT = 3
};

static inline int qw_opacity_jobs(int workers, size_t total, size_t unit,
                                  int cap) {
#ifdef QUICKWEBP_NO_THREADS
  (void)workers;
  (void)total;
  (void)unit;
  (void)cap;
  return 1;
#else
  if (workers <= 1 || cap <= 1 || total < unit * 2u) return 1;
  size_t want = total / unit;
  int jobs = want > (size_t)workers ? workers : (int)want;
  if (jobs > cap) jobs = cap;
  return jobs < 1 ? 1 : jobs;
#endif
}

typedef struct {
  const uint8_t *src;
  uint8_t *dst;
  int w, h, jobs;
} qw_opacity_filter_ctx;

/* Encode one row using horizontal differences: dst[0] = src[0] - pred0,
 * dst[x] = src[x] - src[x - 1]. Caller guarantees src != dst and w > 0. */
static inline void qw_opacity_h_filter_row(const uint8_t *src, uint8_t *dst,
                                           int w, uint8_t pred0) {
  dst[0] = (uint8_t)(src[0] - pred0);
  int x = 1;
  for (; x + 64 <= w; x += 64) {
    vst1q_u8(dst + x + 0,
             vsubq_u8(vld1q_u8(src + x + 0), vld1q_u8(src + x - 1)));
    vst1q_u8(dst + x + 16,
             vsubq_u8(vld1q_u8(src + x + 16), vld1q_u8(src + x + 15)));
    vst1q_u8(dst + x + 32,
             vsubq_u8(vld1q_u8(src + x + 32), vld1q_u8(src + x + 31)));
    vst1q_u8(dst + x + 48,
             vsubq_u8(vld1q_u8(src + x + 48), vld1q_u8(src + x + 47)));
  }
  for (; x + 16 <= w; x += 16)
    vst1q_u8(dst + x, vsubq_u8(vld1q_u8(src + x), vld1q_u8(src + x - 1)));
  for (; x < w; ++x) dst[x] = (uint8_t)(src[x] - src[x - 1]);
}

/* ---- Encode filters (src != dst, src read-only) ---- */

static inline void qw_opacity_filter_h_job(void *ctx, size_t t) {
  const qw_opacity_filter_ctx *c = (const qw_opacity_filter_ctx *)ctx;
  const int w = c->w, h = c->h, jobs = c->jobs;
  const int y0 = (int)((size_t)h * t / (size_t)jobs);
  const int y1 = (int)((size_t)h * (t + 1u) / (size_t)jobs);
  for (int y = y0; y < y1; ++y) {
    const uint8_t *row = c->src + (size_t)y * (size_t)w;
    const uint8_t pred0 = y ? row[-w] : 0;
    qw_opacity_h_filter_row(row, c->dst + (size_t)y * (size_t)w, w, pred0);
  }
}

static inline void qw_opacity_filter_horizontal(const uint8_t *src,
                                                uint8_t *dst, int w, int h,
                                                int workers) {
  const size_t total = (size_t)w * (size_t)h;
  const int jobs = qw_opacity_jobs(workers, total, 262144u, h);
  qw_opacity_filter_ctx ctx = {src, dst, w, h, jobs};
  qw_parallel(jobs, &ctx, qw_opacity_filter_h_job);
}

static inline void qw_opacity_filter_v_job(void *ctx, size_t t) {
  const qw_opacity_filter_ctx *c = (const qw_opacity_filter_ctx *)ctx;
  const uint8_t *src = c->src;
  uint8_t *dst = c->dst;
  const int w = c->w, jobs = c->jobs;
  const size_t rem = (size_t)w * (size_t)(c->h - 1);
  const size_t begin =
      (t == 0) ? (size_t)w
               : (((size_t)w + (rem * t) / (size_t)jobs) & ~(size_t)63u);
  const size_t end =
      (t + 1u == (size_t)jobs)
          ? (size_t)w + rem
          : (((size_t)w + (rem * (t + 1u)) / (size_t)jobs) & ~(size_t)63u);
  size_t i = begin;
  for (; i + 64 <= end; i += 64) {
    vst1q_u8(dst + i + 0,
             vsubq_u8(vld1q_u8(src + i + 0), vld1q_u8(src + i + 0 - w)));
    vst1q_u8(dst + i + 16,
             vsubq_u8(vld1q_u8(src + i + 16), vld1q_u8(src + i + 16 - w)));
    vst1q_u8(dst + i + 32,
             vsubq_u8(vld1q_u8(src + i + 32), vld1q_u8(src + i + 32 - w)));
    vst1q_u8(dst + i + 48,
             vsubq_u8(vld1q_u8(src + i + 48), vld1q_u8(src + i + 48 - w)));
  }
  for (; i + 16 <= end; i += 16)
    vst1q_u8(dst + i, vsubq_u8(vld1q_u8(src + i), vld1q_u8(src + i - w)));
  for (; i < end; ++i) dst[i] = (uint8_t)(src[i] - src[i - w]);
}

static inline void qw_opacity_filter_vertical(const uint8_t *src, uint8_t *dst,
                                              int w, int h, int workers) {
  qw_opacity_h_filter_row(src, dst, w, 0);
  if (h <= 1) return;
  const size_t rem = (size_t)w * (size_t)(h - 1);
  const int jobs = qw_opacity_jobs(workers, rem, 1048576u, 16);
  qw_opacity_filter_ctx ctx = {src, dst, w, h, jobs};
  qw_parallel(jobs, &ctx, qw_opacity_filter_v_job);
}

static inline void qw_opacity_filter_g_job(void *ctx, size_t t) {
  const qw_opacity_filter_ctx *c = (const qw_opacity_filter_ctx *)ctx;
  const uint8_t *src = c->src;
  uint8_t *dst = c->dst;
  const int w = c->w, h = c->h, jobs = c->jobs;
  const int y0 = 1 + (int)((size_t)(h - 1) * t / (size_t)jobs);
  const int y1 = 1 + (int)((size_t)(h - 1) * (t + 1u) / (size_t)jobs);
  for (int y = y0; y < y1; ++y) {
    const uint8_t *row = src + (size_t)y * (size_t)w;
    const uint8_t *prev = row - w;
    uint8_t *out = dst + (size_t)y * (size_t)w;
    out[0] = (uint8_t)(row[0] - prev[0]);
    int x = 1;
    for (; x + 16 <= w; x += 16) {
      const uint8x16_t cur = vld1q_u8(row + x);
      const uint8x16_t left = vld1q_u8(row + x - 1);
      const uint8x16_t up = vld1q_u8(prev + x);
      const uint8x16_t corner = vld1q_u8(prev + x - 1);
      /* left - corner is in [-255, 255]; + up is in [-255, 510], exact in
       * int16_t before signed-to-unsigned saturation to [0, 255]. */
      const uint16x8_t lo = vaddw_u8(
          vsubl_u8(vget_low_u8(left), vget_low_u8(corner)), vget_low_u8(up));
      const uint16x8_t hi =
          vaddw_u8(vsubl_u8(vget_high_u8(left), vget_high_u8(corner)),
                   vget_high_u8(up));
      const uint8x16_t pred =
          vcombine_u8(vqmovun_s16(vreinterpretq_s16_u16(lo)),
                      vqmovun_s16(vreinterpretq_s16_u16(hi)));
      vst1q_u8(out + x, vsubq_u8(cur, pred));
    }
    for (; x < w; ++x) {
      int p = (int)row[x - 1] + (int)prev[x] - (int)prev[x - 1];
      if (p < 0)
        p = 0;
      else if (p > 255)
        p = 255;
      out[x] = (uint8_t)(row[x] - p);
    }
  }
}

static inline void qw_opacity_filter_gradient(const uint8_t *src, uint8_t *dst,
                                              int w, int h, int workers) {
  qw_opacity_h_filter_row(src, dst, w, 0);
  if (h <= 1) return;
  const size_t rem = (size_t)w * (size_t)(h - 1);
  const int jobs = qw_opacity_jobs(workers, rem, 262144u, h - 1);
  qw_opacity_filter_ctx ctx = {src, dst, w, h, jobs};
  qw_parallel(jobs, &ctx, qw_opacity_filter_g_job);
}

static inline void qw_opacity_filter(int filter, const uint8_t *src,
                                     uint8_t *dst, int w, int h, int workers) {
  switch (filter) {
    case QW_OPACITY_FILTER_NONE:
      if (dst != src) memcpy(dst, src, (size_t)w * (size_t)h);
      break;
    case QW_OPACITY_FILTER_HORIZONTAL:
      qw_opacity_filter_horizontal(src, dst, w, h, workers);
      break;
    case QW_OPACITY_FILTER_VERTICAL:
      qw_opacity_filter_vertical(src, dst, w, h, workers);
      break;
    case QW_OPACITY_FILTER_GRADIENT:
      qw_opacity_filter_gradient(src, dst, w, h, workers);
      break;
    default:
      break;
  }
}

#ifndef QUICKWEBP_NO_DECODE
/* ---- Decode filters (safe both in-place src == dst and separate) ---- */

/* Decode one row using horizontal prefix sum. dst[0] must already hold the
 * reconstructed pixel (0, y). Safe both in-place (src == dst) and separate. */
static inline void qw_opacity_h_unfilter_row(const uint8_t *src, uint8_t *dst,
                                             int w) {
  const uint8x16_t zero = vdupq_n_u8(0);
  uint8x16_t carry = vdupq_n_u8(dst[0]);
  int x = 1;
  for (; x + 32 <= w; x += 32) {
    uint8x16_t v0 = vld1q_u8(src + x);
    uint8x16_t v1 = vld1q_u8(src + x + 16);
    v0 = vaddq_u8(v0, vextq_u8(zero, v0, 15));
    v1 = vaddq_u8(v1, vextq_u8(zero, v1, 15));
    v0 = vaddq_u8(v0, vextq_u8(zero, v0, 14));
    v1 = vaddq_u8(v1, vextq_u8(zero, v1, 14));
    v0 = vaddq_u8(v0, vextq_u8(zero, v0, 12));
    v1 = vaddq_u8(v1, vextq_u8(zero, v1, 12));
    v0 = vaddq_u8(v0, vextq_u8(zero, v0, 8));
    v1 = vaddq_u8(v1, vextq_u8(zero, v1, 8));
    v0 = vaddq_u8(v0, carry);
    carry = vdupq_laneq_u8(v0, 15);
    v1 = vaddq_u8(v1, carry);
    carry = vdupq_laneq_u8(v1, 15);
    vst1q_u8(dst + x, v0);
    vst1q_u8(dst + x + 16, v1);
  }
  for (; x + 16 <= w; x += 16) {
    uint8x16_t v = vld1q_u8(src + x);
    v = vaddq_u8(v, vextq_u8(zero, v, 15));
    v = vaddq_u8(v, vextq_u8(zero, v, 14));
    v = vaddq_u8(v, vextq_u8(zero, v, 12));
    v = vaddq_u8(v, vextq_u8(zero, v, 8));
    v = vaddq_u8(v, carry);
    carry = vdupq_laneq_u8(v, 15);
    vst1q_u8(dst + x, v);
  }
  uint8_t prev = dst[x - 1];
  for (; x < w; ++x) {
    prev = (uint8_t)(prev + src[x]);
    dst[x] = prev;
  }
}

static inline void qw_opacity_unfilter_h_job(void *ctx, size_t t) {
  const qw_opacity_filter_ctx *c = (const qw_opacity_filter_ctx *)ctx;
  const int w = c->w, h = c->h, jobs = c->jobs;
  const int y0 = (int)((size_t)h * t / (size_t)jobs);
  const int y1 = (int)((size_t)h * (t + 1u) / (size_t)jobs);
  for (int y = y0; y < y1; ++y)
    qw_opacity_h_unfilter_row(c->src + (size_t)y * (size_t)w,
                              c->dst + (size_t)y * (size_t)w, w);
}

static inline void qw_opacity_unfilter_horizontal(const uint8_t *src,
                                                  uint8_t *dst, int w, int h,
                                                  int workers) {
  uint8_t col0 = src[0];
  dst[0] = col0;
  for (int y = 1; y < h; ++y) {
    col0 = (uint8_t)(col0 + src[(size_t)y * (size_t)w]);
    dst[(size_t)y * (size_t)w] = col0;
  }
  if (w <= 1) return;
  const size_t total = (size_t)w * (size_t)h;
  const int jobs = qw_opacity_jobs(workers, total, 262144u, h);
  qw_opacity_filter_ctx ctx = {src, dst, w, h, jobs};
  qw_parallel(jobs, &ctx, qw_opacity_unfilter_h_job);
}

static inline void qw_opacity_v_unfilter_strip(const uint8_t *src, uint8_t *dst,
                                               int w, int h, int x0, int x1) {
  const int span = x1 - x0;
  for (int y = 1; y < h; ++y) {
    const uint8_t *in = src + (size_t)y * (size_t)w + x0;
    const uint8_t *prev = dst + (size_t)(y - 1) * (size_t)w + x0;
    uint8_t *cur = dst + (size_t)y * (size_t)w + x0;
    int x = 0;
    for (; x + 64 <= span; x += 64) {
      vst1q_u8(cur + x + 0,
               vaddq_u8(vld1q_u8(prev + x + 0), vld1q_u8(in + x + 0)));
      vst1q_u8(cur + x + 16,
               vaddq_u8(vld1q_u8(prev + x + 16), vld1q_u8(in + x + 16)));
      vst1q_u8(cur + x + 32,
               vaddq_u8(vld1q_u8(prev + x + 32), vld1q_u8(in + x + 32)));
      vst1q_u8(cur + x + 48,
               vaddq_u8(vld1q_u8(prev + x + 48), vld1q_u8(in + x + 48)));
    }
    for (; x + 16 <= span; x += 16)
      vst1q_u8(cur + x, vaddq_u8(vld1q_u8(prev + x), vld1q_u8(in + x)));
    for (; x < span; ++x) cur[x] = (uint8_t)(prev[x] + in[x]);
  }
}

static inline void qw_opacity_unfilter_v_job(void *ctx, size_t t) {
  const qw_opacity_filter_ctx *c = (const qw_opacity_filter_ctx *)ctx;
  const int w = c->w, h = c->h, jobs = c->jobs;
  const int x0 = (t == 0) ? 0 : (((int)((size_t)w * t / (size_t)jobs)) & ~63);
  const int x1 = (t + 1u == (size_t)jobs)
                     ? w
                     : (((int)((size_t)w * (t + 1u) / (size_t)jobs)) & ~63);
  if (x0 < x1) qw_opacity_v_unfilter_strip(c->src, c->dst, w, h, x0, x1);
}

static inline void qw_opacity_unfilter_vertical(const uint8_t *src,
                                                uint8_t *dst, int w, int h,
                                                int workers) {
  dst[0] = src[0];
  if (w > 1) qw_opacity_h_unfilter_row(src, dst, w);
  if (h <= 1) return;
  const size_t total = (size_t)w * (size_t)h;
  const int max_strips = w / 64;
  const int jobs =
      (w >= 256) ? qw_opacity_jobs(workers, total, 2097152u, max_strips) : 1;
  if (jobs <= 1) {
    qw_opacity_v_unfilter_strip(src, dst, w, h, 0, w);
    return;
  }
  qw_opacity_filter_ctx ctx = {src, dst, w, h, jobs};
  qw_parallel(jobs, &ctx, qw_opacity_unfilter_v_job);
}

/* Reconstruct an 8-row stripe over columns [x0, x1) using the diagonal NEON
 * wavefront from src/vp8/gradient.h. Caller guarantees x1 - x0 >= 32 and rows
 * above y0 plus columns left of x0 are already reconstructed in dst. */
static inline void qw_opacity_gradient_stripe_range(const uint8_t *src,
                                                    uint8_t *dst, int w, int x0,
                                                    int x1) {
  uint8_t l[8], c[8];
  for (int i = 0; i < 8; ++i) {
    gradient_edge(src + (size_t)i * (size_t)w, dst + (size_t)i * (size_t)w, w,
                  x0, x0 + 8 - i);
    l[i] = dst[(size_t)i * (size_t)w + x0 + 7 - i];
    c[i] = dst[((ptrdiff_t)i - 1) * (ptrdiff_t)w + x0 + 7 - i];
  }
  uint8x8_t left = vld1_u8(l), corner = vld1_u8(c);
  const size_t step = (size_t)(w - 1);
  int x;
  for (x = x0 + 8; x + 8 <= x1; x += 8) {
    uint8x8_t a[8];
    uint8x8_t nz = veor_u8(left, corner);
#if defined(__clang__)
#pragma clang loop unroll(full)
#elif defined(__GNUC__) && __GNUC__ >= 8
#pragma GCC unroll 8
#endif
    for (int i = 0; i < 8; ++i) {
      a[i] = vld1_u8(src + x + (size_t)i * step);
      nz = vorr_u8(nz, a[i]);
    }
    uint8x8_t up = vld1_u8(dst + x - w);
    if (!vget_lane_u64(vreinterpret_u64_u8(nz), 0)) {
      uint8x8_t edge = vrev64_u8(left);
      a[0] = up;
      a[1] = vext_u8(edge, up, 7);
      a[2] = vext_u8(edge, up, 6);
      a[3] = vext_u8(edge, up, 5);
      a[4] = vext_u8(edge, up, 4);
      a[5] = vext_u8(edge, up, 3);
      a[6] = vext_u8(edge, up, 2);
      a[7] = vext_u8(edge, up, 1);
      left = corner = vrev64_u8(up);
    } else {
      transpose_mask(a);
#if defined(__clang__)
#pragma clang loop unroll(full)
#elif defined(__GNUC__) && __GNUC__ >= 8
#pragma GCC unroll 8
#endif
      for (int i = 0; i < 8; ++i) {
        up = vext_u8(up, up, 1);
        uint8x8_t top = vext_u8(up, left, 7);
        uint16x8_t sum = vaddw_u8(vsubl_u8(left, corner), top);
        uint8x8_t pred = vqmovun_s16(vreinterpretq_s16_u16(sum));
        left = a[i] = vadd_u8(pred, a[i]);
        corner = top;
      }
      transpose_mask(a);
    }
#if defined(__clang__)
#pragma clang loop unroll(full)
#elif defined(__GNUC__) && __GNUC__ >= 8
#pragma GCC unroll 8
#endif
    for (int i = 0; i < 8; ++i) vst1_u8(dst + x + (size_t)i * step, a[i]);
  }
  for (int i = 0; i < 8; ++i)
    gradient_edge(src + (size_t)i * (size_t)w, dst + (size_t)i * (size_t)w, w,
                  x - i, x1);
}

static inline void qw_opacity_gradient_tile(const uint8_t *src, uint8_t *dst,
                                            int w, int x0, int x1, int y0,
                                            int y1) {
  int y = y0;
  if (x1 - x0 >= 32) {
    for (; y + 8 <= y1; y += 8)
      qw_opacity_gradient_stripe_range(src + (size_t)y * (size_t)w,
                                       dst + (size_t)y * (size_t)w, w, x0, x1);
  }
  for (; y < y1; ++y) {
    const uint8_t *in = src + (size_t)y * (size_t)w;
    uint8_t *row = dst + (size_t)y * (size_t)w;
    const uint8_t *prev = row - w;
    int x = x0;
    for (; x + 8 <= x1; x += 8) {
      uint64_t residual;
      memcpy(&residual, in + x, 8);
      if (!residual && (!x || row[x - 1] == prev[x - 1]))
        memcpy(row + x, prev + x, 8);
      else
        gradient_edge(in, row, w, x, x + 8);
    }
    gradient_edge(in, row, w, x, x1);
  }
}

typedef struct {
  const uint8_t *src;
  uint8_t *dst;
  int w, h, nx, ny;
  int wave, tx_min, count, jobs;
} qw_opacity_wave_ctx;

static inline void qw_opacity_unfilter_g_job(void *ctx, size_t t) {
  const qw_opacity_wave_ctx *c = (const qw_opacity_wave_ctx *)ctx;
  for (int k = (int)t; k < c->count; k += c->jobs) {
    const int tx = c->tx_min + k;
    const int ty = c->wave - tx;
    const int x0 = (int)((size_t)c->w * (size_t)tx / (size_t)c->nx);
    const int x1 = (int)((size_t)c->w * (size_t)(tx + 1) / (size_t)c->nx);
    const int y0 = 1 + (int)((size_t)(c->h - 1) * (size_t)ty / (size_t)c->ny);
    const int y1 =
        1 + (int)((size_t)(c->h - 1) * (size_t)(ty + 1) / (size_t)c->ny);
    qw_opacity_gradient_tile(c->src, c->dst, c->w, x0, x1, y0, y1);
  }
}

static inline void qw_opacity_unfilter_gradient(const uint8_t *src,
                                                uint8_t *dst, int w, int h,
                                                int workers) {
  dst[0] = src[0];
  if (w > 1) qw_opacity_h_unfilter_row(src, dst, w);
  if (h <= 1) return;
#ifdef QUICKWEBP_NO_THREADS
  (void)workers;
  qw_gradient_rows(src, dst, w, h);
  return;
#else
  if (workers <= 1 || w < 512 || h < 512 ||
      (size_t)w * (size_t)h < 524288u) {
    qw_gradient_rows(src, dst, w, h);
    return;
  }
  const int grid = qw_min(workers, 8);
  const int nx = qw_min(grid, w / 256);
  const int ny = qw_min(grid, (h - 1) / 128);
  if (nx < 2 || ny < 2) {
    qw_gradient_rows(src, dst, w, h);
    return;
  }
  /* Anti-diagonal tile wavefront: all tiles with tx + ty == wave are mutually
   * independent and depend only on waves < wave. Zero spin-waits or atomics. */
  qw_opacity_wave_ctx ctx = {src, dst, w, h, nx, ny, 0, 0, 0, 0};
  for (int wave = 0; wave < nx + ny - 1; ++wave) {
    const int tx_min = wave >= ny ? wave - (ny - 1) : 0;
    const int tx_max = wave < nx ? wave : nx - 1;
    const int count = tx_max - tx_min + 1;
    const int jobs = qw_min(workers, count);
    ctx.wave = wave;
    ctx.tx_min = tx_min;
    ctx.count = count;
    ctx.jobs = jobs;
    qw_parallel(jobs, &ctx, qw_opacity_unfilter_g_job);
  }
#endif
}

static inline void qw_opacity_unfilter(int filter, const uint8_t *src,
                                       uint8_t *dst, int w, int h,
                                       int workers) {
  switch (filter) {
    case QW_OPACITY_FILTER_NONE:
      if (dst != src) memmove(dst, src, (size_t)w * (size_t)h);
      break;
    case QW_OPACITY_FILTER_HORIZONTAL:
      qw_opacity_unfilter_horizontal(src, dst, w, h, workers);
      break;
    case QW_OPACITY_FILTER_VERTICAL:
      qw_opacity_unfilter_vertical(src, dst, w, h, workers);
      break;
    case QW_OPACITY_FILTER_GRADIENT:
      qw_opacity_unfilter_gradient(src, dst, w, h, workers);
      break;
    default:
      break;
  }
}
#endif /* QUICKWEBP_NO_DECODE */

#endif /* QUICKWEBP_OPACITY_FILTER_H */
