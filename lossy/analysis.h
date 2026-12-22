/* Copyright 2011 Google Inc. All Rights Reserved.
 * Adapted for QuickWebP. See third_party/libwebp/COPYING and PATENTS. */
#include <arm_neon.h>
// All eight chroma blocks share a prediction. Transform them in parallel
// with the same constants and asymmetric rounding as VP8FTransform.
#define ANINL static inline __attribute__((always_inline))
ANINL int16x8_t wsub(uint8x8_t a, uint8x8_t b) { return vreinterpretq_s16_u16(vsubl_u8(a, b)); }
ANINL int16x8_t linpair(int16x8_t a, int16x8_t b, int B, int c, int shift) {
  int32x4_t add = vdupq_n_s32(c);
  int32x4_t u = vmlal_n_s16(add, vget_low_s16(a), 2217);
  int32x4_t v = vmlal_high_n_s16(add, a, 2217);
  u = vmlal_n_s16(u, vget_low_s16(b), B);
  v = vmlal_high_n_s16(v, b, B);
  if (shift == 9) return vcombine_s16(vshrn_n_s32(u, 9), vshrn_n_s32(v, 9));
  return vcombine_s16(vshrn_n_s32(u, 16), vshrn_n_s32(v, 16));
}
ANINL void qforward(const uint8_t* restrict pix, const uint8_t* restrict ref,
                    int16x8_t* restrict out) {
  int16x8_t tmp[16];
#pragma clang loop unroll(full)
  for (int j = 0; j < 4; ++j) {
    uint8x16x2_t a = {{vld1q_u8(pix + j * BPS), vld1q_u8(pix + (j + 4) * BPS)}};
    uint8x16x2_t b = {{vld1q_u8(ref + j * BPS), vld1q_u8(ref + (j + 4) * BPS)}};
    // Each shuffle gathers both columns of a butterfly. Widen the two
    // halves separately so subtraction preserves signed differences.
    const uint8x16_t outer = {0, 4, 8, 12, 16, 20, 24, 28, 3, 7, 11, 15, 19, 23, 27, 31};
    const uint8x16_t inner = {1, 5, 9, 13, 17, 21, 25, 29, 2, 6, 10, 14, 18, 22, 26, 30};
    int16x8_t d[4];
    uint8x16_t x = vqtbl2q_u8(a, outer), y = vqtbl2q_u8(b, outer);
    d[0] = wsub(vget_low_u8(x), vget_low_u8(y));
    d[3] = vreinterpretq_s16_u16(vsubl_high_u8(x, y));
    x = vqtbl2q_u8(a, inner);
    y = vqtbl2q_u8(b, inner);
    d[1] = wsub(vget_low_u8(x), vget_low_u8(y));
    d[2] = vreinterpretq_s16_u16(vsubl_high_u8(x, y));
    int16x8_t x0 = vaddq_s16(d[0], d[3]), x1 = vaddq_s16(d[1], d[2]);
    int16x8_t x2 = vsubq_s16(d[1], d[2]), x3 = vsubq_s16(d[0], d[3]);
    tmp[4 * j] = vshlq_n_s16(vaddq_s16(x0, x1), 3);
    tmp[4 * j + 1] = linpair(x2, x3, 5352, 1812, 9);
    tmp[4 * j + 2] = vshlq_n_s16(vsubq_s16(x0, x1), 3);
    tmp[4 * j + 3] = linpair(x3, x2, -5352, 937, 9);
  }
#pragma clang loop unroll(full)
  for (int k = 0; k < 4; ++k) {
    int16x8_t x0 = vaddq_s16(tmp[k], tmp[k + 12]);
    int16x8_t x1 = vaddq_s16(tmp[k + 4], tmp[k + 8]);
    int16x8_t x2 = vsubq_s16(tmp[k + 4], tmp[k + 8]);
    int16x8_t x3 = vsubq_s16(tmp[k], tmp[k + 12]);
    x0 = vaddq_s16(x0, vdupq_n_s16(7));
    out[k] = vshrq_n_s16(vaddq_s16(x0, x1), 4);
    out[4 + k] =
        vsubq_s16(linpair(x2, x3, 5352, 12000, 16), vreinterpretq_s16_u16(vtstq_s16(x3, x3)));
    out[8 + k] = vshrq_n_s16(vsubq_s16(x0, x1), 4);
    out[12 + k] = linpair(x3, x2, -5352, 51000, 16);
  }
}
static __attribute__((noinline)) int outside(const uint8_t* v) {
  uint8_t h[4][32] = {{0}};
  for (int i = 0; i < 128; i += 4) {
    h[0][v[i]]++;
    h[1][v[i + 1]]++;
    h[2][v[i + 2]]++;
    h[3][v[i + 3]]++;
  }
  uint8x16_t peak = vdupq_n_u8(0);
  for (int k = 0; k < 32; k += 16) {
    uint8x16_t f = vaddq_u8(vld1q_u8(h[0] + k), vld1q_u8(h[1] + k));
    uint8x16_t g = vaddq_u8(vld1q_u8(h[2] + k), vld1q_u8(h[3] + k));
    peak = vmaxq_u8(peak, vaddq_u8(f, g));
  }
  return vmaxvq_u8(peak);
}
// Each row holds eight U and eight V samples at stride BPS.
ANINL int equal_uv(const uint8_t* restrict src, const uint8_t* restrict ref) {
  uint8x16_t a = vdupq_n_u8(0), b = a, c = a, d = a;
#pragma clang loop unroll(full)
  for (int y = 0; y < 8; y += 4) {
    a = vorrq_u8(a, veorq_u8(vld1q_u8(src + y * BPS), vld1q_u8(ref + y * BPS)));
    b = vorrq_u8(b, veorq_u8(vld1q_u8(src + (y + 1) * BPS), vld1q_u8(ref + (y + 1) * BPS)));
    c = vorrq_u8(c, veorq_u8(vld1q_u8(src + (y + 2) * BPS), vld1q_u8(ref + (y + 2) * BPS)));
    d = vorrq_u8(d, veorq_u8(vld1q_u8(src + (y + 3) * BPS), vld1q_u8(ref + (y + 3) * BPS)));
  }
  return !vmaxvq_u8(vorrq_u8(vorrq_u8(a, b), vorrq_u8(c, d)));
}
static int qhist(const uint8_t* restrict pix, const uint8_t* restrict ref) {
  int16x8_t out[16];
  uint8_t bins[128];
  // For zero residual all transformed values land in bin zero, including
  // the small rounding bias in the first AC coefficient.
  if (equal_uv(pix, ref)) return 0;
  qforward(pix, ref, out);
  uint8x16_t peak = vdupq_n_u8(0), c0 = peak, c1 = peak, c2 = peak, c31 = peak;
#pragma clang loop unroll(full)
  for (int i = 0; i < 16; i += 2) {
    uint8x16_t abs8 =
        vcombine_u8(vqmovun_s16(vabsq_s16(out[i])), vqmovun_s16(vabsq_s16(out[i + 1])));
    uint8x16_t t = vshrq_n_u8(abs8, 3);
    peak = vmaxq_u8(peak, t);
    c0 = vsubq_u8(c0, vceqzq_u8(t));
    c1 = vsubq_u8(c1, vceqq_u8(t, vdupq_n_u8(1)));
    c2 = vsubq_u8(c2, vceqq_u8(t, vdupq_n_u8(2)));
    c31 = vsubq_u8(c31, vceqq_u8(t, vdupq_n_u8(31)));
    vst1q_u8(bins + i * 8, t);
  }
  int n0 = vaddvq_u8(c0), n1 = vaddvq_u8(c1), n2 = vaddvq_u8(c2), n31 = vaddvq_u8(c31);
  // Four common bins usually account for most samples. If the remaining
  // votes could beat the best of them, count all 32 bins to get the exact peak.
  int highv = qw_max(qw_max(n0, n1), qw_max(n2, n31));
  if (highv < 128 - n0 - n1 - n2 - n31) highv = outside(bins);
  return 510 * vmaxvq_u8(peak) / highv;
}
ANINL int qfast_type_stride(const uint8_t* src, int stride, uint32_t threshold) {
  uint32x4_t a = vdupq_n_u32(0), b = a;
  for (int i = 0; i < 16; i += 4) {
    const uint8_t* p = src + i * stride;
    uint16x8_t dc = vpaddlq_u8(vld1q_u8(p));
    dc = vpadalq_u8(dc, vld1q_u8(p + stride));
    dc = vpadalq_u8(dc, vld1q_u8(p + 2 * stride));
    dc = vpadalq_u8(dc, vld1q_u8(p + 3 * stride));
    uint32x4_t w = vpaddlq_u16(dc);
    a = vaddq_u32(a, w);
    b = vmlaq_u32(b, w, w);
  }
  unsigned m = vaddvq_u32(a);
  return threshold * vaddvq_u32(b) < m * m;
}
ANINL int qfast_type(const uint8_t* p, uint32_t threshold) {
  return qfast_type_stride(p, BPS, threshold);
}
typedef struct {
  VP8EncIterator it;
  int alphas[MAX_ALPHA + 1];
  uint64_t alpha, uv_alpha;
} Analysis;
ANINL unsigned uavg(const uint8_t* left, const uint8_t* top) {
  const int a = left ? vaddlv_u8(vld1_u8(left)) : 0;
  const int b = top ? vaddlv_u8(vld1_u8(top)) : 0;
  return left && top ? (a + b + 8) >> 4 : left || top ? (a + b + 4) >> 3 : 128;
}
ANINL void qchroma(VP8EncIterator* it, int use_dc, int use_tm) {
  const uint8_t* ul = it->x ? it->u_left : NULL;
  const uint8_t* vl = it->x ? it->v_left : NULL;
  const uint8_t* ut = it->y ? it->uv_top : NULL;
  const uint8_t* vt = ut ? ut + 8 : NULL;
  if (use_dc) {
    uint8x16_t both = vcombine_u8(vdup_n_u8(uavg(ul, ut)), vdup_n_u8(uavg(vl, vt)));
    for (int y = 0; y < 8; ++y) vst1q_u8(it->yuv_p + C8DC8 + y * BPS, both);
  }
  if (use_tm) {
    uint8_t* dst = it->yuv_p + C8TM8;
    if (ul && ut) {
      const int16x8_t a = vreinterpretq_s16_u16(vsubl_u8(vld1_u8(ut), vdup_n_u8(ul[-1])));
      const int16x8_t b = vreinterpretq_s16_u16(vsubl_u8(vld1_u8(vt), vdup_n_u8(vl[-1])));
      for (int y = 0; y < 8; ++y) {
        const uint8x8_t u = vqmovun_s16(vaddq_s16(a, vdupq_n_s16(ul[y])));
        const uint8x8_t v = vqmovun_s16(vaddq_s16(b, vdupq_n_s16(vl[y])));
        vst1q_u8(dst + y * BPS, vcombine_u8(u, v));
      }
    } else if (ul) {
      for (int y = 0; y < 8; y++)
        vst1q_u8(dst + y * BPS, vcombine_u8(vdup_n_u8(ul[y]), vdup_n_u8(vl[y])));
    } else {
      const uint8x16_t x = ut ? vld1q_u8(ut) : vdupq_n_u8(129);
      for (int y = 0; y < 8; y++) vst1q_u8(dst + y * BPS, x);
    }
  }
}
// Fast interior MB import directly into yuv_in (skips VP8IteratorImport
// boundary branches on interior macroblocks; bit-identical to libwebp).
ANINL void import_interior_mb(VP8EncIterator* restrict it) {
  const WebPPicture* pic = it->enc->pic;
  const int x = it->x, y = it->y;
  if (x > 0 && y > 0 && (x + 1) * 16 <= pic->width && (y + 1) * 16 <= pic->height) {
    const int ys = pic->y_stride, uvs = pic->uv_stride;
    const uint8_t* ysrc = pic->y + ((size_t)y * ys + x) * 16;
    const uint8_t* usrc = pic->u + ((size_t)y * uvs + x) * 8;
    const uint8_t* vsrc = pic->v + ((size_t)y * uvs + x) * 8;
    uint8_t* yd = it->yuv_in + Y_OFF_ENC;
    uint8_t* uvd = it->yuv_in + U_OFF_ENC;
#pragma clang loop unroll(full)
    for (int j = 0; j < 16; j += 4) {
      vst1q_u8(yd + j * BPS, vld1q_u8(ysrc + j * ys));
      vst1q_u8(yd + (j + 1) * BPS, vld1q_u8(ysrc + (j + 1) * ys));
      vst1q_u8(yd + (j + 2) * BPS, vld1q_u8(ysrc + (j + 2) * ys));
      vst1q_u8(yd + (j + 3) * BPS, vld1q_u8(ysrc + (j + 3) * ys));
    }
#pragma clang loop unroll(full)
    for (int j = 0; j < 8; j += 2) {
      vst1q_u8(uvd + j * BPS, vcombine_u8(vld1_u8(usrc + j * uvs), vld1_u8(vsrc + j * uvs)));
      vst1q_u8(uvd + (j + 1) * BPS,
               vcombine_u8(vld1_u8(usrc + (j + 1) * uvs), vld1_u8(vsrc + (j + 1) * uvs)));
    }
  } else {
    VP8IteratorImport(it, NULL);
  }
}

