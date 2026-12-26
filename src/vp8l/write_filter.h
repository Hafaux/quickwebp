/* SPDX-License-Identifier: Apache-2.0 */
/* Spatial prediction and colour decorrelation in RGBA byte order. */
#ifndef QUICKWEBP_WRITE_FILTER_H
#define QUICKWEBP_WRITE_FILTER_H
#include <arm_neon.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static inline uint32_t read_pixel(const uint8_t *p) {
  uint32_t x;
  memcpy(&x, p, 4);
  return x;
}

static inline uint8x16_t subtract_green(uint8x16_t p) {
#if defined(__SSE2__) && !defined(__SSSE3__)
  uint32x4_t green = vandq_u32(vshrq_n_u32(vreinterpretq_u32_u8(p), 8), vdupq_n_u32(255));
  return vsubq_u8(p, vreinterpretq_u8_u32(vorrq_u32(green, vshlq_n_u32(green, 16))));
#else
  static const uint8_t indices[16] = {1, 16, 1, 16, 5,  16, 5,  16,
                                      9, 16, 9, 16, 13, 16, 13, 16};
  return vsubq_u8(p, vqtbl1q_u8(p, vld1q_u8(indices)));
#endif
}

static inline uint32x4_t sad(uint8x16_t x, uint8x16_t y) {
#if defined(__ARM_FEATURE_DOTPROD)
  return vdotq_u32(vdupq_n_u32(0), vabdq_u8(x, y), vdupq_n_u8(1));
#else
  return vpaddlq_u16(vpaddlq_u8(vabdq_u8(x, y)));
#endif
}

static inline uint8x16_t choose(uint8x16_t a, uint8x16_t b, uint8x16_t corner) {
  uint32x4_t left = vcgtq_u32(sad(a, corner), sad(b, corner));
  return vbslq_u8(vreinterpretq_u8_u32(left), a, b);
}

static inline uint32_t minus_pixel(uint32_t p, uint32_t q) {
  uint32_t rb = ((p & 0x00ff00ffu) | 0x01000100u) - (q & 0x00ff00ffu);
  uint32_t ga = ((p >> 8) | 0x01000100u) & 0x01ff01ffu;
  ga -= (q >> 8) & 0x00ff00ffu;
  return (rb & 0x00ff00ffu) | ((ga & 0x00ff00ffu) << 8);
}

static inline uint32_t decorrelate(uint32_t p) {
  return minus_pixel(p, ((p >> 8) & 255) * 0x10001u);
}

static inline int gap(uint32_t a, uint32_t b) {
  int sum = 0;
  for (int i = 0; i < 32; i += 8) sum += abs((int)((a >> i) & 255) - (int)((b >> i) & 255));
  return sum;
}

/* Mode 11's distance comparison changes if the subtract-green transform
 * precedes prediction. Distinguish the opposite order internally. */
enum { SELECT_RGB = 14 };

typedef uint32_t WritePixels(const uint8_t *, int, size_t, int, int, uint32_t *, int);
#ifdef QUICKWEBP_X86_DISPATCH
#include "platform/x86/dispatch.h"

WritePixels qw_write_pixels_base, qw_write_pixels_sse41, qw_write_pixels_avx2;
#endif

#if !defined(QUICKWEBP_X86_DISPATCH) || defined(QW_WRITE_PIXELS)
/* Return the bitwise union of the residuals. Planes that are zero across a
 * whole strip can skip both histogramming and entropy coding. */
