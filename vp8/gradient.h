/* Reconstruct a gradient-filtered WebP alpha plane. Pixel (x,y) depends
 * on its left, top and top-left neighbours. Eight pixels with equal x+y
 * are independent, even when the residuals and output share storage. */
#ifndef QUICKWEBP_GRADIENT_H
#define QUICKWEBP_GRADIENT_H
#include <arm_neon.h>
#include <stdint.h>
#include <string.h>

static inline void transpose_mask(uint8x8_t v[8]) {
#if defined(__clang__)
#pragma clang loop unroll(full)
#endif
  for (int i = 0; i < 8; i += 2) {
    uint8x8x2_t t = vtrn_u8(v[i], v[i + 1]);
    v[i] = t.val[0];
    v[i + 1] = t.val[1];
  }
#if defined(__clang__)
#pragma clang loop unroll(full)
#endif
  for (int k = 0; k < 4; k++) {
    int i = k + (k & 2);
    uint16x4x2_t t =
        vtrn_u16(vreinterpret_u16_u8(v[i]), vreinterpret_u16_u8(v[i + 2]));
    v[i] = vreinterpret_u8_u16(t.val[0]);
    v[i + 2] = vreinterpret_u8_u16(t.val[1]);
  }
#if defined(__clang__)
#pragma clang loop unroll(full)
#endif
  for (int i = 0; i < 4; i++) {
    uint32x2x2_t t =
        vtrn_u32(vreinterpret_u32_u8(v[i]), vreinterpret_u32_u8(v[i + 4]));
    v[i] = vreinterpret_u8_u32(t.val[0]);
    v[i + 4] = vreinterpret_u8_u32(t.val[1]);
  }
}

static inline void gradient_edge(const uint8_t* src, uint8_t* dst, int w, int x,
                                 int end) {
  const uint8_t* prev = dst - w;
  int corner = prev[x ? x - 1 : 0], left = x ? dst[x - 1] : corner;
  for (; x < end; ++x) {
    int t = prev[x];
    int v = left + t - corner;
    left = (uint8_t)(src[x] + (v < 0 ? 0 : v > 255 ? 255 : v));
    dst[x] = left;
    corner = t;
  }
}

// Each row in the tile starts one byte earlier than the row above it.
// Transposing the eight rows turns columns into the independent diagonals.
static void gradient_stripe(const uint8_t* src, uint8_t* dst, int w) {
  uint8_t l[8], c[8];
  for (int i = 0; i < 8; i++) {
    gradient_edge(src + i * w, dst + i * w, w, 0, 8 - i);
    l[i] = dst[i * w + 7 - i];
    c[i] = dst[(i - 1) * w + 7 - i];
  }
  uint8x8_t left = vld1_u8(l), corner = vld1_u8(c);
  const int step = w - 1;
  int x;
  for (x = 8; x + 8 <= w; x += 8) {
    uint8x8_t a[8];
    uint8x8_t nz = veor_u8(left, corner);
#if defined(__clang__)
#pragma clang loop unroll(full)
#endif
    for (int i = 0; i < 8; i++) {
      a[i] = vld1_u8(src + x + i * step);
      nz = vorr_u8(nz, a[i]);
    }
    uint8x8_t up = vld1_u8(dst + x - w);
    if (!vget_lane_u64(vreinterpret_u64_u8(nz), 0)) {
      // If left == corner and all residuals vanish, every output is
      // its top neighbour. The leading bytes come from the left edge.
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
#endif
      for (int i = 0; i < 8; i++) {
        up = vext_u8(up, up, 1);
        uint8x8_t top = vext_u8(up, left, 7);
        uint16x8_t sum = vaddw_u8(vsubl_u8(left, corner), top);
        // Clamp the signed prediction, then add the residual modulo 256.
        uint8x8_t pred = vqmovun_s16(vreinterpretq_s16_u16(sum));
        left = a[i] = vadd_u8(pred, a[i]);
        corner = top;
      }
      transpose_mask(a);
    }
#if defined(__clang__)
#pragma clang loop unroll(full)
#endif
    for (int i = 0; i < 8; i++) vst1_u8(dst + x + i * step, a[i]);
  }
  for (int i = 0; i < 8; i++)
    gradient_edge(src + i * w, dst + i * w, w, x - i, w);
}

// Row zero has already been decoded using horizontal prediction.
static void qw_gradient_rows(const uint8_t* src, uint8_t* dst, int w, int h) {
  int y = 1;
  if (w >= 32) {
    for (; y + 8 <= h; y += 8) gradient_stripe(src + y * w, dst + y * w, w);
  }
  for (; y < h; ++y) {
    const uint8_t* in = src + y * w;
    uint8_t* row = dst + y * w;
    const uint8_t* prev = row - w;
    int x = 0;
    for (; x + 8 <= w; x += 8) {
      uint64_t residual;
      memcpy(&residual, in + x, 8);
      if (!residual && (!x || row[x - 1] == prev[x - 1]))
        memcpy(row + x, prev + x, 8);
      else
        gradient_edge(in, row, w, x, x + 8);
    }
    gradient_edge(in, row, w, x, w);
  }
}
#endif