static void qsegment(Analysis* job) {
  VP8EncIterator* it = &job->it;
  const WebPPicture* pic = it->enc->pic;
  const int pw = pic->width, ph = pic->height;
  const int ys = pic->y_stride, uvs = pic->uv_stride;
  _Alignas(32) uint8_t scratch[32];
  const unsigned q = 8 + 9 * (int)it->enc->config->quality / 100;
  do {
    const int x = it->x, y = it->y;
    int type;
    if (x > 0 && y > 0 && (x + 1) * 16 <= pw && (y + 1) * 16 <= ph) {
      const uint8_t* ysrc = pic->y + ((size_t)y * ys + x) * 16;
      const uint8_t* usrc = pic->u + ((size_t)y * uvs + x) * 8;
      const uint8_t* vsrc = pic->v + ((size_t)y * uvs + x) * 8;
      uint8_t* uv_in = it->yuv_in + U_OFF_ENC;
      it->u_left[-1] = usrc[-uvs - 1];
      it->v_left[-1] = vsrc[-uvs - 1];
      for (int j = 0; j < 8; ++j) {
        it->u_left[j] = usrc[j * uvs - 1];
        it->v_left[j] = vsrc[j * uvs - 1];
        vst1q_u8(uv_in + j * BPS, vcombine_u8(vld1_u8(usrc + j * uvs), vld1_u8(vsrc + j * uvs)));
      }
      it->y_top = scratch;
      it->uv_top = scratch + 16;
      vst1q_u8(scratch + 16, vcombine_u8(vld1_u8(usrc - uvs), vld1_u8(vsrc - uvs)));
      type = qfast_type_stride(ysrc, ys, q);
    } else {
      VP8IteratorImport(it, scratch);
      type = qfast_type(it->yuv_in, q);
    }
    qchroma(it, 1, 1);
    int dc = qhist(it->yuv_in + U_OFF_ENC, it->yuv_p + C8DC8);
    int tm = qhist(it->yuv_in + U_OFF_ENC, it->yuv_p + C8TM8);
    int peak = qw_max(dc, tm);
    int a = qw_max(0, 255 - ((peak + 2) >> 2));
    *it->mb = (VP8MBInfo){.type = type, .uv_mode = tm < dc, .alpha = a};
    job->alphas[a]++;
    job->alpha += a;
    job->uv_alpha += peak;
  } while (VP8IteratorNext(it));
}

