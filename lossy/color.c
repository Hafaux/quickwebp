/* Includes libwebp picture_csp_enc.c, Copyright 2014 Google Inc.
 * All Rights Reserved. See third_party/libwebp/COPYING and PATENTS. */
/* RGBA8 to 4:2:0 using the exact gamma, alpha weights and rounding of
 * libwebp's standard WebPPictureImportRGBA. Reuse its private constants
 * from the pinned source. See third_party/libwebp for copyright and grant. */
#include "src/enc/picture_csp_enc.c"
#include "lossy/parallel.h"
#include <arm_neon.h>

static uint16_t inverse_gamma[4 * 4095 + 1];
static uint8_t loGamma[256], baseGamma[32], incGamma[32];

static void InitInverseGamma(void);
WEBP_DSP_INIT_FUNC(InitInverseGamma) {
  InitGammaTables();
  // For the pinned transfer curve L(x) - 15*x lies in [0,441].
  // Its ninth bit is exactly (x >= 24). Keep the low byte in a SIMD
  // table and recover the ninth with a compare.
  for (int i = 0; i < 256; i++)
    loGamma[i] = GammaToLinear(i) - 15 * i - (i >= 24 ? 256 : 0);
  for (int i = 0; i < 32; i++) {
    baseGamma[i] = kLinearToGammaTab[i];
    incGamma[i] = kLinearToGammaTab[i + 1] - kLinearToGammaTab[i];
  }
  for (int v = 0; v <= 4 * 4095; ++v) inverse_gamma[v] = LinearToGamma(v, 0);
}

static inline unsigned avg(const uint8_t* a, const uint8_t* b, int i) {
  return inverse_gamma[GammaToLinear(a[0]) + GammaToLinear(b[0]) +
                       GammaToLinear(a[i]) + GammaToLinear(b[i])];
}

static inline unsigned avg_weighted(const uint8_t* a, const uint8_t* b, int i,
                                    const uint8_t* p, const uint8_t* q,
                                    unsigned inv) {
  unsigned sum = GammaToLinear(a[0]) * p[0] + GammaToLinear(b[0]) * q[0] +
                 GammaToLinear(a[i]) * p[i] + GammaToLinear(b[i]) * q[i];
  return inverse_gamma[(sum * inv) >> (kAlphaFix - 2)];
}

static inline void chroma(const uint8_t* a, const uint8_t* b, int i, int alpha,
                          uint8_t* u, uint8_t* v) {
  unsigned total = alpha ? a[3] + a[i + 3] + b[3] + b[i + 3] : 0;
  int r, g, blue;
  if (!total || total == 1020) {
    r = avg(a, b, i);
    g = avg(a + 1, b + 1, i);
    blue = avg(a + 2, b + 2, i);
  } else {
    unsigned inv = kInvAlpha[total];
    r = avg_weighted(a, b, i, a + 3, b + 3, inv);
    g = avg_weighted(a + 1, b + 1, i, a + 3, b + 3, inv);
    blue = avg_weighted(a + 2, b + 2, i, a + 3, b + 3, inv);
  }
  *u = VP8RGBToU(r, g, blue, YUV_HALF << 2);
  *v = VP8RGBToV(r, g, blue, YUV_HALF << 2);
}

