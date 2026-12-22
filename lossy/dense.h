/* Copyright 2011 Google Inc. All Rights Reserved.
 * Adapted for QuickWebP. See third_party/libwebp/COPYING and PATENTS. */
// Opt-in compact lossy mode ("lossy-compact"):
// - Uses the exact same VP8 quality->quantizer mapping, segmentation, and
//   in-loop filter strengths as the default lossy mode.
// - Selects among all 4 UV modes and top I4 spatial + cheapest-header modes
//   using a vectorized dual-block 4x4 DCT & quantized RD estimator.
// - Applies NEON bitmask-filtered exact RDOQ (refining only rounded-up
//   coefficients via hardware ctz bitscan, with contrast-adaptive lambda and
//   exact backward EOB tail truncation) on Y1, Y2, and UV.

#ifndef QUICKWEBP_DENSE_H
#define QUICKWEBP_DENSE_H

// Fast interior MB import directly into yuv_in (skips VP8IteratorImport
// boundary branches on interior macroblocks; bit-identical to libwebp).
ANINL void import_interior_mb(VP8EncIterator* restrict it) {
  const WebPPicture* pic = it->enc->pic;
  const int x = it->x, y = it->y;
  if (x > 0 && y > 0 && (x + 1) * 16 <= pic->width &&
      (y + 1) * 16 <= pic->height) {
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
      vst1q_u8(uvd + j * BPS,
               vcombine_u8(vld1_u8(usrc + j * uvs), vld1_u8(vsrc + j * uvs)));
      vst1q_u8(uvd + (j + 1) * BPS, vcombine_u8(vld1_u8(usrc + (j + 1) * uvs),
                                                vld1_u8(vsrc + (j + 1) * uvs)));
    }
  } else {
    VP8IteratorImport(it, NULL);
  }
}

ANINL unsigned fast_cost_uv(const uint8_t* restrict src,
                            const uint8_t* restrict ref) {
#if defined(__ARM_FEATURE_DOTPROD)
  uint32x4_t a = vdupq_n_u32(0), b = a, c = a, d = a;
#pragma clang loop unroll(full)
  for (int i = 0; i < 8; i += 4) {
    const uint8x16_t x =
        vabdq_u8(vld1q_u8(src + i * BPS), vld1q_u8(ref + i * BPS));
    const uint8x16_t y =
        vabdq_u8(vld1q_u8(src + (i + 1) * BPS), vld1q_u8(ref + (i + 1) * BPS));
    const uint8x16_t z =
        vabdq_u8(vld1q_u8(src + (i + 2) * BPS), vld1q_u8(ref + (i + 2) * BPS));
    const uint8x16_t w =
        vabdq_u8(vld1q_u8(src + (i + 3) * BPS), vld1q_u8(ref + (i + 3) * BPS));
    a = vdotq_u32(a, x, x);
    b = vdotq_u32(b, y, y);
    c = vdotq_u32(c, z, z);
    d = vdotq_u32(d, w, w);
  }
  return vaddvq_u32(vaddq_u32(vaddq_u32(a, b), vaddq_u32(c, d)));
#else
  return VP8SSE16x8(src, ref);
#endif
}

// Build all four 8x8 chroma predictions: DC(0), TM(1), V(2), H(3).
ANINL void qchroma4(VP8EncIterator* it) {
  const uint8_t* ul = it->x ? it->u_left : NULL;
  const uint8_t* vl = it->x ? it->v_left : NULL;
  const uint8_t* ut = it->y ? it->uv_top : NULL;
  const uint8_t* vt = ut ? ut + 8 : NULL;
  uint8x16_t dc = vcombine_u8(vdup_n_u8(uavg(ul, ut)), vdup_n_u8(uavg(vl, vt)));
  for (int y = 0; y < 8; ++y) vst1q_u8(it->yuv_p + C8DC8 + y * BPS, dc);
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
  uint8_t* tm = it->yuv_p + C8TM8;
  if (ul && ut) {
    const int16x8_t a =
        vreinterpretq_s16_u16(vsubl_u8(vld1_u8(ut), vdup_n_u8(ul[-1])));
    const int16x8_t b =
        vreinterpretq_s16_u16(vsubl_u8(vld1_u8(vt), vdup_n_u8(vl[-1])));
    for (int y = 0; y < 8; ++y) {
      const uint8x8_t u = vqmovun_s16(vaddq_s16(a, vdupq_n_s16(ul[y])));
      const uint8x8_t v = vqmovun_s16(vaddq_s16(b, vdupq_n_s16(vl[y])));
      vst1q_u8(tm + y * BPS, vcombine_u8(u, v));
    }
  } else if (ul) {
    for (int y = 0; y < 8; ++y)
      vst1q_u8(tm + y * BPS, vcombine_u8(vdup_n_u8(ul[y]), vdup_n_u8(vl[y])));
  } else {
    const uint8x16_t x = ut ? vld1q_u8(ut) : vdupq_n_u8(129);
    for (int y = 0; y < 8; ++y) vst1q_u8(tm + y * BPS, x);
  }
}

