/* Copyright 2010 Google Inc. All Rights Reserved.
 * Adapted for QuickWebP. See third_party/libwebp/COPYING and PATENTS. */
// Complex VP8 in-loop filter. Process 16 edges at once, either a full
// luma line or the eight U and eight V samples in one register.
#include <arm_neon.h>
#define FI static inline __attribute__((always_inline))
typedef uint8x16_t Col;
typedef int8x16_t Step;
FI Step sdelta(Col a, Col b) {
  Col sign = vdupq_n_u8(128);
  return vqsubq_s8(vreinterpretq_s8_u8(veorq_u8(a, sign)),
                   vreinterpretq_s8_u8(veorq_u8(b, sign)));
}
FI Step scaled(Step delta, int k) {
  int16x8_t c = vdupq_n_s16(63);
  return vcombine_s8(
      vshrn_n_s16(vmlal_s8(c, vget_low_s8(delta), vdup_n_s8(k)), 7),
      vshrn_n_s16(vmlal_high_s8(c, delta, vdupq_n_s8(k)), 7));
}
// x holds p3 p2 p1 p0 | q0 q1 q2 q3. Mirror symmetry at the two
// center pairs forces both correction terms to zero on every lane.
FI int edge(Col* x, int limit, int inner, int h, int strong) {
  if (!vmaxvq_u8(vorrq_u8(veorq_u8(x[2], x[5]), veorq_u8(x[3], x[4]))))
    return 0;
  Col near = vmaxq_u8(vabdq_u8(x[2], x[3]), vabdq_u8(x[4], x[5]));
  Col far = vmaxq_u8(vmaxq_u8(vabdq_u8(x[0], x[1]), vabdq_u8(x[1], x[2])),
                     vmaxq_u8(vabdq_u8(x[5], x[6]), vabdq_u8(x[6], x[7])));
  Col ok = vcleq_u8(vmaxq_u8(far, near), vdupq_n_u8(inner));
  // floor((4*abs(p0-q0)+abs(p1-q1))/2) <= limit. The largest limit
  // is 3*63+4, so saturating larger sums at 255 preserves every decision.
  Col test = vqaddq_u8(vqshlq_n_u8(vabdq_u8(x[3], x[4]), 1),
                       vshrq_n_u8(vabdq_u8(x[2], x[5]), 1));
  ok = vandq_u8(ok, vcleq_u8(test, vdupq_n_u8(limit)));
  Col hev = vcgtq_u8(near, vdupq_n_u8(h));
  Step d = sdelta(x[4], x[3]), bias = sdelta(x[2], x[5]);
  if (!strong) bias = vandq_s8(bias, vreinterpretq_s8_u8(hev));
  // Clipping after each addition works because all three addends have
  // the same sign. The high-variance lanes always use the two-tap rule.
  Step v = vqaddq_s8(vqaddq_s8(vqaddq_s8(bias, d), d), d);
  v = vandq_s8(v, vreinterpretq_s8_u8(ok));

  Step p = vshrq_n_s8(vqaddq_s8(v, vdupq_n_s8(3)), 3);
  Step q = vshrq_n_s8(vqaddq_s8(v, vdupq_n_s8(4)), 3);
  Step s;
  if (strong) {
    Step a = vbicq_s8(v, vreinterpretq_s8_u8(hev)), a1 = scaled(a, 27),
         a3 = scaled(a, 9);
    s = scaled(a, 18);
    p = vbslq_s8(hev, p, a1);
    q = vbslq_s8(hev, q, a1);
    x[1] = vsqaddq_u8(x[1], a3);
    x[6] = vsqaddq_u8(x[6], vnegq_s8(a3));
  } else
    s = vbicq_s8(vrshrq_n_s8(q, 1), vreinterpretq_s8_u8(hev));
  x[2] = vsqaddq_u8(x[2], s);
  x[5] = vsqaddq_u8(x[5], vnegq_s8(s));
  x[3] = vsqaddq_u8(x[3], p);
  x[4] = vsqaddq_u8(x[4], vnegq_s8(q));
  return 1;
}
// Transpose two 8x8 byte blocks side by side, in either direction.
FI void tr8(Col x[8]) {
#pragma clang loop unroll(full)
  for (int j = 0; j < 8; j += 2) {
    uint8x16x2_t t = vtrnq_u8(x[j], x[j + 1]);
    x[j] = t.val[0];
    x[j + 1] = t.val[1];
  }
#pragma clang loop unroll(full)
  for (int k = 0; k < 4; k++) {
    int j = k + (k & 2);
    uint16x8x2_t t =
        vtrnq_u16(vreinterpretq_u16_u8(x[j]), vreinterpretq_u16_u8(x[j + 2]));
    x[j] = vreinterpretq_u8_u16(t.val[0]);
    x[j + 2] = vreinterpretq_u8_u16(t.val[1]);
  }
#pragma clang loop unroll(full)
  for (int j = 0; j < 4; j++) {
    uint32x4x2_t t =
        vtrnq_u32(vreinterpretq_u32_u8(x[j]), vreinterpretq_u32_u8(x[j + 4]));
    x[j] = vreinterpretq_u8_u32(t.val[0]);
    x[j + 4] = vreinterpretq_u8_u32(t.val[1]);
  }
}
// Outer edges are centered on the caller's pointer. Inner edges are
// four samples into the block. The two planes must remain disjoint.
FI void filter8(uint8_t* restrict u, uint8_t* restrict v, int stride, int limit,
                int inner, int h, int horizontal, int strong) {
  Col y[8];
#pragma clang loop unroll(full)
  for (int i = 0; i < 8; i++) {
    int j = (i - (strong && !horizontal ? 4 : 0)) * stride -
            (strong && horizontal ? 4 : 0);
    y[i] = vcombine_u8(vld1_u8(u + j), vld1_u8(v + j));
  }
  if (horizontal) tr8(y);
  if (!edge(y, limit, inner, h, strong)) return;
  if (horizontal) tr8(y);
#pragma clang loop unroll(full)
  for (int i = 0; i < 8; i++) {
    if (horizontal || (i >= (strong ? 1 : 2) && i <= (strong ? 6 : 5))) {
      int j = (i - (strong && !horizontal ? 4 : 0)) * stride -
              (strong && horizontal ? 4 : 0);
      vst1_u8(u + j, vget_low_u8(y[i]));
      vst1_u8(v + j, vget_high_u8(y[i]));
    }
  }
}
FI void filter16(uint8_t* u, int stride, int limit, int inner, int h,
                 int horizontal, int strong) {
  if (horizontal && strong) {
    filter8(u, u + 8 * stride, stride, limit, inner, h, 1, 1);
    return;
  }
  int count = strong ? 8 : 16;
  Col y[16];
#pragma clang loop unroll(full)
  for (int i = 0; i < count; i++) {
    if (horizontal) {
      int j = (i >> 3) * 8 + (i & 7) * stride;
      y[i] = vcombine_u8(vld1_u8(u + j), vld1_u8(u + j + 8 * stride));
    } else
      y[i] = vld1q_u8(u + (i - (strong ? 4 : 0)) * stride);
  }
  if (horizontal) {
    tr8(y);
    tr8(y + 8);
  }
  // Keep all three internal boundaries in registers in block order.
  // A later boundary depends on samples changed by the previous one.
  int done = edge(y, limit, inner, h, strong);
  if (!strong) {
    done |= edge(y + 4, limit, inner, h, 0);
    done |= edge(y + 8, limit, inner, h, 0);
  }
  if (!done) return;
  if (horizontal) {
    tr8(y);
    tr8(y + 8);
  }
#pragma clang loop unroll(full)
  for (int i = 0; i < count; i++) {
    if (horizontal) {
      int j = (i >> 3) * 8 + (i & 7) * stride;
      vst1_u8(u + j, vget_low_u8(y[i]));
      vst1_u8(u + j + 8 * stride, vget_high_u8(y[i]));
    } else if (i >= (strong ? 1 : 2) && i < count - (strong ? 1 : 2))
      vst1q_u8(u + (i - (strong ? 4 : 0)) * stride, y[i]);
  }
}
#undef FI
// Redirect the eight complex-filter calls in frame_dec.c. Simple filters
// continue through the upstream platform dispatch.
#define VP8HFilter16(...) filter16(__VA_ARGS__, 1, 1)
#define VP8VFilter16(...) filter16(__VA_ARGS__, 0, 1)
#define VP8HFilter16i(...) filter16(__VA_ARGS__, 1, 0)
#define VP8VFilter16i(...) filter16(__VA_ARGS__, 0, 0)
#define VP8HFilter8(...) filter8(__VA_ARGS__, 1, 1)
#define VP8VFilter8(...) filter8(__VA_ARGS__, 0, 1)
#define VP8HFilter8i(...) filter8(__VA_ARGS__, 1, 0)
#define VP8VFilter8i(...) filter8(__VA_ARGS__, 0, 0)