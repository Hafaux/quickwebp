/* Copyright 2011 Google Inc. All Rights Reserved.
 * Adapted for QuickWebP. See third_party/libwebp/COPYING and PATENTS. */
// The compact preset chooses both partition sizes, considers all four
// chroma predictors and prices the end of each run of coefficients.
#ifndef QUICKWEBP_DENSE_H
#define QUICKWEBP_DENSE_H

// Build all four 8x8 chroma predictions: DC(0), TM(1), V(2), H(3).
ANINL void qchroma4(VP8EncIterator* it) {
  const uint8_t* ul = it->x ? it->u_left : NULL;
  const uint8_t* vl = it->x ? it->v_left : NULL;
  const uint8_t* ut = it->y ? it->uv_top : NULL;
  qchroma(it, 1, 1);
  const uint8x16_t vrow = ut ? vld1q_u8(ut) : vdupq_n_u8(127);
  for (int y = 0; y < 8; ++y) vst1q_u8(it->yuv_p + C8VE8 + y * BPS, vrow);
  if (ul) {
    for (int y = 0; y < 8; ++y)
      vst1q_u8(it->yuv_p + C8HE8 + y * BPS,
               vcombine_u8(vdup_n_u8(ul[y]), vdup_n_u8(vl[y])));
  } else {
    const uint8x16_t hrow = vdupq_n_u8(129);
    for (int y = 0; y < 8; ++y) vst1q_u8(it->yuv_p + C8HE8 + y * BPS, hrow);
  }
}

// Per-zigzag-position distortion weights matching libwebp's kWeightTrellis.
static const uint16_t kZigWeight[16] = {30, 27, 27, 19, 24, 19, 11, 17,
                                        17, 11, 10, 12, 10, 8,  8,  6};

// Cost in 1/256 bits of keeping a final signed one after zero or more
// zeros, relative to ending the block immediately. The first coefficient
// and each position after a nonzero have an end-of-block decision. Zeros
// don't. Use the fixed initial probabilities even on a low-memory replay,
// where the frame's final probabilities have already been written.
static int tail_cost[NUM_TYPES][16][NUM_CTX][16];
static __attribute__((constructor)) void init_tail_costs(void) {
  for (int t = 0; t < NUM_TYPES; ++t) {
    const ProbaArray* prob = VP8CoeffsProba0[t];
    for (int start = 0; start < 16; ++start) {
      for (int ctx = 0; ctx < NUM_CTX; ++ctx) {
        const uint8_t* p = prob[VP8EncBands[start]][ctx];
        int net = VP8BitCost(1, p[0]) - VP8BitCost(0, p[0]);
        for (int n = start; n < 16; ++n) {
          int keep = net + VP8BitCost(1, p[1]) + VP8BitCost(0, p[2]) + 256;
          if (n < 15) keep += VP8BitCost(0, prob[VP8EncBands[n + 1]][1][0]);
          tail_cost[t][start][ctx][n] = keep;
          net += VP8BitCost(0, p[1]);
          p = prob[VP8EncBands[n + 1]][0];
        }
      }
    }
  }
}

// A nibble per coefficient lets one leading-zero count find the last
// nonzero and the preceding context, even with a long gap in between.
ANINL uint64_t level_mask(uint16x8_t a, uint16x8_t b) {
  const uint8x16_t mask = vcombine_u8(vmovn_u16(a), vmovn_u16(b));
  return vget_lane_u64(
      vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(mask), 4)), 0);
}