ANINL int qlevel_cost(const uint16_t* const table, int lv) {
  if (lv <= 4) return (lv ? 256 : 0) + table[lv];
  return VP8LevelFixedCosts[lv] +
         table[lv > MAX_VARIABLE_LEVEL ? MAX_VARIABLE_LEVEL : lv];
}

// Per-zigzag-position distortion weights matching libwebp's kWeightTrellis.
static const uint16_t kZigWeight[16] = {30, 27, 27, 19, 24, 19, 11, 17,
                                        17, 11, 10, 12, 10, 8,  8,  6};

// Quantization must use the same costs in both transform passes. The
// encoder replaces its per-frame probabilities before replaying large
// images. Using those new probabilities for the second pass changes the
// coefficients under an already written mode and skip map. The initial
// VP8 costs are the same for every image, so build them only once.
static VP8EncProba dense_probs;
static __attribute__((constructor)) void init_dense_costs(void) {
  memcpy(dense_probs.coeffs, VP8CoeffsProba0, sizeof(dense_probs.coeffs));
  dense_probs.dirty = 1;
  VP8CalculateLevelCosts(&dense_probs);
}

// Quantize and refine only candidates that can reduce the rate.
// 1) Nearest-integer NEON quantize all 16 zigzag coefficients.
// 2) Contrast-adaptive lambda on luma: protects subtle smooth gradients for
//    SSIM while trimming noisy high-activity textures.
// 3) Hardware ctz bitscan visits ONLY rounded-up coefficients (lv>=1 && c<lv*Q)
//    (~1.2 iters/block) with exact VP8 token-cost RD refinement.
// 4) Backward bitscan EOB tail trim prunes trailing lv==1 tails.
// 5) Vectorized signed output & inverse-zigzag dequantization.
ANINL int qw_bitmask_rdoq(int16_t in[16], int16_t out[16], int ctx0,
                          int coeff_type, const VP8Matrix* restrict mtx,
                          int lambda, int mode_kind /* 0=UV, 1=Y1, 2=Y2 */) {
  const int first = (coeff_type == TYPE_I16_AC) ? 1 : 0;
  const ProbaArray* const probas = VP8CoeffsProba0[coeff_type];
  const uint16_t* const(*const costs)[NUM_CTX] =
      dense_probs.remapped_costs[coeff_type];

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

  if (mode_kind == 1) {
    const uint16x8_t ac0 = vsetq_lane_u16(0, az0, 0);
    const unsigned ac_sum = vaddlvq_u16(vaddq_u16(ac0, az1));
    if (ac_sum < 7 * qac) {
      lambda = (lambda * 9 + 8) >> 4;
      if (lambda < 1) lambda = 1;
    } else if (ac_sum > 15 * qac) {
      lambda = (lambda * 28 + 8) >> 4;
    }
  }

  const uint16_t iq_dc = mtx->iq[0], iq_ac = mtx->iq[1];
  uint16x8_t viq0 = vdupq_n_u16(iq_ac);
  viq0 = vsetq_lane_u16(first ? 0 : iq_dc, viq0, 0);
  const uint16x8_t viq1 = vdupq_n_u16(iq_ac);
  const uint32x4_t half = vdupq_n_u32(1u << (QFIX - 1));

  const uint32x4_t m0 = vmlal_u16(half, vget_low_u16(az0), vget_low_u16(viq0));
  const uint32x4_t m1 = vmlal_high_u16(half, az0, viq0);
  const uint32x4_t m2 = vmlal_u16(half, vget_low_u16(az1), vget_low_u16(viq1));
  const uint32x4_t m3 = vmlal_high_u16(half, az1, viq1);

  uint16x8_t q0 = vshrq_n_u16(
      vminq_u16(vcombine_u16(vshrn_n_u32(m0, 16), vshrn_n_u32(m1, 16)),
                vdupq_n_u16(MAX_LEVEL * 2)),
      1);
  uint16x8_t q1 = vshrq_n_u16(
      vminq_u16(vcombine_u16(vshrn_n_u32(m2, 16), vshrn_n_u32(m3, 16)),
                vdupq_n_u16(MAX_LEVEL * 2)),
      1);

  const uint8x16_t nzmask =
      vcombine_u8(vmovn_u16(vtstq_u16(q0, q0)), vmovn_u16(vtstq_u16(q1, q1)));
  uint64_t bits = vget_lane_u64(
      vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(nzmask), 4)), 0);

  const int16x8_t zvec = vdupq_n_s16(0);
  if (!bits) {
    int16_t dc0 = in[0];
    vst1q_s16(in, zvec);
    vst1q_s16(in + 8, zvec);
    if (first) in[0] = dc0;
    return 0;
  }

  uint16x8_t vq0 = vdupq_n_u16((uint16_t)qac);
  vq0 = vsetq_lane_u16((uint16_t)mtx->q[0], vq0, 0);
  const uint16x8_t vq1 = vdupq_n_u16((uint16_t)qac);
  const uint16x8_t up0 = vcltq_u16(az0, vmulq_u16(q0, vq0));
  const uint16x8_t up1 = vcltq_u16(az1, vmulq_u16(q1, vq1));
  const uint8x16_t upmask = vcombine_u8(vmovn_u16(up0), vmovn_u16(up1));
  uint64_t up_bits = vget_lane_u64(
      vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(upmask), 4)), 0);

  // Check if any level-1 exists; if up_bits == 0 and no trailing lv==1, we can
  // skip scalar refinement and stack stores completely!
  const uint8x16_t is1mask =
      vcombine_u8(vmovn_u16(vceqq_u16(q0, vdupq_n_u16(1))),
                  vmovn_u16(vceqq_u16(q1, vdupq_n_u16(1))));
  const uint64_t one_bits = vget_lane_u64(
      vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(is1mask), 4)), 0);
  int last = 15 - (__builtin_clzll(bits) >> 2);

  if (up_bits || ((one_bits >> (last * 4)) & 1)) {
    int16_t zbuf[16];
    uint16_t lbuf[16];
    vst1q_s16(zbuf, zz0);
    vst1q_s16(zbuf + 8, zz1);
    vst1q_u16(lbuf, q0);
    vst1q_u16(lbuf + 8, q1);

    int modified = 0;
    const int weighted = (mode_kind != 0);

    while (up_bits) {
      const int n = __builtin_ctzll(up_bits) >> 2;
      up_bits &= ~(0xFULL << (n * 4));
      const int lv = lbuf[n];
      const int Q = mtx->q[n != 0];
      const int val = zbuf[n];
      const int c = val < 0 ? -val : val;
      const int64_t w16 = weighted ? (int64_t)kZigWeight[n] * 16 : 256;
      const int ctx = (n == first) ? ctx0 : (lbuf[n - 1] > 2 ? 2 : lbuf[n - 1]);
      const uint16_t* const pc = costs[n][ctx];
      const int err_hi = c - lv * Q;
      const int err_lo = c - (lv - 1) * Q;
      const int64_t dd_diff =
          (int64_t)(err_lo * err_lo - err_hi * err_hi) * w16;

      int r_diff;
      if (lv >= 3) {
        r_diff = qlevel_cost(pc, lv) - qlevel_cost(pc, lv - 1);
      } else {
        const int r_hi = 256 + pc[lv];
        const int r_lo = (lv == 2) ? (256 + pc[1]) : pc[0];
        int r_next_hi = 0, r_next_lo = 0;
        if (n < last) {
          const int nl = lbuf[n + 1];
          const uint16_t* const pnh = costs[n + 1][lv];
          const uint16_t* const pnl = costs[n + 1][lv - 1];
          if (nl <= 4) {
            const int sgn = nl ? 256 : 0;
            r_next_hi = sgn + pnh[nl];
            r_next_lo = sgn + pnl[nl];
          } else {
            r_next_hi = qlevel_cost(pnh, nl);
            r_next_lo = qlevel_cost(pnl, nl);
          }
        } else if (n < 15) {
          const int next_band = VP8EncBands[n + 1];
          r_next_hi = VP8BitCost(0, probas[next_band][lv][0]);
          if (lv == 2) r_next_lo = VP8BitCost(0, probas[next_band][1][0]);
        }
        r_diff = (r_hi + r_next_hi) - (r_lo + r_next_lo);
      }
      if (r_diff > 0 && dd_diff < (int64_t)r_diff * lambda) {
        lbuf[n] = (uint16_t)(lv - 1);
        modified = 1;
        if (lv == 1) {
          bits &= ~(0xFULL << (n * 4));
          if (!bits) break;
          if (n == last) last = 15 - (__builtin_clzll(bits) >> 2);
        }
      }
    }

    while (bits) {
      last = 15 - (__builtin_clzll(bits) >> 2);
      const int lv = lbuf[last];
      if (lv >= 2) break;
      const uint64_t prev_bits = bits & ~(0xFULL << (last * 4));
      const int prev_nz =
          prev_bits ? (15 - (__builtin_clzll(prev_bits) >> 2)) : -1;
      const int prev_lv = (prev_nz >= 0) ? lbuf[prev_nz] : 0;
      const int prev_ctx = (prev_nz >= 0) ? (prev_lv > 2 ? 2 : prev_lv) : ctx0;

      int r_keep = 0, ctx = prev_ctx;
      const int start_z = (prev_nz >= 0) ? prev_nz + 1 : first;
      if (prev_nz < 0 && ctx0 == 0) {
        r_keep += VP8BitCost(1, probas[VP8EncBands[first]][0][0]);
      }
      for (int k = start_z; k < last; ++k) {
        r_keep += costs[k][ctx][0];
        ctx = 0;
      }
      r_keep += 256 + costs[last][ctx][1];
      if (last < 15)
        r_keep += VP8BitCost(0, probas[VP8EncBands[last + 1]][1][0]);

      const int r_drop =
          (prev_nz >= 0)
              ? VP8BitCost(0, probas[VP8EncBands[prev_nz + 1]][prev_ctx][0])
              : VP8BitCost(0, probas[VP8EncBands[first]][ctx0][0]);

      const int Q = mtx->q[last != 0];
      const int val = zbuf[last];
      const int c = val < 0 ? -val : val;
      const int err = c - Q;
      const int64_t dd_drop = (int64_t)(c * c - err * err) *
                              (weighted ? (int64_t)kZigWeight[last] * 16 : 256);
      if (dd_drop < (int64_t)(r_keep - r_drop) * lambda) {
        lbuf[last] = 0;
        bits = prev_bits;
        modified = 1;
      } else {
        break;
      }
    }

    if (!bits) {
      int16_t dc0 = in[0];
      vst1q_s16(in, zvec);
      vst1q_s16(in + 8, zvec);
      if (first) in[0] = dc0;
      return 0;
    }

    if (modified) {
      q0 = vld1q_u16(lbuf);
      q1 = vld1q_u16(lbuf + 8);
    }
  }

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
  const int16_t dc0 = in[0];
  vst1q_u8((uint8_t*)in, vqtbl2q_u8(dqt, iz0));
  vst1q_u8((uint8_t*)(in + 8), vqtbl2q_u8(dqt, iz1));
  if (first) in[0] = dc0;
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
  int ly1 = (9 * qy1 * qy1 + 128) >> 8;
  if (ly1 < 1) ly1 = 1;
  int ly2 = (2 * qy2 * qy2 + 128) >> 8;
  if (ly2 < 1) ly2 = 1;
  int luv = (2 * quv * quv + 128) >> 8;
  if (luv < 1) luv = 1;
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
ANINL void ftransform4_reg(uint8x16_t pixels, uint8x16_t pred,
                           int16_t out[16]) {
  int16x8_t lo =
      vreinterpretq_s16_u16(vsubl_u8(vget_low_u8(pixels), vget_low_u8(pred)));
  int16x8_t hi = vreinterpretq_s16_u16(vsubl_high_u8(pixels, pred));
  int16x4_t d0 = vget_low_s16(lo), d1 = vget_high_s16(lo);
  int16x4_t d2 = vget_low_s16(hi), d3 = vget_high_s16(hi);
  int16x4x2_t t01 = vtrn_s16(d0, d1);
  int16x4x2_t t23 = vtrn_s16(d2, d3);
  int32x2x2_t p0 = vtrn_s32(vreinterpret_s32_s16(t01.val[0]),
                            vreinterpret_s32_s16(t23.val[0]));
  int32x2x2_t p1 = vtrn_s32(vreinterpret_s32_s16(t01.val[1]),
                            vreinterpret_s32_s16(t23.val[1]));
  int16x4_t c0 = vreinterpret_s16_s32(p0.val[0]),
            c1 = vreinterpret_s16_s32(p1.val[0]);
  int16x4_t c2 = vreinterpret_s16_s32(p0.val[1]),
            c3 = vreinterpret_s16_s32(p1.val[1]);

  int16x4_t a0 = vadd_s16(c0, c3), a1 = vadd_s16(c1, c2);
  int16x4_t a2 = vsub_s16(c1, c2), a3 = vsub_s16(c0, c3);
  int16x4_t r0 = vshl_n_s16(vadd_s16(a0, a1), 3);
  int16x4_t r2 = vshl_n_s16(vsub_s16(a0, a1), 3);
  int16x4_t r1 = vshrn_n_s32(
      vmlal_n_s16(vmlal_n_s16(vdupq_n_s32(1812), a2, 2217), a3, 5352), 9);
  int16x4_t r3 = vshrn_n_s32(
      vmlal_n_s16(vmlal_n_s16(vdupq_n_s32(937), a3, 2217), a2, -5352), 9);

  t01 = vtrn_s16(r0, r1);
  t23 = vtrn_s16(r2, r3);
  p0 = vtrn_s32(vreinterpret_s32_s16(t01.val[0]),
                vreinterpret_s32_s16(t23.val[0]));
  p1 = vtrn_s32(vreinterpret_s32_s16(t01.val[1]),
                vreinterpret_s32_s16(t23.val[1]));
  int16x4_t b0 = vreinterpret_s16_s32(p0.val[0]),
            b1 = vreinterpret_s16_s32(p1.val[0]);
  int16x4_t b2 = vreinterpret_s16_s32(p0.val[1]),
            b3 = vreinterpret_s16_s32(p1.val[1]);

  a0 = vadd_s16(vadd_s16(b0, b3), vdup_n_s16(7));
  a1 = vadd_s16(b1, b2);
  a2 = vsub_s16(b1, b2);
  a3 = vsub_s16(b0, b3);
  int16x4_t o0 = vshr_n_s16(vadd_s16(a0, a1), 4);
  int16x4_t o2 = vshr_n_s16(vsub_s16(a0, a1), 4);
  int16x4_t o1 = vsub_s16(
      vshrn_n_s32(
          vmlal_n_s16(vmlal_n_s16(vdupq_n_s32(12000), a2, 2217), a3, 5352), 16),
      vreinterpret_s16_u16(vtst_s16(a3, a3)));
  int16x4_t o3 = vshrn_n_s32(
      vmlal_n_s16(vmlal_n_s16(vdupq_n_s32(51000), a3, 2217), a2, -5352), 16);

  vst1q_s16(out, vcombine_s16(o0, o1));
  vst1q_s16(out + 8, vcombine_s16(o2, o3));
}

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
                            const DenseLambda* dl, int dc_only) {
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
        (int64_t)fast_cost_uv(src, ref) * 256 + uv_m * VP8FixedCostsUV[m];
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
        const int ctx = top[ch * 2 + x] + left[ch * 2 + y];
        const int b = qw_bitmask_rdoq(raw_uv[n], rd->uv_levels[n], ctx,
                                      TYPE_CHROMA_A, &dqm->uv, dl->lam_uv, 0);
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

static void dense_mb(VP8EncIterator* it, VP8ModeScore* rd, int allow_i4,
                     int dc_only, unsigned dc_left) {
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
          (int64_t)fast_cost16(src, ref) * 256 + 106 * VP8FixedCostsI16[m];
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
    rd->nz |= rebuild_uv_dense(it, rd, it->yuv_out + U_OFF_ENC, &dl, dc_only);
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
#ifdef QW_FAST_I4
    do {
      const int i = it->i4;
      const int bx = i & 3, by = i >> 2;
      const uint8_t* bsrc = src + VP8Scan[i];
      const uint16_t* mcosts = GetCostModeI4(it, rd->modes_i4);
      uint8x16_t pred[10];
      predict4(it->i4_top, pred);
      const uint8x16_t pixels = Load4x4_NEON(bsrc);

      uint32_t sses[10];
      sse10_neon(pixels, pred, sses);

      unsigned b1 = 0, l1 = ~0u;
      unsigned b_cheap = 0, c_cheap = ~0u;
#pragma clang loop unroll(full)
      for (int m = 0; m < 10; ++m) {
        unsigned mc = mcosts[m];
        if (mc < c_cheap || (mc == c_cheap && sses[m] < sses[b_cheap])) {
          c_cheap = mc;
          b_cheap = m;
        }
        unsigned sc = sses[m] * 256u + dl.l4_m * mc;
        if (sc < l1) {
          l1 = sc;
          b1 = m;
        }
      }
      score_i4 += sses[b1] * 256u + 11u * mcosts[b1];
      if (score_i4 >= best_i16_sc) {
        ok4 = 0;
        break;
      }

      unsigned best = b1;
      int16_t win_tmp[16];
      if (b_cheap != b1) {
        if (ftransform4_pick_pair(pixels, pred[b1], pred[b_cheap], &dqm->y1,
                                  dl.lam_i4, mcosts[b1], c_cheap, win_tmp)) {
          best = b_cheap;
        }
      } else if (sses[b1]) {
        ftransform4_reg(pixels, pred[b1], win_tmp);
      }

      rd->modes_i4[i] = (uint8_t)best;
      uint8x16_t result = pred[best];
      const int ctx = top[bx] + left[by];
      if (sses[best]) {
        if (qw_bitmask_rdoq(win_tmp, rd->y_ac_levels[i], ctx, TYPE_I4_AC,
                            &dqm->y1, dl.lam_y1, 1)) {
          nz4 |= 1 << i;
          top[bx] = left[by] = 1;
          int16x8x2_t t = {{vld1q_s16(win_tmp), vld1q_s16(win_tmp + 8)}};
          TransformPass_NEON(&t);
          TransformPass_NEON(&t);
          int16x8_t lo =
              vrsraq_n_s16(vreinterpretq_s16_u16(vmovl_u8(vget_low_u8(result))),
                           t.val[0], 3);
          int16x8_t hi = vrsraq_n_s16(
              vreinterpretq_s16_u16(vmovl_high_u8(result)), t.val[1], 3);
          result = vcombine_u8(vqmovun_s16(lo), vqmovun_s16(hi));
        } else {
          top[bx] = left[by] = 0;
        }
      } else {
        top[bx] = left[by] = 0;
      }
      uint8_t* i4top = it->i4_top;
      if (bx != 3) {
        static const uint8_t edge[8] = {12, 13, 14, 15, 11, 7, 3, 255};
        uint8x8_t x = vqtbl1_u8(result, vld1_u8(edge));
        vst1_u8(i4top - 4, vset_lane_u8(i4top[3], x, 7));
      } else {
        uint32_t lastw = vgetq_lane_u32(vreinterpretq_u32_u8(result), 3);
        memcpy(i4top - 4, &lastw, sizeof(lastw));
        memcpy(i4top, i4top + 4, 4);
      }
      if (i >= 12 || bx == 3) store_pred(out16 + VP8Scan[i], result);
      it->i4 = i + 1;
      it->i4_top = it->i4_boundary + 17 + 4 * ((i + 1) & 3) - ((i + 1) & ~3);
    } while (it->i4 < 16);
#else
    // Portable fallback for non-dotprod/non-AArch64 builds (e.g., Windows x64).
    do {
      const int i = it->i4;
      const int bx = i & 3, by = i >> 2;
      const uint8_t* bsrc = src + VP8Scan[i];
      const uint16_t* mcosts = GetCostModeI4(it, rd->modes_i4);
      MakeIntra4Preds(it);

      uint32_t sses[10];
      unsigned b1 = 0, l1 = ~0u;
      unsigned b_cheap = 0, c_cheap = ~0u;
      for (int m = 0; m < 10; ++m) {
        const uint8_t* ref = it->yuv_p + VP8I4ModeOffsets[m];
        sses[m] = VP8SSE4x4(bsrc, ref);
        unsigned mc = mcosts[m];
        if (mc < c_cheap || (mc == c_cheap && sses[m] < sses[b_cheap])) {
          c_cheap = mc;
          b_cheap = m;
        }
        unsigned sc = sses[m] * 256u + dl.l4_m * mc;
        if (sc < l1) {
          l1 = sc;
          b1 = m;
        }
      }
      score_i4 += sses[b1] * 256u + 11u * mcosts[b1];
      if (score_i4 >= best_i16_sc) {
        ok4 = 0;
        break;
      }

      unsigned best = b1;
      int16_t win_tmp[16];
      VP8FTransform(bsrc, it->yuv_p + VP8I4ModeOffsets[b1], win_tmp);
      if (b_cheap != b1) {
        int16_t alt_tmp[16];
        VP8FTransform(bsrc, it->yuv_p + VP8I4ModeOffsets[b_cheap], alt_tmp);
        const int64_t sA =
            score_dct_neon(vld1q_s16(win_tmp), vld1q_s16(win_tmp + 8), &dqm->y1,
                           dl.lam_i4, mcosts[b1]);
        const int64_t sB =
            score_dct_neon(vld1q_s16(alt_tmp), vld1q_s16(alt_tmp + 8), &dqm->y1,
                           dl.lam_i4, c_cheap);
        if (sB < sA) {
          best = b_cheap;
          memcpy(win_tmp, alt_tmp, sizeof(win_tmp));
        }
      }

      rd->modes_i4[i] = (uint8_t)best;
      const uint8_t* ref = it->yuv_p + VP8I4ModeOffsets[best];
      uint8_t* dst = out16 + VP8Scan[i];
      const int ctx = top[bx] + left[by];
      if (sses[best] && qw_bitmask_rdoq(win_tmp, rd->y_ac_levels[i], ctx,
                                        TYPE_I4_AC, &dqm->y1, dl.lam_y1, 1)) {
        nz4 |= 1 << i;
        top[bx] = left[by] = 1;
        VP8ITransform(ref, win_tmp, dst, 0);
      } else {
        top[bx] = left[by] = 0;
        VP8Copy4x4(ref, dst);
      }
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
    int nz16 = qw_bitmask_rdoq(dc16, rd->y_dc_levels, y2_ctx, TYPE_I16_DC,
                               &dqm->y2, dl.lam_y2, 2)
               << 24;
    uint8_t top[4] = {(tnz >> 12) & 1, (tnz >> 13) & 1, (tnz >> 14) & 1,
                      (tnz >> 15) & 1};
    uint8_t left[4] = {(lnz >> 3) & 1, (lnz >> 7) & 1, (lnz >> 11) & 1,
                       (lnz >> 15) & 1};
    for (int y = 0, n = 0; y < 4; ++y) {
      for (int x = 0; x < 4; ++x, ++n) {
        tmp16[n][0] = 0;
        const int ctx = top[x] + left[y];
        const int b = qw_bitmask_rdoq(tmp16[n], rd->y_ac_levels[n], ctx,
                                      TYPE_I16_AC, &dqm->y1, dl.lam_y1, 1);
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

  rd->nz |= rebuild_uv_dense(it, rd, it->yuv_out + U_OFF_ENC, &dl, dc_only);
  VP8SetSkip(it, rd->nz == 0);
}

#endif  // QUICKWEBP_DENSE_H
