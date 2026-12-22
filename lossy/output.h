/* Copyright 2011 Google Inc. All Rights Reserved.
 * Adapted for QuickWebP. See third_party/libwebp/COPYING and PATENTS. */
#include "src/dsp/yuv.h"
typedef struct {
  uint8x16_t a, b;
} Column;
typedef struct {
  uint8x8_t r, g, b;
} Triple;

// Four adjacent chroma values contribute with weights 9, 3, 3, 1.
// Averaging the diagonal sums with rounding is exact for all byte inputs.
QI Column interpolate(const uint8_t* t, const uint8_t* b) {
  uint8x8_t a0 = vld1_u8(t), a1 = vld1_u8(t + 1), b0 = vld1_u8(b),
            b1 = vld1_u8(b + 1);
  uint16x8_t x = vaddl_u8(a0, b1), y = vaddl_u8(a1, b0), z = vaddq_u16(x, y);
  uint8x8_t s = vshrn_n_u16(vaddq_u16(z, vshlq_n_u16(x, 1)), 3);
  uint8x8_t u = vshrn_n_u16(vaddq_u16(z, vshlq_n_u16(y, 1)), 3);
  uint8x8x2_t t0 = vzip_u8(vrhadd_u8(a0, u), vrhadd_u8(a1, s));
  uint8x8x2_t t1 = vzip_u8(vrhadd_u8(b0, s), vrhadd_u8(b1, u));
  return (Column){vcombine_u8(t0.val[0], t0.val[1]),
                  vcombine_u8(t1.val[0], t1.val[1])};
}

QI Triple rgb8(uint8x8_t y, uint8x8_t u, uint8x8_t v) {
  const int16x8_t yy = vreinterpretq_s16_u16(vshll_n_u8(y, 7));
  const int16x8_t uu = vreinterpretq_s16_u16(vshll_n_u8(u, 7));
  const int16x8_t vv = vreinterpretq_s16_u16(vshll_n_u8(v, 7));
  const int16x8_t l = vqdmulhq_n_s16(yy, 19077);
  const int16x8_t r =
      vaddq_s16(vaddq_s16(l, vdupq_n_s16(-14234)), vqdmulhq_n_s16(vv, 26149));
  const int16x8_t g =
      vsubq_s16(vaddq_s16(l, vdupq_n_s16(8708)),
                vaddq_s16(vqdmulhq_n_s16(uu, 6419), vqdmulhq_n_s16(vv, 13320)));
  const int16x8_t b = vqaddq_s16(
      vaddq_s16(vaddq_s16(l, vdupq_n_s16(-17685)), vqdmulhq_n_s16(uu, 282)),
      uu);
  return (Triple){vqshrun_n_s16(r, 6), vqshrun_n_s16(g, 6),
                  vqshrun_n_s16(b, 6)};
}

QI void rgb16(const uint8_t* y, uint8x16_t u, uint8x16_t v, uint8_t* dst,
              const uint8_t* mask) {
  const Triple a = rgb8(vld1_u8(y), vget_low_u8(u), vget_low_u8(v));
  const Triple b = rgb8(vld1_u8(y + 8), vget_high_u8(u), vget_high_u8(v));
  const uint8x16x4_t rgba = {{vcombine_u8(a.r, b.r), vcombine_u8(a.g, b.g),
                              vcombine_u8(a.b, b.b),
                              mask ? vld1q_u8(mask) : vdupq_n_u8(255)}};
  vst4q_u8(dst, rgba);
}