ANINL int compact_quant(int16_t in[16], int16_t out[16], int ctx0,
                        int coeff_type, const VP8Matrix* restrict mtx,
                        int lambda) {
  const int luma = coeff_type == TYPE_I4_AC || coeff_type == TYPE_I16_AC;
  const int first = (coeff_type == TYPE_I16_AC) ? 1 : 0;
  const uint8x16x2_t raw = {{vreinterpretq_u8_s16(vld1q_s16(in)),
                             vreinterpretq_u8_s16(vld1q_s16(in + 8))}};
  const uint8x16_t zi0 = {0, 1, 2, 3, 8, 9, 16, 17, 10, 11, 4, 5, 6, 7, 12, 13};
  const uint8x16_t zi1 = {18, 19, 24, 25, 26, 27, 20, 21,
                          14, 15, 22, 23, 28, 29, 30, 31};
  const int16x8_t zz0 = vreinterpretq_s16_u8(vqtbl2q_u8(raw, zi0));
  const int16x8_t zz1 = vreinterpretq_s16_u8(vqtbl2q_u8(raw, zi1));
  const uint16x8_t az0 = vreinterpretq_u16_s16(vabsq_s16(zz0));
  const uint16x8_t az1 = vreinterpretq_u16_s16(vabsq_s16(zz1));
  const unsigned qac = mtx->q[1];

  // Adjust the rounding bias by local contrast. Finer quantizers
  // need less suppression, especially at smooth edges.
  const int fine = qac < 20;
  int bias = coeff_type == TYPE_I16_DC ? 128 : fine ? 126 : 122;
  if (luma) {
    const uint16x8_t ac0 = vsetq_lane_u16(0, az0, 0);
    const unsigned ac_sum = vaddlvq_u16(vaddq_u16(ac0, az1));
    bias = fine ? 125 : 108;
    if (ac_sum < 7 * qac) {
      bias = fine ? 126 : 122;
      lambda = (lambda * 9 + 8) >> 4;
    } else if (ac_sum > 15 * qac) {
      bias = fine ? 124 : 108;
      lambda = (lambda * 28 + 8) >> 4;
    }
  }

  const uint16_t iq_dc = mtx->iq[0], iq_ac = mtx->iq[1];
  uint16x8_t viq0 = vdupq_n_u16(iq_ac);
  viq0 = vsetq_lane_u16(first ? 0 : iq_dc, viq0, 0);
  const uint16x8_t viq1 = vdupq_n_u16(iq_ac);
  const uint32x4_t ac_bias = vdupq_n_u32((unsigned)bias << (QFIX - 8));
  const uint32x4_t dc_bias = vsetq_lane_u32(124u << (QFIX - 8), ac_bias, 0);

  const uint32x4_t m0 =
      vmlal_u16(dc_bias, vget_low_u16(az0), vget_low_u16(viq0));
  const uint32x4_t m1 = vmlal_high_u16(ac_bias, az0, viq0);
  const uint32x4_t m2 =
      vmlal_u16(ac_bias, vget_low_u16(az1), vget_low_u16(viq1));
  const uint32x4_t m3 = vmlal_high_u16(ac_bias, az1, viq1);

  uint16x8_t q0 = vshrq_n_u16(
      vminq_u16(vcombine_u16(vshrn_n_u32(m0, 16), vshrn_n_u32(m1, 16)),
                vdupq_n_u16(MAX_LEVEL * 2)),
      1);
  uint16x8_t q1 = vshrq_n_u16(
      vminq_u16(vcombine_u16(vshrn_n_u32(m2, 16), vshrn_n_u32(m3, 16)),
                vdupq_n_u16(MAX_LEVEL * 2)),
      1);

  uint64_t bits = level_mask(vtstq_u16(q0, q0), vtstq_u16(q1, q1));
  if (bits) {
    const uint16x8_t one = vdupq_n_u16(1);
    const uint64_t ones = level_mask(vceqq_u16(q0, one), vceqq_u16(q1, one));
    int last = 15 - (__builtin_clzll(bits) >> 2);
    const int original = last;
    // Only trailing unit magnitudes can be discarded. Everything else
    // stays in vectors, including the signs and the inverse permutation.
    while ((ones >> (4 * last)) & 1) {
      const uint64_t before = bits & ~(UINT64_C(15) << (4 * last));
      const int prev = before ? 15 - (__builtin_clzll(before) >> 2) : -1;
      const int ctx = before ? 2 - (int)((ones >> (4 * prev)) & 1) : ctx0;
      const int start = before ? prev + 1 : first;
      const int savings = tail_cost[coeff_type][start][ctx][last];
      const int step = mtx->q[last != 0];
      const int mag = abs(in[kZigzag[last]]);
      const int weight = coeff_type == TYPE_CHROMA_A ? 16 : kZigWeight[last];
      // The loss of dropping is c*c - (c-step)*(c-step). Retain eight
      // fractional bits of lambda so fine steps don't round up to one.
      const int64_t loss = (int64_t)(2 * mag - step) * step * weight * 4096;
      if (loss >= (int64_t)savings * lambda) break;
      bits = before;
      if (!bits) break;
      last = prev;
    }
    if (bits && last != original) {
      const uint16x8_t lo = {0, 1, 2, 3, 4, 5, 6, 7};
      const uint16x8_t hi = {8, 9, 10, 11, 12, 13, 14, 15};
      q0 = vandq_u16(q0, vcleq_u16(lo, vdupq_n_u16(last)));
      q1 = vandq_u16(q1, vcleq_u16(hi, vdupq_n_u16(last)));
    }
  }
  if (!bits) {
    if (coeff_type == TYPE_I16_AC || coeff_type == TYPE_CHROMA_A)
      memset(in, 0, 16 * sizeof(*in));
    return 0;
  }
  uint16x8_t vq1 = vdupq_n_u16((uint16_t)qac);
  uint16x8_t vq0 = vsetq_lane_u16((uint16_t)mtx->q[0], vq1, 0);
  const int16x8_t s0 = vshrq_n_s16(zz0, 15);
  const int16x8_t s1 = vshrq_n_s16(zz1, 15);
  const int16x8_t c0 = vsubq_s16(veorq_s16(vreinterpretq_s16_u16(q0), s0), s0);
  const int16x8_t c1 = vsubq_s16(veorq_s16(vreinterpretq_s16_u16(q1), s1), s1);
  vst1q_s16(out, c0);
  vst1q_s16(out + 8, c1);

  const int16x8_t dq0 = vmulq_s16(c0, vreinterpretq_s16_u16(vq0));
  const int16x8_t dq1 = vmulq_s16(c1, vreinterpretq_s16_u16(vq1));
  const uint8x16x2_t dqt = {
      {vreinterpretq_u8_s16(dq0), vreinterpretq_u8_s16(dq1)}};
  const uint8x16_t iz0 = {0, 1, 2, 3, 10, 11, 12, 13,
                          4, 5, 8, 9, 14, 15, 24, 25};
  const uint8x16_t iz1 = {6,  7,  16, 17, 22, 23, 26, 27,
                          18, 19, 20, 21, 28, 29, 30, 31};
  vst1q_u8((uint8_t*)in, vqtbl2q_u8(dqt, iz0));
  vst1q_u8((uint8_t*)(in + 8), vqtbl2q_u8(dqt, iz1));
  return 1;
}

