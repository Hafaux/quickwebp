/* Copyright 2011 Google Inc. All Rights Reserved.
 * Adapted for QuickWebP. See third_party/libwebp/COPYING and PATENTS. */
// Intra16 needs all quantized coefficients but only the bottom and
// right edges of the reconstructed block can affect later predictions.
ANINL unsigned block_sse(const uint8_t* restrict src,
                         const uint8_t* restrict ref, int rows) {
#if defined(__ARM_FEATURE_DOTPROD)
  uint32x4_t a = vdupq_n_u32(0), b = a, c = a, d = a;
#pragma clang loop unroll(full)
  for (int i = 0; i < rows; i += 4) {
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
  return rows == 16 ? VP8SSE16x16(src, ref) : VP8SSE16x8(src, ref);
#endif
}
#if defined(WEBP_USE_NEON)
#include "src/dsp/enc_neon.c"
#define VP8ITransform ITransform_NEON
static inline int quick_quant(int16_t* restrict src, int16_t* restrict dest,
                              const VP8Matrix* restrict m) {
  const int16x8_t a = Quantize_NEON(src, m, 0);
  const int16x8_t b = Quantize_NEON(src, m, 8);
  const uint8x16x2_t t = {{vreinterpretq_u8_s16(a), vreinterpretq_u8_s16(b)}};
  const uint8x16_t i = {0, 1, 2, 3, 8, 9, 16, 17, 10, 11, 4, 5, 6, 7, 12, 13};
  const uint8x16_t j = {18, 19, 24, 25, 26, 27, 20, 21,
                        14, 15, 22, 23, 28, 29, 30, 31};
  vst1q_u8((uint8_t*)dest, vqtbl2q_u8(t, i));
  vst1q_u8((uint8_t*)(dest + 8), vqtbl2q_u8(t, j));
  return vmaxvq_u8(vorrq_u8(t.val[0], t.val[1])) != 0;
}
static inline int quick_quant2(int16_t* restrict src, int16_t* restrict dest,
                               const VP8Matrix* restrict m) {
  const int lo = quick_quant(src, dest, m);
  const int hi = quick_quant(src + 16, dest + 16, m);
  return lo + hi * 2;
}
#define VP8EncQuantize2Blocks quick_quant2

#define VP8FTransformWHT FTransformWHT_NEON
#define VP8EncQuantizeBlockWHT quick_quant
#endif
ANINL void qtile(const int16x8_t* restrict src, int16_t dst[8][16], int uv) {
#pragma clang loop unroll(full)
  for (int n = 0; n < 16; n += 8) {
    int16x8_t a[8], b[8];
#pragma clang loop unroll(full)
    for (int i = 0; i < 8; i += 2) {
      a[i] = vtrn1q_s16(src[n + i], src[n + i + 1]);
      a[i + 1] = vtrn2q_s16(src[n + i], src[n + i + 1]);
    }
#pragma clang loop unroll(full)
    for (int i = 0; i < 8; i += 4) {
      for (int j = 0; j < 2; j++) {
        int32x4_t p = vreinterpretq_s32_s16(a[i + j]),
                  q = vreinterpretq_s32_s16(a[i + j + 2]);
        b[i + j] = vreinterpretq_s16_s32(vtrn1q_s32(p, q));
        b[i + j + 2] = vreinterpretq_s16_s32(vtrn2q_s32(p, q));
      }
    }
#pragma clang loop unroll(full)
    for (int i = 0; i < 4; i++) {
      int j = uv ? (i & 1) + (i & 2) * 2 : i;
      int k = j + (uv ? 2 : 4);
      int64x2_t p = vreinterpretq_s64_s16(b[i]),
                q = vreinterpretq_s64_s16(b[i + 4]);
      vst1q_s16(dst[j] + n, vreinterpretq_s16_s64(vtrn1q_s64(p, q)));
      vst1q_s16(dst[k] + n, vreinterpretq_s16_s64(vtrn2q_s64(p, q)));
    }
  }
}
static inline void fw8(const uint8_t* src, const uint8_t* ref,
                       int16_t dst[8][16], int uv) {
  int16x8_t z[16];
  qforward(src, ref, z);
  qtile(z, dst, uv);
}
// Check every source sample, including the replicated edge padding.
ANINL int flat16(const uint8_t* src) {
  uint8x16_t check = vdupq_n_u8(*src), a = vdupq_n_u8(0), b = a, c = a, d = a;
#pragma clang loop unroll(full)
  for (int y = 0; y < 16; y += 4) {
    a = vorrq_u8(a, veorq_u8(check, vld1q_u8(src + y * BPS)));
    b = vorrq_u8(b, veorq_u8(check, vld1q_u8(src + (y + 1) * BPS)));
    c = vorrq_u8(c, veorq_u8(check, vld1q_u8(src + (y + 2) * BPS)));
    d = vorrq_u8(d, veorq_u8(check, vld1q_u8(src + (y + 3) * BPS)));
  }
  return !vmaxvq_u8(vorrq_u8(vorrq_u8(a, b), vorrq_u8(c, d)));
}
static int rebuild_y(VP8EncIterator* it, VP8ModeScore* rd, uint8_t* out,
                     int mode) {
  const VP8Encoder* enc = it->enc;
  const uint8_t* ref = it->yuv_p + VP8I16ModeOffsets[mode];
  const uint8_t* src = it->yuv_in + Y_OFF_ENC;
  const VP8SegmentInfo* dqm = &enc->dqm[it->mb->segment];
  int16_t tmp[16][16], dc[16];
  fw8(src, ref, tmp, 0);
  fw8(src + 8 * BPS, ref + 8 * BPS, tmp + 8, 0);
  VP8FTransformWHT(tmp[0], dc);
  int nz = VP8EncQuantizeBlockWHT(dc, rd->y_dc_levels, &dqm->y2) << 24;
  for (int n = 0; n < 16; n += 2) {
    tmp[n][0] = tmp[n + 1][0] = 0;
    nz |= VP8EncQuantize2Blocks(tmp[n], rd->y_ac_levels[n], &dqm->y1) << n;
  }
  if (!nz) {
    for (int y = 0; y < 16; ++y)
      vst1q_u8(out + y * BPS, vld1q_u8(ref + y * BPS));
    return 0;
  }
  if (nz >> 24) VP8TransformWHT(dc, tmp[0]);
  for (int n = 3; n < 12; n += 4)
    VP8ITransform(ref + VP8Scan[n], tmp[n], out + VP8Scan[n], 0);
  for (int n = 12; n < 16; n += 2)
    VP8ITransform(ref + VP8Scan[n], tmp[n], out + VP8Scan[n], 1);
  return nz;
}

static int rebuild_uv(VP8EncIterator* it, VP8ModeScore* rd, uint8_t* out,
                      int mode) {
  const VP8Encoder* enc = it->enc;
  const uint8_t* ref = it->yuv_p + VP8UVModeOffsets[mode];
  const uint8_t* src = it->yuv_in + U_OFF_ENC;
  const VP8SegmentInfo* dqm = &enc->dqm[it->mb->segment];
  // Error diffusion, when enabled, can change DC even on an exact match.
  static const DError zero = {{0}};
  if (equal_uv(src, ref) &&
      (!it->top_derr || (!memcmp(it->top_derr[it->x], zero, sizeof(zero)) &&
                         !memcmp(it->left_derr, zero, sizeof(zero))))) {
    for (int y = 0; y < 8; ++y)
      vst1q_u8(out + y * BPS, vld1q_u8(src + y * BPS));
    return 0;
  }
  int16_t tmp[8][16];
  fw8(src, ref, tmp, 1);
  if (it->top_derr != NULL) CorrectDCValues(it, &dqm->uv, tmp, rd);
  int nz = 0;
  for (int n = 0; n < 8; n += 2)
    nz |= VP8EncQuantize2Blocks(tmp[n], rd->uv_levels[n], &dqm->uv) << n;
  if (!nz) {
    for (int y = 0; y < 8; ++y)
      vst1q_u8(out + y * BPS, vld1q_u8(ref + y * BPS));
    return 0;
  }
  for (int n = 1; n < 8; n += 4) {
    VP8ITransform(ref + VP8ScanUV[n], tmp[n], out + VP8ScanUV[n], 0);
    VP8ITransform(ref + VP8ScanUV[n + 1], tmp[n + 1], out + VP8ScanUV[n + 1],
                  1);
  }
  return nz << 16;
}

#include "lossy/intra4.h"

static void fast_mb(VP8EncIterator* it, VP8ModeScore* rd, int dc_only) {
  qchroma(it, !it->mb->uv_mode, it->mb->uv_mode);
  if (!it->mb->type) {
#ifdef QW_FAST_I4
    fast_i4(it, rd);
#else
    RefineUsingDistortion(it, 0, 0, rd);
#endif
  } else {
    VP8MakeLuma16Preds(it);
    int best = 0;
    score_t score = MAX_COST;
    const uint8_t* src = it->yuv_in + Y_OFF_ENC;
    // Distortion is nonnegative. Mode zero has the lowest fixed rate, so
    // an exact DC prediction cannot lose. Keep libwebp's forced edge modes.
    const int rate = 106;
    if (dc_only)
      best = 0;
    else if ((!it->x || !it->y) && flat16(src))
      best = it->x ? 2 : 0;
    else
      for (int mode = 0; mode < 4; ++mode) {
        const uint8_t* ref = it->yuv_p + VP8I16ModeOffsets[mode];
        score_t s = (score_t)block_sse(src, ref, 16) * RD_DISTO_MULT +
                    rate * VP8FixedCostsI16[mode];
        if (s < score) {
          score = s;
          best = mode;
          if (score == rate * VP8FixedCostsI16[0]) break;
        }
      }
    VP8SetIntra16Mode(it, best);
    // A perfect match quantizes to all zeros at every quality. emit_block
    // only reads coefficient levels for blocks marked nonzero.
    if (score == rate * VP8FixedCostsI16[best]) {
      for (int y = 0; y < 16; y++)
        vst1q_u8(it->yuv_out + Y_OFF_ENC + y * BPS, vld1q_u8(src + y * BPS));
      rd->nz = 0;
    } else {
      rd->nz = rebuild_y(it, rd, it->yuv_out + Y_OFF_ENC, best);
    }
    rd->nz |= rebuild_uv(it, rd, it->yuv_out + U_OFF_ENC, it->mb->uv_mode);
  }
  VP8SetSkip(it, rd->nz == 0);
}
