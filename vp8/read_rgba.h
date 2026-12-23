/* Center-sited 4:2:0 to RGBA. A pair of adjacent chroma rows
 * supplies two full-resolution rows. Keep the vertical 3:1 sums intact
 * until the second 3:1 blend so the four-sample sum rounds just once. */
#ifndef QUICKWEBP_READ_RGBA_H
#define QUICKWEBP_READ_RGBA_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
  uint8_t *y, *u, *v;
} Planes;

#ifdef QUICKWEBP_X86_DISPATCH
typedef void ColorRows(Planes, int, uint8_t *, size_t, int, int, int, const uint8_t *);
ColorRows qw_color_rows_base;
ColorRows qw_color_rows_sse41;
ColorRows qw_color_rows_avx2;
#endif

/* The baseline decoder only needs declarations when the kernel is
 * compiled for several instruction sets. Other builds inline it here. */
#if !defined(QUICKWEBP_X86_DISPATCH) || defined(QW_COLOR_ROWS)
#include <arm_neon.h>
#include <string.h>

typedef struct {
  uint16x8_t a, b;
} Chroma;

static inline Chroma vertical_mix(const uint8_t *p, const uint8_t *q, int count) {
  uint8x8_t a = vld1_u8(p), b = vld1_u8(q);
  if (__builtin_expect(count < 8, 0)) {
    uint8x8_t i =
        vmin_u8(vcreate_u8(UINT64_C(0x0706050403020100)), vdup_n_u8(count - 1));
    a = vtbl1_u8(a, i);
    b = vtbl1_u8(b, i);
  }
  uint16x8_t sum = vaddl_u8(a, b);
  return (Chroma){vaddq_u16(sum, vshll_n_u8(a, 1)), vaddq_u16(sum, vshll_n_u8(b, 1))};
}

static inline uint8x16_t horizontal_mix(uint16x8_t prev, uint16x8_t center,
                                        uint16x8_t next) {
  uint16x8_t triple = vmulq_n_u16(center, 3);
  uint8x8_t even = vrshrn_n_u16(vaddq_u16(triple, vextq_u16(prev, center, 7)), 4);
  uint8x8_t odd = vrshrn_n_u16(vaddq_u16(triple, vextq_u16(center, next, 1)), 4);
  uint8x8x2_t pairs = vzip_u8(even, odd);
  return vcombine_u8(pairs.val[0], pairs.val[1]);
}

static inline Chroma extend_chroma(Chroma v, int right) {
  if (right) return (Chroma){vdupq_laneq_u16(v.a, 7), vdupq_laneq_u16(v.b, 7)};
  return (Chroma){vdupq_laneq_u16(v.a, 0), vdupq_laneq_u16(v.b, 0)};
}

#ifdef QW_X86_COLOR
static inline void color16(uint8_t *out, const uint8_t *y, uint8x16_t u, uint8x16_t v,
                           int n, const uint8_t *alpha);
#else
/* Fixed-point limited-range BT.601. Each product is truncated before
 * summation. The blue slope uses u * (32768 + 282) to fit signed lanes. */
static inline uint8x8x3_t rgb8(uint8x8_t y, uint8x8_t u, uint8x8_t v) {
  int16x8_t y7 = vreinterpretq_s16_u16(vshll_n_u8(y, 7));
  int16x8_t u7 = vreinterpretq_s16_u16(vshll_n_u8(u, 7));
  int16x8_t v7 = vreinterpretq_s16_u16(vshll_n_u8(v, 7));
  int16x8_t light = vqdmulhq_n_s16(y7, 19077);
  int16x8_t red = vsubq_s16(light, vdupq_n_s16(14234));
  int16x8_t green = vaddq_s16(light, vdupq_n_s16(8708));
  int16x8_t blue = vsubq_s16(light, vdupq_n_s16(17685));
  red = vaddq_s16(red, vqdmulhq_n_s16(v7, 26149));
  green = vsubq_s16(green,
                    vaddq_s16(vqdmulhq_n_s16(u7, 6419), vqdmulhq_n_s16(v7, 13320)));
  blue = vqaddq_s16(vaddq_s16(blue, vqdmulhq_n_s16(u7, 282)), u7);
  uint8x8x3_t result;
  result.val[0] = vqshrun_n_s16(red, 6);
  result.val[1] = vqshrun_n_s16(green, 6);
  result.val[2] = vqshrun_n_s16(blue, 6);
  return result;
}

static inline void color16(uint8_t *out, const uint8_t *y, uint8x16_t u, uint8x16_t v,
                           int n, const uint8_t *alpha) {
  uint8x8x3_t a = rgb8(vld1_u8(y), vget_low_u8(u), vget_low_u8(v));
  uint8x8x3_t b = rgb8(vld1_u8(y + 8), vget_high_u8(u), vget_high_u8(v));
  uint8x16x4_t rgba;
  for (int i = 0; i < 3; ++i) rgba.val[i] = vcombine_u8(a.val[i], b.val[i]);
  rgba.val[3] = vdupq_n_u8(255);
  if (alpha) {
    if (n >= 16) rgba.val[3] = vld1q_u8(alpha);
    else memcpy(&rgba.val[3], alpha, (size_t)n);
  }
  if (__builtin_expect(n >= 16, 1)) {
    vst4q_u8(out, rgba);
  } else {
    uint8_t tail[64];
    vst4q_u8(tail, rgba);
    memcpy(out, tail, n * 4);
  }
}

#endif

static void row_pair(const uint8_t *y, int pitch, const uint8_t *u, const uint8_t *v,
                     int uv_step, uint8_t *out, size_t stride, int width, int both,
                     const uint8_t *alpha) {
  const int count = (width + 1) / 2;
  Chroma cu = vertical_mix(u, u + uv_step, count);
  Chroma cv = vertical_mix(v, v + uv_step, count);
  Chroma pu = extend_chroma(cu, 0), pv = extend_chroma(cv, 0);
  for (int x = 0; x < width; x += 16) {
    int t = x / 2 + 8;
    Chroma nu = t < count ? vertical_mix(u + t, u + uv_step + t, count - t)
                          : extend_chroma(cu, 1);
    Chroma nv = t < count ? vertical_mix(v + t, v + uv_step + t, count - t)
                          : extend_chroma(cv, 1);
    color16(out + x * 4, y + x, horizontal_mix(pu.a, cu.a, nu.a),
            horizontal_mix(pv.a, cv.a, nv.a), width - x, alpha ? alpha + x : NULL);
    if (both)
      color16(out + stride + x * 4, y + pitch + x, horizontal_mix(pu.b, cu.b, nu.b),
              horizontal_mix(pv.b, cv.b, nv.b), width - x, alpha ? alpha + width + x : NULL);
    pu = cu;
    pv = cv;
    cu = nu;
    cv = nv;
  }
}

/* Row 16k is paired with row 16k-1, except at the top. */
static inline void color_rows(Planes p, int pitch, uint8_t *out, size_t stride,
                              int width, int height, int start, const uint8_t *alpha) {
  int rows = height - start, half = pitch / 2;
  if (!start) row_pair(p.y, pitch, p.u, p.v, 0, out, stride, width, 0, alpha);
  for (int i = 1; i < 16 && i < rows; i += 2) {
    int uv = (i / 2) * half;
    int both = i + 1 < rows;
    row_pair(p.y + i * pitch, pitch, p.u + uv, p.v + uv, both ? half : 0,
             out + i * stride, stride, width, both, alpha ? alpha + i * width : NULL);
  }
}
#endif
#endif