typedef struct {
  int lam_y1, lam_y2, lam_uv;
  int lam_i4;
  unsigned l4_m;
  int64_t i4_pen;
} DenseLambda;

static inline DenseLambda dense_lambdas(const VP8SegmentInfo* dqm) {
  const int qy1 = dqm->y1.q[1];
  const int qy2 = dqm->y2.q[1];
  const int quv = dqm->uv.q[1];
  const int strength = qw_min(11, (qy1 + 1) / 2 + 1);
  // At very coarse steps a discarded unit can wipe out a visible color
  // difference. Let the penalty grow linearly there instead of quadratically.
  const int ly1 = qw_min(strength * qy1, 800) * qy1;
  const int ly2 = 2 * qy2 * qy2;
  const int luv = qw_min(qw_min(5, (quv + 3) / 4) * quv, 256) * quv;
  int li4 = (6 * qy1 * qy1 + 64) >> 7;
  if (li4 < 1) li4 = 1;
  unsigned l4m = (unsigned)((5 * qy1 * qy1 + 64) >> 7);
  if (l4m < 4) l4m = 4;
  return (DenseLambda){
      .lam_y1 = ly1,
      .lam_y2 = ly2,
      .lam_uv = luv,
      .lam_i4 = li4,
      .l4_m = l4m,
      .i4_pen = (int64_t)1200 * qy1 * qy1,
  };
}

