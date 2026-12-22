/* Per-block alpha coverage for compact VP8 encoding. */
#ifndef QUICKWEBP_COVERAGE_H
#define QUICKWEBP_COVERAGE_H

// Sum alpha in all sixteen 4x4 blocks. The mask is in VP8 raster order.
// A hole must be completely clear. A single alpha value of one is visible.
ANINL uint16_t clear_blocks(const uint8_t* src, int stride, int* varied) {
  uint16x4_t sums[4];
#pragma clang loop unroll(full)
  for (int i = 0; i < 4; ++i) {
    uint16x8_t pair = vpaddlq_u8(vld1q_u8(src + (4 * i) * stride));
#pragma clang loop unroll(full)
    for (int j = 1; j < 4; ++j)
      pair = vpadalq_u8(pair, vld1q_u8(src + (4 * i + j) * stride));
    sums[i] = vmovn_u32(vpaddlq_u16(pair));
  }
  const uint16x8_t lo = vcombine_u16(sums[0], sums[1]);
  const uint16x8_t hi = vcombine_u16(sums[2], sums[3]);
  const unsigned high = vmaxvq_u16(vmaxq_u16(lo, hi));
  const unsigned low = vminvq_u16(vminq_u16(lo, hi));
  // Uniform translucent colors get the same steps as opaque colors.
  *varied = high - low >= 16 * 16;
  const uint8x8_t weights = {1, 2, 4, 8, 16, 32, 64, 128};
  const uint8x8_t a = vand_u8(vmovn_u16(vceqzq_u16(lo)), weights);
  const uint8x8_t b = vand_u8(vmovn_u16(vceqzq_u16(hi)), weights);
  return vaddv_u8(a) | (vaddv_u8(b) << 8);
}

static void coverage(VP8Encoder* enc, uint16_t* hidden, int threads,
                     int segment) {
  const WebPPicture* pic = enc->pic;
  const int w = enc->mb_w, h = enc->mb_h;
  const int jobs = qw_min(h, qw_workers(threads, w * h, 512));
  if (segment) {
    // Use the ordinary VP8 spatial quantizer curve. Reserve a second
    // segment for partial coverage at boundaries. No quantizer change
    // for the rest of the picture, including partial tiles at its edges.
    enc->segment_hdr.num_segments = 2;
    enc->dqm[1].alpha = -112;
  }
  qw_apply(jobs, ^(size_t k) {
    const int first = k * h / jobs, end = (k + 1) * h / jobs;
    for (int y = first; y < end; ++y) {
      const uint8_t* row = pic->a + 16 * (size_t)y * pic->a_stride;
      for (int x = 0; x < w; ++x) {
        const int i = y * w + x;
        int varied = 0;
        hidden[i] = (x + 1) * 16 <= pic->width && (y + 1) * 16 <= pic->height
                        ? clear_blocks(row + x * 16, pic->a_stride, &varied)
                        : 0;
        if (segment) enc->mb_info[i].segment = varied;
      }
    }
  });
}

// With zero residual the decoder reconstructs the DC predictor. Only
// the right and bottom edges feed subsequent predictions.
ANINL void clear_mb(VP8EncIterator* it, VP8ModeScore* rd) {
  const int has_left = it->x != 0, has_top = it->y != 0;
  const int l = has_left ? vaddlvq_u8(vld1q_u8(it->y_left)) : 0;
  const int t = has_top ? vaddlvq_u8(vld1q_u8(it->y_top)) : 0;
  const int y = has_left && has_top   ? (l + t + 16) >> 5
                : has_left || has_top ? (l + t + 8) >> 4
                                      : 128;
  const int u = uavg(has_left ? it->u_left : NULL, has_top ? it->uv_top : NULL);
  const int v =
      uavg(has_left ? it->v_left : NULL, has_top ? it->uv_top + 8 : NULL);
  uint8_t* yp = it->yuv_out + Y_OFF_ENC;
  uint8_t* uv = it->yuv_out + U_OFF_ENC;
  for (int i = 0; i < 15; ++i) yp[15 + i * BPS] = y;
  for (int i = 0; i < 7; ++i) {
    uv[7 + i * BPS] = u;
    uv[15 + i * BPS] = v;
  }
  memset(yp + 15 * BPS, y, 16);
  memset(uv + 7 * BPS, u, 8);
  memset(uv + 7 * BPS + 8, v, 8);
  VP8SetIntra16Mode(it, 0);
  VP8SetIntraUVMode(it, 0);
  VP8SetSkip(it, 1);
  rd->nz = 0;
}
#endif  // QUICKWEBP_COVERAGE_H
