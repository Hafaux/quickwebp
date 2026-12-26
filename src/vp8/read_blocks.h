/* Intra prediction and integer inverse transforms, RFC 6386 §§12 and 14.
 * Rows of four pixels stay in register order until the final store. */
#ifndef QUICKWEBP_READ_BLOCKS_H
#define QUICKWEBP_READ_BLOCKS_H
#include "vp8/read_bits.h"
#include "vp8/pixels.h"
#include "vp8/read_rgba.h"

static inline void luma_dc(const Residue *r, int16_t dc[16]) {
  const int16_t *p = r->coeff[24];
  if (!(r->ac >> 24)) {
    int16x8_t value = vdupq_n_s16((p[0] + 3) >> 3);
    vst1q_s16(dc, value);
    vst1q_s16(dc + 8, value);
    return;
  }
  Matrix m = transpose4(walsh(transpose4(walsh(load4(p)))));
  int16x8_t bias = vdupq_n_s16(3);
  vst1q_s16(dc, vshrq_n_s16(vaddq_s16(vcombine_s16(m.a, m.b), bias), 3));
  vst1q_s16(dc + 8, vshrq_n_s16(vaddq_s16(vcombine_s16(m.c, m.d), bias), 3));
}

static void split_luma(uint8_t *y, const uint8_t *above, int step, const Choice *m,
                       const Residue *r) {
  for (int i = 0; i < 16; ++i) {
    int x = (i & 3) * 4;
    uint8_t *p = y + x + (i & 12) * step;
    const uint8_t *up = i < 4 ? above + x : p - step;
    /* The three lower blocks on the right reuse the top-right extension. */
    const uint8_t *extra = x == 12 ? above + 16 : up + 4;
    uint8x16_t value = intra4(p, up, extra, step, m->small[i]);
    if ((r->dc >> i) & 1)
      value = correct(value, r->coeff[i], r->coeff[i][0], (r->ac >> i) & 1);
    put_square(p, step, value);
  }
}

static inline void predict_plane(uint8_t *p, const uint8_t *above, int step, int n,
                                 int mode, int first_x, int first_y) {
  if (mode == DC) {
    int sum = 0;
    if (!first_x)
      for (int i = 0; i < n; ++i) sum += p[i * step - 1];
    if (!first_y)
      sum += n == 16 ? vaddlvq_u8(vld1q_u8(above)) : vaddlv_u8(vld1_u8(above));
    int count = n * (2 - first_x - first_y);
    int dc = count ? (sum + count / 2) / count : 128;
    for (int i = 0; i < n; ++i) memset(p + i * step, dc, n);
  } else if (mode == UP) {
    for (int i = 0; i < n; ++i) memcpy(p + i * step, above, n);
  } else if (mode == LEFT) {
    for (int i = 0; i < n; ++i) memset(p + i * step, p[i * step - 1], n);
  } else {
    int corner = above[-1];
    for (int i = 0; i < n; ++i) {
      int16x8_t diff = vdupq_n_s16(p[i * step - 1] - corner);
      for (int j = 0; j < n; j += 8) {
        uint16x8_t v = vaddw_u8(vreinterpretq_u16_s16(diff), vld1_u8(above + j));
        vst1_u8(p + i * step + j, vqmovun_s16(vreinterpretq_s16_u16(v)));
      }
    }
  }
}

static inline void restore_plane(uint8_t *p, int step, const Residue *r, int offset,
                                 int n) {
  int16_t dc[16];
  if (offset == 0) luma_dc(r, dc);
  for (int i = 0; i < n * n; ++i) {
    const int block = i + offset;
    const int16_t *coeff = r->coeff[block];
    int value = offset ? coeff[0] : dc[i];
    int ac = (r->ac >> block) & 1;
    if (!ac && !value) continue;
    uint8_t *out = p + (i / n * step + i % n) * 4;
    uint8x16_t pred = read_square(out, step);
    put_square(out, step, correct(pred, coeff, value, ac));
  }
}

static inline void reconstruct(Planes pic, Planes top, int step, int x, int first_y,
                               const Choice *m, const Residue *r) {
  const uint32_t nz = r->dc | r->ac;
  const int half = step / 2;
  uint8_t *y = pic.y + x * 16;
  const uint8_t *above = top.y + x * 16;
  if (m->y == SPLIT) {
    split_luma(y, above, step, m, r);
  } else {
    predict_plane(y, above, step, 16, m->y, !x, first_y);
    if (nz & 0x100ffff) restore_plane(y, step, r, 0, 4);
  }
  uint8_t *u = pic.u + x * 8, *v = pic.v + x * 8;
  predict_plane(u, top.u + x * 8, half, 8, m->uv, !x, first_y);
  predict_plane(v, top.v + x * 8, half, 8, m->uv, !x, first_y);
  if (nz & 0x0f0000) restore_plane(u, half, r, 16, 2);
  if (nz & 0xf00000) restore_plane(v, half, r, 20, 2);
}
#endif