// Fast NEON quantized RD estimator for a 4x4 DCT block (in registers).
ANINL int64_t score_dct_neon(int16x8_t c0, int16x8_t c1,
                             const VP8Matrix* restrict mtx, int lam_i4,
                             unsigned mcost) {
  const uint16x8_t a0 = vreinterpretq_u16_s16(vabsq_s16(c0));
  const uint16x8_t a1 = vreinterpretq_u16_s16(vabsq_s16(c1));
  const uint16x8_t iq0 = vld1q_u16(mtx->iq);
  const uint16x8_t iq1 = vld1q_u16(mtx->iq + 8);
  const uint16x8_t q0 = vld1q_u16(mtx->q);
  const uint16x8_t q1 = vld1q_u16(mtx->q + 8);
  const uint32x4_t bias = vdupq_n_u32((uint32_t)(0.42 * (1 << QFIX)));
  const uint16x8_t lv0 = vshrq_n_u16(
      vcombine_u16(
          vshrn_n_u32(vmlal_u16(bias, vget_low_u16(a0), vget_low_u16(iq0)), 16),
          vshrn_n_u32(vmlal_high_u16(bias, a0, iq0), 16)),
      1);
  const uint16x8_t lv1 = vshrq_n_u16(
      vcombine_u16(
          vshrn_n_u32(vmlal_u16(bias, vget_low_u16(a1), vget_low_u16(iq1)), 16),
          vshrn_n_u32(vmlal_high_u16(bias, a1, iq1), 16)),
      1);
  const int16x8_t e0 = vreinterpretq_s16_u16(vsubq_u16(a0, vmulq_u16(lv0, q0)));
  const int16x8_t e1 = vreinterpretq_s16_u16(vsubq_u16(a1, vmulq_u16(lv1, q1)));
  int32x4_t sq = vmull_s16(vget_low_s16(e0), vget_low_s16(e0));
  sq = vmlal_high_s16(sq, e0, e0);
  sq = vmlal_s16(sq, vget_low_s16(e1), vget_low_s16(e1));
  sq = vmlal_high_s16(sq, e1, e1);
  const int64_t dist64 = (int64_t)vaddvq_s32(sq) * 64;

  static const uint8_t kBitLut[16] = {0,   56,  80,  98,  112, 126, 134, 146,
                                      152, 158, 162, 174, 178, 182, 186, 196};
  static const uint8_t kPosLut[16] = {0, 1, 5,  6,  2, 4,  7,  12,
                                      3, 8, 11, 13, 9, 10, 14, 15};
  const uint8x16_t lv8 = vcombine_u8(vqmovn_u16(lv0), vqmovn_u16(lv1));
  const uint8x16_t clv = vminq_u8(lv8, vdupq_n_u8(15));
  const uint8x16_t bcost = vqtbl1q_u8(vld1q_u8(kBitLut), clv);
  const uint8x16_t nz = vtstq_u8(lv8, lv8);
  const uint8x16_t zpos = vandq_u8(nz, vld1q_u8(kPosLut));
  const unsigned max_pos = vmaxvq_u8(zpos);
  const unsigned n_nz = vaddvq_u8(vshrq_n_u8(nz, 7));
  unsigned r_bits16 = vaddlvq_u8(bcost);
  if (n_nz)
    r_bits16 += (max_pos + 1 - n_nz) * 14 + 20;
  else
    r_bits16 = 12;
  return dist64 + (int64_t)lam_i4 * ((int)(r_bits16 * 13) + (int)mcost);
}