static inline uint8x16_t low_lookup(uint8x16_t x) {
  const uint8x16_t offset = vdupq_n_u8(64);
  uint8x16_t a = vqtbl4q_u8(vld1q_u8_x4(loGamma), x);
  x = vsubq_u8(x, offset);
  uint8x16_t b = vqtbx4q_u8(a, vld1q_u8_x4(loGamma + 64), x);
  x = vsubq_u8(x, offset);
  uint8x16_t c = vqtbx4q_u8(b, vld1q_u8_x4(loGamma + 128), x);
  x = vsubq_u8(x, offset);
  uint8x16_t d = vqtbx4q_u8(c, vld1q_u8_x4(loGamma + 192), x);
  return d;
}
static inline uint16x8_t ungamma(uint16x8_t v) {
  uint8x8_t j = vmovn_u16(vshrq_n_u16(v, 9));
  uint8x8_t c = vqtbl2_u8(vld1q_u8_x2(baseGamma), j);
  uint8x8_t d = vqtbl2_u8(vld1q_u8_x2(incGamma), j);
  uint16x8_t extra = vmulq_u16(vandq_u16(v, vdupq_n_u16(511)), vmovl_u8(d));
  return vaddq_u16(vshll_n_u8(c, 2), vrshrq_n_u16(extra, 7));
}
static inline uint16x8_t linsum(uint8x16_t a, uint8x16_t b) {
  uint16x8_t x = vpadalq_u8(vpaddlq_u8(a), b);
  uint8x16_t f = vcgeq_u8(a, vdupq_n_u8(24)), g = vcgeq_u8(b, vdupq_n_u8(24));
  uint16x8_t high = vpadalq_u8(vpaddlq_u8(f), g);
  uint16x8_t low = vpadalq_u8(vpaddlq_u8(low_lookup(a)), low_lookup(b));
  uint16x8_t v = vsubq_u16(vmlaq_n_u16(low, x, 15), vshlq_n_u16(high, 8));
  return ungamma(v);
}
static inline uint8x8_t convert_plane(uint16x8_t a, uint16x8_t b, uint16x8_t c,
                                      int s, int t) {
  uint32x4_t u = vdupq_n_u32((128u << 18) + (1 << 17));
  uint32x4_t v = vmlal_high_n_u16(u, a, 28800);
  u = vmlal_n_u16(u, vget_low_u16(a), 28800);
  u = vmlsl_n_u16(u, vget_low_u16(b), s);
  v = vmlsl_high_n_u16(v, b, s);
  u = vmlsl_n_u16(u, vget_low_u16(c), t);
  v = vmlsl_high_n_u16(v, c, t);
  return vshrn_n_u16(
      vuzp2q_u16(vreinterpretq_u16_u32(u), vreinterpretq_u16_u32(v)), 2);
}
static inline void uv16(uint8x16x4_t x, uint8x16x4_t y, uint8_t* u,
                        uint8_t* v) {
  uint16x8_t r = linsum(x.val[0], y.val[0]);
  uint16x8_t g = linsum(x.val[1], y.val[1]);
  uint16x8_t z = linsum(x.val[2], y.val[2]);
  vst1_u8(u, convert_plane(z, r, g, 9719, 19081));
  vst1_u8(v, convert_plane(r, g, z, 24116, 4684));
}
static inline uint16x8_t linear8(uint8x8_t x, uint8x8_t lo) {
  uint16x8_t a = vmlal_u8(vmovl_u8(lo), x, vdup_n_u8(15));
  return vsubq_u16(a, vshll_n_u8(vcge_u8(x, vdup_n_u8(24)), 8));
}
static inline uint32x4_t scaled_sum(uint8x8_t x, uint8x8_t y, uint8x8_t lo,
                                    uint8x8_t hi, uint8x8_t a, uint8x8_t b,
                                    uint32x4_t inv) {
  uint16x8_t u = linear8(x, lo), v = linear8(y, hi);
  uint16x8_t p = vmovl_u8(a), q = vmovl_u8(b);
  uint32x4_t l = vmull_u16(vget_low_u16(u), vget_low_u16(p)),
             h = vmull_high_u16(u, p);
  l = vmlal_u16(l, vget_low_u16(v), vget_low_u16(q));
  h = vmlal_high_u16(h, v, q);
  return vmulq_u32(vpaddq_u32(l, h), inv);
}
static inline uint16x8_t weighted(uint8x16_t x, uint8x16_t y, uint8x16_t a,
                                  uint8x16_t b, uint32x4_t i, uint32x4_t j) {
  uint8x16_t u = low_lookup(x), v = low_lookup(y);
  uint32x4_t lo = scaled_sum(vget_low_u8(x), vget_low_u8(y), vget_low_u8(u),
                             vget_low_u8(v), vget_low_u8(a), vget_low_u8(b), i);
  uint32x4_t hi =
      scaled_sum(vget_high_u8(x), vget_high_u8(y), vget_high_u8(u),
                 vget_high_u8(v), vget_high_u8(a), vget_high_u8(b), j);
  return ungamma(vshrq_n_u16(
      vuzp2q_u16(vreinterpretq_u16_u32(lo), vreinterpretq_u16_u32(hi)), 1));
}
// floor(2^19 / w) for 1 <= w <= 1020. An inexact quotient is
// at least 1/w from an integer, more than the maximum binary32 rounding
// error of 2^-5 / w. Exact integer quotients are representable.
static inline uint32x4_t inverse4(uint16x4_t w) {
  return vcvtq_u32_f32(
      vdivq_f32(vdupq_n_f32(524288.0f), vcvtq_f32_u32(vmovl_u16(w))));
}
static inline void mixed16(uint8x16x4_t x, uint8x16x4_t y, uint8_t* u,
                           uint8_t* v) {
  uint8x16_t a = x.val[3], b = y.val[3];
  uint16x8_t w = vpadalq_u8(vpaddlq_u8(a), b);
  // libwebp uses the unweighted sum when all four alphas are 0
  // or all are 255. Unit weights give this sum with no rounding.
  uint16x8_t uniform =
      vorrq_u16(vceqzq_u16(w), vceqq_u16(w, vdupq_n_u16(1020)));
  uint8x16_t sel = vreinterpretq_u8_u16(uniform);
  a = vbslq_u8(sel, vdupq_n_u8(1), a);
  b = vbslq_u8(sel, vdupq_n_u8(1), b);
  w = vbslq_u16(uniform, vdupq_n_u16(4), w);
  uint32x4_t i = inverse4(vget_low_u16(w)), j = inverse4(vget_high_u16(w));
  uint16x8_t r = weighted(x.val[0], y.val[0], a, b, i, j);
  uint16x8_t g = weighted(x.val[1], y.val[1], a, b, i, j);
  uint16x8_t z = weighted(x.val[2], y.val[2], a, b, i, j);
  vst1_u8(u, convert_plane(z, r, g, 9719, 19081));
  vst1_u8(v, convert_plane(r, g, z, 24116, 4684));
}
#if !defined(__ARM_FEATURE_DOTPROD)
static inline uint8x8_t luma8(uint8x8_t r, uint8x8_t g, uint8x8_t b) {
  uint16x8_t x = vmovl_u8(r), y = vmovl_u8(g), z = vmovl_u8(b);
  uint32x4_t u = vdupq_n_u32(32768 + (16 << 16));
  uint32x4_t v = vmlal_high_n_u16(u, x, 16839);
  u = vmlal_n_u16(u, vget_low_u16(x), 16839);
  u = vmlal_n_u16(u, vget_low_u16(y), 33059);
  v = vmlal_high_n_u16(v, y, 33059);
  u = vmlal_n_u16(u, vget_low_u16(z), 6420);
  v = vmlal_high_n_u16(v, z, 6420);
  return vmovn_u16(
      vuzp2q_u16(vreinterpretq_u16_u32(u), vreinterpretq_u16_u32(v)));
}
#endif
static inline uint8x16x4_t ya16(const uint8_t* src, uint8_t* y, uint8_t* a) {
#if defined(__ARM_FEATURE_DOTPROD)
  // Split the exact 16-bit luma coefficients into two byte dot products.
  // The alpha lane has weight zero. Reuse the same loads for chroma.
  const uint8x16_t hi = vreinterpretq_u8_u32(
      vdupq_n_u32((16839 >> 8) | ((33059 >> 8) << 8) | ((6420 >> 8) << 16)));
  const uint8x16_t lo = vreinterpretq_u8_u32(
      vdupq_n_u32((16839 & 255) | ((33059 & 255) << 8) | ((6420 & 255) << 16)));
  const uint32x4_t add = vdupq_n_u32((16 << 8) + 128);
  const uint8x16x4_t v = vld1q_u8_x4(src);
  const uint8x16_t e0 = vuzp1q_u8(v.val[0], v.val[1]);
  const uint8x16_t e1 = vuzp1q_u8(v.val[2], v.val[3]);
  const uint8x16_t o0 = vuzp2q_u8(v.val[0], v.val[1]);
  const uint8x16_t o1 = vuzp2q_u8(v.val[2], v.val[3]);
  const uint8x16x4_t p = {{vuzp1q_u8(e0, e1), vuzp1q_u8(o0, o1),
                           vuzp2q_u8(e0, e1), vuzp2q_u8(o0, o1)}};
  uint32x4_t lum[4];
#pragma clang loop unroll(full)
  for (int j = 0; j < 4; ++j) {
    const uint32x4_t upper = vdotq_u32(add, v.val[j], hi);
    lum[j] = vdotq_u32(vshlq_n_u32(upper, 8), v.val[j], lo);
  }
  const uint16x8_t l =
      vuzp2q_u16(vreinterpretq_u16_u32(lum[0]), vreinterpretq_u16_u32(lum[1]));
  const uint16x8_t h =
      vuzp2q_u16(vreinterpretq_u16_u32(lum[2]), vreinterpretq_u16_u32(lum[3]));
  vst1q_u8(y, vuzp1q_u8(vreinterpretq_u8_u16(l), vreinterpretq_u8_u16(h)));
#else
  uint8x16x4_t p = vld4q_u8(src);
  uint8x8_t l = luma8(vget_low_u8(p.val[0]), vget_low_u8(p.val[1]),
                      vget_low_u8(p.val[2]));
  uint8x8_t h = luma8(vget_high_u8(p.val[0]), vget_high_u8(p.val[1]),
                      vget_high_u8(p.val[2]));
  vst1q_u8(y, vcombine_u8(l, h));
#endif
  if (a) vst1q_u8(a, p.val[3]);
  return p;
}
static inline uint8x16_t color_delta(uint8x16x4_t p) {
  return vorrq_u8(veorq_u8(p.val[0], p.val[1]), veorq_u8(p.val[1], p.val[2]));
}
// Speculate only on opaque row pairs. If a pair actually contains any
// transparency, restart it with exact alpha-weighted chroma. No alpha
// bytes need to be written for an entirely opaque picture.
static inline __attribute__((always_inline)) int convert_pair(
    WebPPicture* pic, int y, int y1, const uint8_t* a, const uint8_t* b, int w,
    int alpha) {
  int x = 0, visible = 0;
  uint8x16_t solid = vdupq_n_u8(255);
  uint8_t* l = pic->y + y * pic->y_stride;
  uint8_t* r = pic->y + y1 * pic->y_stride;
  uint8_t* p = pic->a + y * pic->a_stride;
  uint8_t* q = pic->a + y1 * pic->a_stride;
  uint8_t* u = pic->u + (y / 2) * pic->uv_stride;
  uint8_t* v = pic->v + (y / 2) * pic->uv_stride;
  for (; x + 16 <= w; x += 16) {
    uint8x16x4_t f = ya16(a + 4 * x, l + x, alpha ? p + x : NULL),
                 g = ya16(b + 4 * x, r + x, alpha ? q + x : NULL);
    uint8x16_t both = vandq_u8(f.val[3], g.val[3]);
    solid = vandq_u8(solid, both);
    // Grayscale inputs have equal channel sums even with alpha weights.
    // Both chroma matrices have zero row sums before the 128 offset.
    if (!vmaxvq_u8(vorrq_u8(color_delta(f), color_delta(g)))) {
      vst1_u8(u + x / 2, vdup_n_u8(128));
      vst1_u8(v + x / 2, vdup_n_u8(128));
    } else if (alpha && vminvq_u8(both) != 255 &&
               vmaxvq_u8(vorrq_u8(f.val[3], g.val[3])) != 0)
      mixed16(f, g, u + x / 2, v + x / 2);
    else
      uv16(f, g, u + x / 2, v + x / 2);
  }
  for (int j = x; j < w; j++) {
    int t = j * 4;
    l[j] = VP8RGBToY(a[t], a[t + 1], a[t + 2], YUV_HALF);
    r[j] = VP8RGBToY(b[t], b[t + 1], b[t + 2], YUV_HALF);
    if (alpha) {
      p[j] = a[t + 3];
      q[j] = b[t + 3];
    }
    visible |= (a[t + 3] & b[t + 3]) != 255;
  }
  for (; x < w; x += 2)
    chroma(a + x * 4, b + x * 4, x + 1 < w ? 4 : 0, alpha, u + x / 2,
           v + x / 2);
  return visible || vminvq_u8(solid) != 255;
}
// Match WebPCleanupTransparentArea. Mixed blocks fill fully hidden
// luma from the visible mean. Complete 8x8 transparent runs use the
// first hidden sample. Right and bottom remainders only use the mean.
static inline void edge(uint8_t* y, int ys, const uint8_t* a, int as, int w,
                        int h) {
  int count = 0, sum = 0;
  for (int j = 0; j < h; j++)
    for (int x = 0; x < w; x++) {
      if (a[j * as + x]) {
        sum += y[j * ys + x];
        count++;
      }
    }
  if (count && count != w * h) {
    uint8_t v = sum / count;
    for (int j = 0; j < h; j++)
      for (int x = 0; x < w; x++)
        if (!a[j * as + x]) y[j * ys + x] = v;
  }
}
// A 2x2 group with no visible pixels still contributes a chroma sample.
// In compact mode extend the mean of the visible samples into these holes.
// This also limits color bleed when the decoder upsamples across an edge.
static inline void extend_uv(uint8_t* base, int stride, uint8x16_t hidden,
                             int count) {
  uint8_t data[16];
#pragma clang loop unroll(full)
  for (int j = 0; j < 4; ++j) memcpy(data + 4 * j, base + stride * j, 4);
  const uint8x16_t v = vld1q_u8(data);
  const int sum = vaddlvq_u8(vbicq_u8(v, hidden));
  const uint8_t mean = (sum + count / 2) / count;
  vst1q_u8(data, vbslq_u8(hidden, vdupq_n_u8(mean), v));
#pragma clang loop unroll(full)
  for (int j = 0; j < 4; ++j) memcpy(base + stride * j, data + 4 * j, 4);
}
static inline int smooth(uint8_t* y, int ys, const uint8_t* a, int as,
                         uint8_t* u, uint8_t* v, int uv, int dense) {
  uint8x16_t m[4], luma[4], total = vdupq_n_u8(0);
#pragma clang loop unroll(full)
  for (int i = 0; i < 4; i++) {
    uint8x16_t x =
        vcombine_u8(vld1_u8(a + 2 * i * as), vld1_u8(a + (2 * i + 1) * as));
    m[i] = vceqzq_u8(x);
    total = vsubq_u8(total, m[i]);
  }
  int count = 64 - vaddvq_u8(total);
  if (!count || count == 64) return !count;
  if (dense) {
    uint8x8_t pair[4];
#pragma clang loop unroll(full)
    for (int i = 0; i < 4; ++i)
      pair[i] = vand_u8(vget_low_u8(m[i]), vget_high_u8(m[i]));
    const uint8x16_t hidden =
        vcombine_u8(vpmin_u8(pair[0], pair[1]), vpmin_u8(pair[2], pair[3]));
    const int visible = 16 - vaddvq_u8(vshrq_n_u8(hidden, 7));
    // At least one luma sample is visible, hence at least one chroma sample.
    if (visible < 16) {
      extend_uv(u, uv, hidden, visible);
      extend_uv(v, uv, hidden, visible);
    }
  }
  uint16x8_t sum = vdupq_n_u16(0);
#pragma clang loop unroll(full)
  for (int i = 0; i < 4; i++) {
    luma[i] =
        vcombine_u8(vld1_u8(y + 2 * i * ys), vld1_u8(y + (2 * i + 1) * ys));
    sum = vpadalq_u8(sum, vbicq_u8(luma[i], m[i]));
  }
  uint8x16_t avg = vdupq_n_u8(vaddvq_u16(sum) / count);
#pragma clang loop unroll(full)
  for (int i = 0; i < 4; i++) {
    uint8x16_t z = vbslq_u8(m[i], avg, luma[i]);
    vst1_u8(y + 2 * i * ys, vget_low_u8(z));
    vst1_u8(y + (2 * i + 1) * ys, vget_high_u8(z));
  }
  return 0;
}
static inline void cleanup(const WebPPicture* pic, int dense) {
  const int ys = pic->y_stride, as = pic->a_stride, uv = pic->uv_stride;
  int w = pic->width, h = pic->height;
  int j = 0;
  for (; j + 8 <= h; j += 8) {
    uint8_t* y = pic->y + j * ys;
    const uint8_t* a = pic->a + j * as;
    uint8_t* u = pic->u + j / 2 * uv;
    uint8_t* v = pic->v + j / 2 * uv;
    int x = 0, run = 0;
    uint8_t l = 0, r = 0, b = 0;
    for (; x + 8 <= w; x += 8) {
      if (smooth(y + x, ys, a + x, as, u + x / 2, v + x / 2, uv, dense)) {
        if (!run) {
          l = y[x];
          r = u[x / 2];
          b = v[x / 2];
          run = 1;
        }
        for (int i = 0; i < 8; i++) memset(y + i * ys + x, l, 8);
        for (int i = 0; i < 4; i++) {
          memset(u + i * uv + x / 2, r, 4);
          memset(v + i * uv + x / 2, b, 4);
        }
      } else
        run = 0;
    }
    if (x < w) edge(y + x, ys, a + x, as, w - x, 8);
  }
  if (j < h)
    for (int x = 0; x < w; x += 8)
      edge(pic->y + j * ys + x, ys, pic->a + j * as + x, as, qw_min(8, w - x),
           h - j);
}
int qw_to_yuva(WebPPicture* pic, const uint8_t* src, size_t stride, int threads,
               int dense) {
  const int w = pic->width, h = pic->height;
  pic->colorspace = WEBP_YUV420A;
  if (!WebPPictureAllocYUVA(pic)) return 0;
  InitInverseGamma();

  const int bands = (h + 7) / 8;
  const int jobs = qw_min(bands, qw_workers(threads, w * h, 8192));
  unsigned char alpha[16];
  unsigned char* any = alpha;
  qw_apply(jobs, ^(size_t k) {
    const int first = 8 * (bands * k / jobs);
    const int end = qw_min(h, 8 * (bands * (k + 1) / jobs));
    const int start_uv = (first >> 1) * pic->uv_stride;
    WebPPicture slice = *pic;
    slice.height = end - first;
    slice.y += first * pic->y_stride;
    slice.a += first * pic->a_stride;
    slice.u += start_uv;
    slice.v += start_uv;
    int y = first;
    // The corner tests only skip the optimistic pass. Every alpha value
    // is still checked before a slice is identified as fully opaque.
    if (src[first * stride + 3] == 255 &&
        src[(end - 1) * stride + 4 * w - 1] == 255) {
      for (; y < end; y += 2) {
        int y1 = qw_min(y + 1, h - 1);
        if (convert_pair(pic, y, y1, src + y * stride, src + y1 * stride, w, 0))
          break;
      }
    }
    any[k] = y < end;
    if (y < end) {
      if (y > first) memset(slice.a, 255, (size_t)(y - first) * slice.a_stride);
      for (; y < end; y += 2) {
        int y1 = qw_min(y + 1, h - 1);
        convert_pair(pic, y, y1, src + y * stride, src + y1 * stride, w, 1);
      }
      cleanup(&slice, dense);
    }
  });
  int count = 0;
  for (int k = 0; k < jobs; ++k) count += any[k];
  if (!count) {
    pic->a = NULL;
    pic->colorspace = WEBP_YUV420;
  } else if (count < jobs) {
    // Fill the untouched stripes only when the image needs an ALPH chunk.
    qw_apply(jobs, ^(size_t k) {
      if (!any[k]) {
        int first = 8 * (bands * k / jobs);
        int end = qw_min(h, 8 * (bands * (k + 1) / jobs));
        memset(pic->a + first * pic->a_stride, 255,
               (size_t)(end - first) * pic->a_stride);
      }
    });
  }
  return 1;
}