// In this pass imported edges come from the original picture, so stripes
// can be processed independently. VP8IteratorInit resets shared buffers and
// must run on the caller before launching any stripes.
static int analysis(VP8Encoder* enc, int threads, wll_mem* mem) {
  const int h = enc->mb_h, n = h * enc->mb_w;
  const int k = qw_min(h, qw_workers(threads, n, 32));
  Analysis* a = wll_mem_calloc(mem, k, sizeof *a);
  if (!a) return 0;
  for (int i = 0; i < k; ++i) {
    VP8EncIterator* it = &a[i].it;
    const int first = h * i / k;
    VP8IteratorInit(enc, it);
    VP8IteratorSetRow(it, first);
    VP8IteratorSetCountDown(it, (h * (i + 1) / k - first) * enc->mb_w);
  }
  qw_apply(k, ^(size_t i) {
    qsegment(a + i);
  });
  for (int i = 1; i < k; ++i) {
    for (int j = 0; j <= MAX_ALPHA; ++j) a->alphas[j] += a[i].alphas[j];
    a->alpha += a[i].alpha;
    a->uv_alpha += a[i].uv_alpha;
  }
  enc->alpha = (int)(a->alpha / n);
  enc->uv_alpha = (int)(a->uv_alpha / n);
  AssignSegments(enc, a->alphas);
  wll_mem_free(mem, a);
  return 1;
}