#ifdef QW_FAST_I4
// Dual 4x4 forward DCT in full 128-bit NEON + register-only RD selection.
ANINL int ftransform4_pick_pair(uint8x16_t pixels, uint8x16_t predA,
                                uint8x16_t predB, const VP8Matrix* restrict mtx,
                                int lam_i4, unsigned mcostA, unsigned mcostB,
                                int16_t out_win[16]) {
  int16x8_t a01 =
      vreinterpretq_s16_u16(vsubl_u8(vget_low_u8(pixels), vget_low_u8(predA)));
  int16x8_t a23 = vreinterpretq_s16_u16(vsubl_high_u8(pixels, predA));
  int16x8_t b01 =
      vreinterpretq_s16_u16(vsubl_u8(vget_low_u8(pixels), vget_low_u8(predB)));
  int16x8_t b23 = vreinterpretq_s16_u16(vsubl_high_u8(pixels, predB));

  int16x8_t r0 = vreinterpretq_s16_s64(
      vtrn1q_s64(vreinterpretq_s64_s16(a01), vreinterpretq_s64_s16(b01)));
  int16x8_t r1 = vreinterpretq_s16_s64(
      vtrn2q_s64(vreinterpretq_s64_s16(a01), vreinterpretq_s64_s16(b01)));
  int16x8_t r2 = vreinterpretq_s16_s64(
      vtrn1q_s64(vreinterpretq_s64_s16(a23), vreinterpretq_s64_s16(b23)));
  int16x8_t r3 = vreinterpretq_s16_s64(
      vtrn2q_s64(vreinterpretq_s64_s16(a23), vreinterpretq_s64_s16(b23)));

  int16x8_t t0 = vtrn1q_s16(r0, r1), t1 = vtrn2q_s16(r0, r1);
  int16x8_t t2 = vtrn1q_s16(r2, r3), t3 = vtrn2q_s16(r2, r3);
  int16x8_t c0 = vreinterpretq_s16_s32(
      vtrn1q_s32(vreinterpretq_s32_s16(t0), vreinterpretq_s32_s16(t2)));
  int16x8_t c1 = vreinterpretq_s16_s32(
      vtrn1q_s32(vreinterpretq_s32_s16(t1), vreinterpretq_s32_s16(t3)));
  int16x8_t c2 = vreinterpretq_s16_s32(
      vtrn2q_s32(vreinterpretq_s32_s16(t0), vreinterpretq_s32_s16(t2)));
  int16x8_t c3 = vreinterpretq_s16_s32(
      vtrn2q_s32(vreinterpretq_s32_s16(t1), vreinterpretq_s32_s16(t3)));

  int16x8_t x0 = vaddq_s16(c0, c3), x1 = vaddq_s16(c1, c2);
  int16x8_t x2 = vsubq_s16(c1, c2), x3 = vsubq_s16(c0, c3);
  r0 = vshlq_n_s16(vaddq_s16(x0, x1), 3);
  r2 = vshlq_n_s16(vsubq_s16(x0, x1), 3);
  r1 = linpair(x2, x3, 5352, 1812, 9);
  r3 = linpair(x3, x2, -5352, 937, 9);

  t0 = vtrn1q_s16(r0, r1);
  t1 = vtrn2q_s16(r0, r1);
  t2 = vtrn1q_s16(r2, r3);
  t3 = vtrn2q_s16(r2, r3);
  c0 = vreinterpretq_s16_s32(
      vtrn1q_s32(vreinterpretq_s32_s16(t0), vreinterpretq_s32_s16(t2)));
  c1 = vreinterpretq_s16_s32(
      vtrn1q_s32(vreinterpretq_s32_s16(t1), vreinterpretq_s32_s16(t3)));
  c2 = vreinterpretq_s16_s32(
      vtrn2q_s32(vreinterpretq_s32_s16(t0), vreinterpretq_s32_s16(t2)));
  c3 = vreinterpretq_s16_s32(
      vtrn2q_s32(vreinterpretq_s32_s16(t1), vreinterpretq_s32_s16(t3)));

  x0 = vaddq_s16(vaddq_s16(c0, c3), vdupq_n_s16(7));
  x1 = vaddq_s16(c1, c2);
  x2 = vsubq_s16(c1, c2);
  x3 = vsubq_s16(c0, c3);
  int16x8_t o0 = vshrq_n_s16(vaddq_s16(x0, x1), 4);
  int16x8_t o2 = vshrq_n_s16(vsubq_s16(x0, x1), 4);
  int16x8_t o1 = vsubq_s16(linpair(x2, x3, 5352, 12000, 16),
                           vreinterpretq_s16_u16(vtstq_s16(x3, x3)));
  int16x8_t o3 = linpair(x3, x2, -5352, 51000, 16);

  const int16x8_t A0 = vcombine_s16(vget_low_s16(o0), vget_low_s16(o1));
  const int16x8_t A1 = vcombine_s16(vget_low_s16(o2), vget_low_s16(o3));
  const int16x8_t B0 = vcombine_s16(vget_high_s16(o0), vget_high_s16(o1));
  const int16x8_t B1 = vcombine_s16(vget_high_s16(o2), vget_high_s16(o3));

  const int64_t sA = score_dct_neon(A0, A1, mtx, lam_i4, mcostA);
  const int64_t sB = score_dct_neon(B0, B1, mtx, lam_i4, mcostB);
  if (sB < sA) {
    vst1q_s16(out_win, B0);
    vst1q_s16(out_win + 8, B1);
    return 1;
  }
  vst1q_s16(out_win, A0);
  vst1q_s16(out_win + 8, A1);
  return 0;
}

ANINL void sse10_neon(uint8x16_t pixels, const uint8x16_t pred[10],
                      uint32_t out[10]) {
  const uint32x4_t z = vdupq_n_u32(0);
#pragma clang loop unroll(full)
  for (int k = 0; k < 8; k += 4) {
    uint8x16_t d0 = vabdq_u8(pixels, pred[k]);
    uint8x16_t d1 = vabdq_u8(pixels, pred[k + 1]);
    uint8x16_t d2 = vabdq_u8(pixels, pred[k + 2]);
    uint8x16_t d3 = vabdq_u8(pixels, pred[k + 3]);
    uint32x4_t s0 = vdotq_u32(z, d0, d0);
    uint32x4_t s1 = vdotq_u32(z, d1, d1);
    uint32x4_t s2 = vdotq_u32(z, d2, d2);
    uint32x4_t s3 = vdotq_u32(z, d3, d3);
    uint32x4_t p01 = vpaddq_u32(s0, s1);
    uint32x4_t p23 = vpaddq_u32(s2, s3);
    vst1q_u32(out + k, vpaddq_u32(p01, p23));
  }
  uint8x16_t d8 = vabdq_u8(pixels, pred[8]);
  uint8x16_t d9 = vabdq_u8(pixels, pred[9]);
  uint32x4_t s8 = vdotq_u32(z, d8, d8);
  uint32x4_t s9 = vdotq_u32(z, d9, d9);
  uint32x4_t p89 = vpaddq_u32(s8, s9);
  uint32x4_t r89 = vpaddq_u32(p89, p89);
  out[8] = vgetq_lane_u32(r89, 0);
  out[9] = vgetq_lane_u32(r89, 1);
}
#endif