QI void qedge(const uint8_t* y0, const uint8_t* y1, const uint8_t* u0,
              const uint8_t* v0, const uint8_t* u1, const uint8_t* v1,
              uint8_t* out0, uint8_t* out1, int x, int w, const uint8_t* mask) {
  const int i = x >> 1;
  VP8YuvToRgba(y0[x], (3 * u0[i] + u1[i] + 2) >> 2,
               (3 * v0[i] + v1[i] + 2) >> 2, out0 + 4 * x);
  if (y1)
    VP8YuvToRgba(y1[x], (3 * u1[i] + u0[i] + 2) >> 2,
                 (3 * v1[i] + v0[i] + 2) >> 2, out1 + 4 * x);
  if (mask) {
    out0[4 * x + 3] = mask[x];
    if (y1) out1[4 * x + 3] = mask[w + x];
  }
}
QI void qpair(const uint8_t* y0, const uint8_t* y1, const uint8_t* u0,
              const uint8_t* v0, const uint8_t* u1, const uint8_t* v1,
              uint8_t* out0, uint8_t* out1, int w, const uint8_t* mask) {
  qedge(y0, y1, u0, v0, u1, v1, out0, out1, 0, w, mask);
  // All vector pairs start on odd x. Recompute up to 15 interior
  // pixels so the final load ends inside the visible image.
  const int last = ((w - 17) & ~1) + 1;
  for (int x = 1;;) {
    int i = x >> 1;
    const Column u = interpolate(u0 + i, u1 + i),
                 v = interpolate(v0 + i, v1 + i);
    rgb16(y0 + x, u.a, v.a, out0 + x * 4, mask ? mask + x : NULL);
    if (y1) rgb16(y1 + x, u.b, v.b, out1 + x * 4, mask ? mask + w + x : NULL);
    if (x == last) break;
    x = qw_min(x + 16, last);
  }
  if (!(w & 1)) qedge(y0, y1, u0, v0, u1, v1, out0, out1, w - 1, w, mask);
}
typedef struct {
  WebPDecParams params;
  _Atomic(const uint8_t*) ready;
  // The writer fills alpha as soon as the mask is published. Only the
  // prefix rendered before publication needs a separate pass after join.
  int deferred;
} QPixelOutput;
static int q_emit(const VP8Io* const io, WebPDecParams* const p) {
  int num_lines_out = io->mb_h;  // a priori guess
  const WebPRGBABuffer* const buf = &p->output->u.RGBA;
  uint8_t* dst = buf->rgba + (ptrdiff_t)io->mb_y * buf->stride;

  const uint8_t* cur_y = io->y;
  const uint8_t* cur_u = io->u;
  const uint8_t* cur_v = io->v;
  const uint8_t* top_u = p->tmp_u;
  const uint8_t* top_v = p->tmp_v;
  int y = io->mb_y;
  const int y_end = io->mb_y + io->mb_h;
  const int mb_w = io->mb_w;
  const int uv_w = (mb_w + 1) / 2;

  QPixelOutput* output = (QPixelOutput*)p;
  const uint8_t* mask =
      atomic_load_explicit(&output->ready, memory_order_acquire);
  if (mask && output->deferred > y) output->deferred = y - (y != 0);

  if (y == 0) {
    // First line is special cased. We mirror the u/v samples at boundary.
    qpair(cur_y, NULL, cur_u, cur_v, cur_u, cur_v, dst, NULL, mb_w, mask);
  } else {
    // We can finish the left-over line from previous call.
    qpair(p->tmp_y, cur_y, top_u, top_v, cur_u, cur_v, dst - buf->stride, dst,
          mb_w, mask ? mask + (y - 1) * mb_w : NULL);
    ++num_lines_out;
  }
  // Each interior pair straddles the chroma sample boundary.
  for (; y + 2 < y_end; y += 2) {
    top_u = cur_u;
    top_v = cur_v;
    cur_u += io->uv_stride;
    cur_v += io->uv_stride;
    dst += (ptrdiff_t)2 * buf->stride;
    cur_y += 2 * io->y_stride;
    qpair(cur_y - io->y_stride, cur_y, top_u, top_v, cur_u, cur_v,
          dst - buf->stride, dst, mb_w, mask ? mask + (y + 1) * mb_w : NULL);
  }
  // The final luma sample is needed only for a complete row pair.
  if (y + 1 < y_end) cur_y += io->y_stride;
  if (io->crop_top + y_end < io->crop_bottom) {
    // Save the unfinished samples for next call (as we're not done yet).
    memcpy(p->tmp_y, cur_y, mb_w * sizeof(*p->tmp_y));
    memcpy(p->tmp_u, cur_u, uv_w * sizeof(*p->tmp_u));
    memcpy(p->tmp_v, cur_v, uv_w * sizeof(*p->tmp_v));
    // The fancy upsampler leaves a row unfinished behind
    // (except for the very last row)
    num_lines_out--;
  } else {
    // Process the very last row of even-sized picture
    if (!(y_end & 1)) {
      qpair(cur_y, NULL, cur_u, cur_v, cur_u, cur_v, dst + buf->stride, NULL,
            mb_w, mask ? mask + (y + 1) * mb_w : NULL);
    }
  }
  return num_lines_out;
}