static inline uint32_t filter_pixels(const uint8_t *rgba, int width, size_t stride, int first,
                                     int last, uint32_t *residual, int mode) {
  uint32_t seen = 0;
  uint8x16_t mask = vdupq_n_u8(0);
  for (int y = first; y < last; y++) {
    const uint8_t *p = rgba + (size_t)y * stride;
    const uint8_t *t = y ? p - stride : p;
    uint32_t *line = residual + y * width;
    uint32_t base = y ? decorrelate(read_pixel(t)) : 0xff000000u;
    line[0] = minus_pixel(decorrelate(read_pixel(p)), base);
    seen |= line[0];
    int x = 1;
#ifdef WRITE_WIDE
    x = filter_wide(p, t, line, y, width, mode, &seen);
#endif
    if (!y || mode == 1 || mode == 2) {
      const uint8_t *ref = !y || mode == 1 ? p : t + 4;
      for (; x + 4 <= width; x += 4) {
        uint8x16_t v = vsubq_u8(vld1q_u8(p + 4 * x), vld1q_u8(ref + 4 * x - 4));
        v = subtract_green(v);
        mask = vorrq_u8(mask, v);
        vst1q_u32(line + x, vreinterpretq_u32_u8(v));
      }
    } else if (mode == 7) {
      for (; x + 4 <= width; x += 4) {
        uint8x16_t l = vld1q_u8(p + 4 * x - 4);
        uint8x16_t u = vld1q_u8(t + 4 * x);
        uint8x16_t v = vsubq_u8(vld1q_u8(p + 4 * x), vhaddq_u8(l, u));
        v = subtract_green(v);
        mask = vorrq_u8(mask, v);
        vst1q_u32(line + x, vreinterpretq_u32_u8(v));
      }
    } else if (mode == SELECT_RGB) {
      for (; x + 4 <= width; x += 4) {
        uint8x16_t l = vld1q_u8(p + 4 * x - 4), u = vld1q_u8(t + 4 * x);
        uint8x16_t d = vld1q_u8(t + 4 * x - 4);
        uint8x16_t v = vsubq_u8(vld1q_u8(p + 4 * x), choose(l, u, d));
        v = subtract_green(v);
        mask = vorrq_u8(mask, v);
        vst1q_u32(line + x, vreinterpretq_u32_u8(v));
      }
    } else {
      uint8x16_t ll =
          vreinterpretq_u8_u32(vdupq_n_u32(decorrelate(read_pixel(p + 4 * x - 4))));
      uint8x16_t uu =
          vreinterpretq_u8_u32(vdupq_n_u32(decorrelate(read_pixel(t + 4 * x - 4))));
      for (; x + 4 <= width; x += 4) {
        uint8x16_t c = subtract_green(vld1q_u8(p + 4 * x));
        uint8x16_t l = vextq_u8(ll, c, 12);
        uint8x16_t u = subtract_green(vld1q_u8(t + 4 * x));
        uint8x16_t d = vextq_u8(uu, u, 12);
        ll = c;
        uu = u;
        uint8x16_t v = vsubq_u8(c, choose(l, u, d));
        mask = vorrq_u8(mask, v);
        vst1q_u32(line + x, vreinterpretq_u32_u8(v));
      }
    }

    for (; x < width; x++) {
      uint32_t c = read_pixel(p + 4 * x);
      uint32_t l = read_pixel(p + 4 * x - 4);
      uint32_t u = read_pixel(t + 4 * x);
      uint32_t d = read_pixel(t + 4 * x - 4);
      uint32_t pred;
      if (!y || mode == 1)
        pred = l;
      else if (mode == 2)
        pred = u;
      else if (mode == 7)
        pred = (l & u) + (((l ^ u) & 0xfefefefeu) >> 1);
      else if (mode == SELECT_RGB)
        pred = gap(l, d) > gap(u, d) ? l : u;
      else
        pred =
            gap(decorrelate(l), decorrelate(d)) > gap(decorrelate(u), decorrelate(d)) ? l : u;
      line[x] = decorrelate(minus_pixel(c, pred));
      seen |= line[x];
    }
  }
  uint32x4_t lanes = vreinterpretq_u32_u8(mask);
  uint32x2_t pairs = vorr_u32(vget_low_u32(lanes), vget_high_u32(lanes));
  return seen | vget_lane_u32(pairs, 0) | vget_lane_u32(pairs, 1);
}

#endif

#ifndef QW_WRITE_PIXELS
/* filter_pixels() for this processor. */
static inline WritePixels *pixel_kernel(void) {
#ifdef QUICKWEBP_X86_DISPATCH
  static WritePixels *const filters[] = {qw_write_pixels_base, qw_write_pixels_sse41,
                                         qw_write_pixels_avx2};
  return filters[qw_x86_level()];
#else
  return filter_pixels;
#endif
}
#endif
#endif