static int rebuild_uv_dense(VP8EncIterator* it, VP8ModeScore* rd, uint8_t* out,
                            const DenseLambda* dl, int dc_only,
                            uint16_t clear) {
  const VP8Encoder* enc = it->enc;
  const uint8_t* src = it->yuv_in + U_OFF_ENC;
  const VP8SegmentInfo* dqm = &enc->dqm[it->mb->segment];
  const uint32_t tnz = it->nz[0], lnz = it->nz[-1];
  qchroma4(it);

  int best_uv = 0;
  int64_t best_s = INT64_MAX;
  const int64_t uv_m = (int64_t)dqm->lambda_uv * 2;
  for (int m = 0; !dc_only && m < 4; ++m) {
    const uint8_t* ref = it->yuv_p + VP8UVModeOffsets[m];
    int64_t s =
        (int64_t)block_sse(src, ref, 8) * 256 + uv_m * VP8FixedCostsUV[m];
    if (s < best_s) {
      best_s = s;
      best_uv = m;
    }
  }
  VP8SetIntraUVMode(it, best_uv);
  const uint8_t* ref = it->yuv_p + VP8UVModeOffsets[best_uv];
  if (equal_uv(src, ref)) {
    for (int y = 0; y < 8; ++y)
      vst1q_u8(out + y * BPS, vld1q_u8(src + y * BPS));
    return 0;
  }
  int16_t raw_uv[8][16];
  fw8(src, ref, raw_uv, 1);

  int nz = 0;
  uint8_t top[4] = {(tnz >> 18) & 1, (tnz >> 19) & 1, (tnz >> 22) & 1,
                    (tnz >> 23) & 1};
  uint8_t left[4] = {(lnz >> 17) & 1, (lnz >> 19) & 1, (lnz >> 21) & 1,
                     (lnz >> 23) & 1};
  for (int ch = 0; ch < 2; ++ch) {
    for (int y = 0; y < 2; ++y) {
      for (int x = 0; x < 2; ++x) {
        const int n = ch * 4 + y * 2 + x;
        // One 4x4 chroma block covers a 2x2 square of luma blocks.
        const unsigned mask = 0x33u << (y * 8 + x * 2);
        if ((clear & mask) == mask) {
          top[ch * 2 + x] = left[ch * 2 + y] = 0;
          memset(raw_uv[n], 0, sizeof(raw_uv[n]));
          continue;
        }
        const int ctx = top[ch * 2 + x] + left[ch * 2 + y];
        const int b = compact_quant(raw_uv[n], rd->uv_levels[n], ctx,
                                    TYPE_CHROMA_A, &dqm->uv, dl->lam_uv);
        top[ch * 2 + x] = left[ch * 2 + y] = (uint8_t)b;
        nz |= b << n;
      }
    }
  }
  if (!nz) {
    for (int y = 0; y < 8; ++y)
      vst1q_u8(out + y * BPS, vld1q_u8(ref + y * BPS));
    return 0;
  }
  for (int n = 1; n < 8; n += 4) {
    VP8ITransform(ref + VP8ScanUV[n], raw_uv[n], out + VP8ScanUV[n], 0);
    VP8ITransform(ref + VP8ScanUV[n + 1], raw_uv[n + 1], out + VP8ScanUV[n + 1],
                  1);
  }
  return nz << 16;
}

#ifndef QW_FAST_I4
ANINL int sum4(const uint8_t* p) {
  int sum = 0;
  for (int y = 0; y < 4; y++)
    for (int x = 0; x < 4; x++) sum += p[y * BPS + x];
  return sum;
}
#endif

