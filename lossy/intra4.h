/* Copyright 2011 Google Inc. All Rights Reserved.
 * Adapted for QuickWebP. See third_party/libwebp/COPYING and PATENTS. */
#if WEBP_AARCH64 && BPS == 32 && defined(WEBP_USE_NEON) && \
    defined(__ARM_FEATURE_DOTPROD)
#define QW_FAST_I4 1
ANINL void predict4(const uint8_t* top, uint8x16_t* pred) {
  // L K J I X A B C D E F G H. Integer indices 0..15 select rounded
  // two-sample averages. Indices 16..31 select the weighted 1:2:1 filter.
  static const uint8_t back[16] = {0, 0, 1, 2,  3,  4,  5,  6,
                                   7, 8, 9, 10, 11, 12, 12, 12};
  static const uint8_t dc[8] = {0, 1, 2, 3, 5, 6, 7, 8};
  static const uint8_t left[16] = {3, 3, 3, 3, 2, 2, 2, 2,
                                   1, 1, 1, 1, 0, 0, 0, 0};
  static const uint8_t rows[8][16] = {
      {21, 22, 23, 24, 21, 22, 23, 24, 21, 22, 23, 24, 21, 22, 23, 24},
      {19, 19, 19, 19, 18, 18, 18, 18, 17, 17, 17, 17, 16, 16, 16, 16},
      {20, 21, 22, 23, 19, 20, 21, 22, 18, 19, 20, 21, 17, 18, 19, 20},
      {5, 6, 7, 8, 20, 21, 22, 23, 19, 5, 6, 7, 18, 20, 21, 22},
      {22, 23, 24, 25, 23, 24, 25, 26, 24, 25, 26, 27, 25, 26, 27, 28},
      {6, 7, 8, 9, 22, 23, 24, 25, 7, 8, 9, 26, 23, 24, 25, 27},
      {4, 20, 21, 22, 3, 19, 4, 20, 2, 18, 3, 19, 1, 17, 2, 18},
      {3, 18, 2, 17, 2, 17, 1, 16, 1, 16, 0, 0, 0, 0, 0, 0}};
  const uint8x16_t b = vld1q_u8(top - 5);
  const uint8x16_t a = vqtbl1q_u8(b, vld1q_u8(back));
  const uint8x16_t c = vextq_u8(a, a, 2);
  const uint8x16x2_t t = {{vrhaddq_u8(a, b), vrhaddq_u8(vhaddq_u8(a, c), b)}};
  pred[0] = vdupq_n_u8((vaddlv_u8(vqtbl1_u8(b, vld1_u8(dc))) + 4) >> 3);
  uint8x16_t l = vqtbl1q_u8(b, vld1q_u8(left));
  uint8x8_t h = vreinterpret_u8_u32(
      vdup_laneq_u32(vreinterpretq_u32_u8(vextq_u8(b, b, 5)), 0));
  uint16x8_t d = vsubl_u8(h, vdup_laneq_u8(b, 4));
  pred[1] = vcombine_u8(
      vqmovun_s16(vreinterpretq_s16_u16(vaddw_u8(d, vget_low_u8(l)))),
      vqmovun_s16(vreinterpretq_s16_u16(vaddw_u8(d, vget_high_u8(l)))));
#pragma clang loop unroll(full)
  for (int m = 0; m < 8; m++) pred[m + 2] = vqtbl2q_u8(t, vld1q_u8(rows[m]));
}

// Keep the first minimum on ties, as in RefineUsingDistortion.
ANINL int choose4(const uint8x16_t pix, const uint8x16_t* pred,
                  const uint16_t* costs) {
  unsigned best = 0, least = ~0u;
#pragma clang loop unroll(full)
  for (int m = 0; m < 10; m++) {
    uint8x16_t d = vabdq_u8(pix, pred[m]);
    unsigned sse = vaddvq_u32(vdotq_u32(vdupq_n_u32(0), d, d));
    unsigned score = (sse * RD_DISTO_MULT + 11 * costs[m]);
    if (score < least) {
      least = score;
      best = m;
    }
  }
  return best;
}
ANINL void store_pred(uint8_t* dst, uint8x16_t p) {
  uint32x4_t words = vreinterpretq_u32_u8(p);
  vst1q_lane_u32((uint32_t*)(dst + 0 * BPS), words, 0);
  vst1q_lane_u32((uint32_t*)(dst + 1 * BPS), words, 1);
  vst1q_lane_u32((uint32_t*)(dst + 2 * BPS), words, 2);
  vst1q_lane_u32((uint32_t*)(dst + 3 * BPS), words, 3);
}

// Keep all 16 samples in one register. Only the bottom and right edges
// need to survive the macroblock for subsequent predictions.
static void fast_i4(VP8EncIterator* it, VP8ModeScore* rd) {
  int nz = 0;
  VP8IteratorStartI4(it);
  memset(it->i4_boundary + 37, 0, 3);
  do {
    const uint8_t* src = it->yuv_in + Y_OFF_ENC + VP8Scan[it->i4];
    const uint16_t* costs = GetCostModeI4(it, rd->modes_i4);
    uint8x16_t pred[10];
    predict4(it->i4_top, pred);
    int best = choose4(Load4x4_NEON(src), pred, costs);
    rd->modes_i4[it->i4] = best;
    _Alignas(4) uint8_t ref[4 * BPS];
    store_pred(ref, pred[best]);
    int16_t tmp[16];
    FTransform_NEON(src, ref, tmp);
    nz |= quick_quant(tmp, rd->y_ac_levels[it->i4],
                      &it->enc->dqm[it->mb->segment].y1)
          << it->i4;
    int16x8x2_t t = {{vld1q_s16(tmp), vld1q_s16(tmp + 8)}};
    TransformPass_NEON(&t);
    TransformPass_NEON(&t);
    int16x8_t lo = vrsraq_n_s16(
        vreinterpretq_s16_u16(vmovl_u8(vget_low_u8(pred[best]))), t.val[0], 3);
    int16x8_t hi = vrsraq_n_s16(
        vreinterpretq_s16_u16(vmovl_high_u8(pred[best])), t.val[1], 3);
    uint8x16_t result = vcombine_u8(vqmovun_s16(lo), vqmovun_s16(hi));
    int i = it->i4;
    uint8_t* top = it->i4_top;
    if ((i & 3) != 3) {
      static const uint8_t edge[8] = {12, 13, 14, 15, 11, 7, 3, 255};
      uint8x8_t x = vqtbl1_u8(result, vld1_u8(edge));
      vst1_u8(top - 4, vset_lane_u8(top[3], x, 7));
    } else {
      uint32_t last = vgetq_lane_u32(vreinterpretq_u32_u8(result), 3);
      memcpy(top - 4, &last, sizeof(last));
      memcpy(top, top + 4, 4);
    }
    if (i >= 12 || (i & 3) == 3)
      store_pred(it->yuv_out + Y_OFF_ENC + VP8Scan[i], result);
    ++i;
    it->i4 = i;
    it->i4_top = it->i4_boundary + 17 + 4 * (i & 3) - (i & ~3);
  } while (it->i4 < 16);
  VP8SetIntra4Mode(it, rd->modes_i4);
  rd->nz = nz | rebuild_uv(it, rd, it->yuv_out + U_OFF_ENC, it->mb->uv_mode);
}
#endif