static void dense_mb(VP8EncIterator* it, VP8ModeScore* rd, int allow_i4,
                     int dc_only, unsigned dc_left, uint16_t clear) {
  const VP8Encoder* enc = it->enc;
  const VP8SegmentInfo* dqm = &enc->dqm[it->mb->segment];
  const DenseLambda dl = dense_lambdas(dqm);
  const uint8_t* src = it->yuv_in + Y_OFF_ENC;
  const uint32_t tnz = it->nz[0], lnz = it->nz[-1];

  VP8MakeLuma16Preds(it);
  int best_i16 = 0;
  int64_t best_i16_sc = INT64_MAX;
  if (dc_only) {
    best_i16 = 0;
    allow_i4 = 0;
  } else if ((!it->x || !it->y) && flat16(src)) {
    best_i16 = it->x ? 2 : 0;
    allow_i4 = 0;
  } else {
    for (int m = 0; m < 4; ++m) {
      const uint8_t* ref = it->yuv_p + VP8I16ModeOffsets[m];
      int64_t s =
          (int64_t)block_sse(src, ref, 16) * 256 + 106 * VP8FixedCostsI16[m];
      if (s < best_i16_sc) {
        best_i16_sc = s;
        best_i16 = m;
        if (s == 106 * VP8FixedCostsI16[0]) break;
      }
    }
  }

  const uint8_t* ref16 = it->yuv_p + VP8I16ModeOffsets[best_i16];
  uint8_t* out16 = it->yuv_out + Y_OFF_ENC;

  if (!dc_only && best_i16_sc == 106 * VP8FixedCostsI16[best_i16]) {
    VP8SetIntra16Mode(it, best_i16);
    for (int y = 0; y < 16; ++y)
      vst1q_u8(out16 + y * BPS, vld1q_u8(src + y * BPS));
    rd->nz = 0;
    rd->nz |=
        rebuild_uv_dense(it, rd, it->yuv_out + U_OFF_ENC, &dl, dc_only, clear);
    VP8SetSkip(it, rd->nz == 0);
    return;
  }

  int use_i4 = 0;
  if (allow_i4 && best_i16_sc > dl.i4_pen) {
    int nz4 = 0;
    int64_t score_i4 = dl.i4_pen;
    uint8_t top[4] = {(tnz >> 12) & 1, (tnz >> 13) & 1, (tnz >> 14) & 1,
                      (tnz >> 15) & 1};
    uint8_t left[4] = {(lnz >> 3) & 1, (lnz >> 7) & 1, (lnz >> 11) & 1,
                       (lnz >> 15) & 1};
    VP8IteratorStartI4(it);
    memset(it->i4_boundary + 37, 0, 3);
    int ok4 = 1;
    do {
      const int i = it->i4;
      const int bx = i & 3, by = i >> 2;
      const uint8_t* bsrc = src + VP8Scan[i];
      const int pw = enc->preds_w;
      const int up = by ? rd->modes_i4[i - 4] : it->preds[bx - pw];
      const int side = bx ? rd->modes_i4[i - 1] : it->preds[by * pw - 1];
      const uint16_t* costs = VP8FixedCostsI4[up][side];
      const int cheap = optmode[up][side];
      if (clear & (1u << i)) {
        // Hidden pixels still supply prediction edges to visible neighbors.
        // Recreate the cheapest predictor with zero coefficients.
        rd->modes_i4[i] = cheap;
        top[bx] = left[by] = 0;
        score_i4 += 11 * costs[cheap];
#ifdef QW_FAST_I4
        uint8x16_t pred[10];
        predict4(it->i4_top, pred);
        advance4(it, pred[cheap]);
#else
        MakeIntra4Preds(it);
        VP8Copy4x4(it->yuv_p + VP8I4ModeOffsets[cheap], out16 + VP8Scan[i]);
#endif
        continue;
      }
      uint32_t errors[10];
#ifdef QW_FAST_I4
      uint8x16_t pred[10];
      predict4(it->i4_top, pred);
      const uint8x16_t pixels = Load4x4_NEON(bsrc);
      sse10_neon(pixels, pred, errors);
      const int sum = vaddlvq_u8(pixels);
#else
      MakeIntra4Preds(it);
      const int sum = sum4(bsrc);
#endif
      int best = 0;
      unsigned least = UINT32_MAX;
      // Removing three quarters of the DC energy makes a uniform
      // offset cheaper than an equally large error spread across AC.
      // By Cauchy-Schwarz, the squared sum is at most 16 times the SSE.
#pragma clang loop unroll(full)
      for (int m = 0; m < 10; ++m) {
#ifdef QW_FAST_I4
        const int delta = sum - (int)vaddlvq_u8(pred[m]);
#else
        const uint8_t* ref = it->yuv_p + VP8I4ModeOffsets[m];
        errors[m] = VP8SSE4x4(bsrc, ref);
        const int delta = sum - sum4(ref);
#endif
        const unsigned sc =
            errors[m] * 256u - 12u * delta * delta + dl.l4_m * costs[m];
        if (sc < least) {
          least = sc;
          best = m;
        }
      }
      score_i4 += least - dl.l4_m * costs[best] + 11u * costs[best];
      if (score_i4 >= best_i16_sc) {
        ok4 = 0;
        break;
      }
      int16_t tmp[16];
#ifdef QW_FAST_I4
      if (cheap != best) {
        if (ftransform4_pick_pair(pixels, pred[best], pred[cheap], &dqm->y1,
                                  dl.lam_i4, costs[best], costs[cheap], tmp))
          best = cheap;
      } else if (errors[best]) {
        ftransform4_reg(pixels, pred[best], tmp);
      }
#else
      VP8FTransform(bsrc, it->yuv_p + VP8I4ModeOffsets[best], tmp);
      if (cheap != best) {
        int16_t alt[16];
        VP8FTransform(bsrc, it->yuv_p + VP8I4ModeOffsets[cheap], alt);
        const int64_t a = score_dct_neon(vld1q_s16(tmp), vld1q_s16(tmp + 8),
                                         &dqm->y1, dl.lam_i4, costs[best]);
        const int64_t b = score_dct_neon(vld1q_s16(alt), vld1q_s16(alt + 8),
                                         &dqm->y1, dl.lam_i4, costs[cheap]);
        if (b < a) {
          best = cheap;
          memcpy(tmp, alt, sizeof(tmp));
        }
      }
#endif
      rd->modes_i4[i] = (uint8_t)best;
      const int ctx = top[bx] + left[by];
      const int nz =
          errors[best] && compact_quant(tmp, rd->y_ac_levels[i], ctx,
                                        TYPE_I4_AC, &dqm->y1, dl.lam_y1);
      nz4 |= nz << i;
      top[bx] = left[by] = (uint8_t)nz;
#ifdef QW_FAST_I4
      advance4(it, nz ? reconstruct4(pred[best], tmp) : pred[best]);
    } while (it->i4 < 16);
#else
      const uint8_t* ref = it->yuv_p + VP8I4ModeOffsets[best];
      uint8_t* dst = out16 + VP8Scan[i];
      if (nz)
        VP8ITransform(ref, tmp, dst, 0);
      else
        VP8Copy4x4(ref, dst);
    } while (VP8IteratorRotateI4(it, out16));
#endif
    if (ok4) {
      use_i4 = 1;
      VP8SetIntra4Mode(it, rd->modes_i4);
      rd->nz = nz4;
    }
  }

  if (!use_i4) {
    int16_t tmp16[16][16], dc16[16];
    fw8(src, ref16, tmp16, 0);
    fw8(src + 8 * BPS, ref16 + 8 * BPS, tmp16 + 8, 0);
    VP8FTransformWHT(tmp16[0], dc16);
    const int y2_ctx = ((tnz >> 24) & 1) + (int)(dc_left & 1);
    int nz16 = compact_quant(dc16, rd->y_dc_levels, y2_ctx, TYPE_I16_DC,
                             &dqm->y2, dl.lam_y2)
               << 24;
    uint8_t top[4] = {(tnz >> 12) & 1, (tnz >> 13) & 1, (tnz >> 14) & 1,
                      (tnz >> 15) & 1};
    uint8_t left[4] = {(lnz >> 3) & 1, (lnz >> 7) & 1, (lnz >> 11) & 1,
                       (lnz >> 15) & 1};
    for (int y = 0, n = 0; y < 4; ++y) {
      for (int x = 0; x < 4; ++x, ++n) {
        tmp16[n][0] = 0;
        const int ctx = top[x] + left[y];
        const int b = compact_quant(tmp16[n], rd->y_ac_levels[n], ctx,
                                    TYPE_I16_AC, &dqm->y1, dl.lam_y1);
        top[x] = left[y] = (uint8_t)b;
        nz16 |= b << n;
      }
    }
    VP8SetIntra16Mode(it, best_i16);
    if (!nz16) {
      for (int y = 0; y < 16; ++y)
        vst1q_u8(out16 + y * BPS, vld1q_u8(ref16 + y * BPS));
    } else {
      if (nz16 >> 24) VP8TransformWHT(dc16, tmp16[0]);
      for (int n = 3; n < 12; n += 4)
        VP8ITransform(ref16 + VP8Scan[n], tmp16[n], out16 + VP8Scan[n], 0);
      for (int n = 12; n < 16; n += 2)
        VP8ITransform(ref16 + VP8Scan[n], tmp16[n], out16 + VP8Scan[n], 1);
    }
    rd->nz = nz16;
  }

  rd->nz |=
      rebuild_uv_dense(it, rd, it->yuv_out + U_OFF_ENC, &dl, dc_only, clear);
  VP8SetSkip(it, rd->nz == 0);
}

#endif  // QUICKWEBP_DENSE_H
