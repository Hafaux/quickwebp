/* Copyright 2011 Google Inc. All Rights Reserved.
 * Adapted for QuickWebP. See third_party/libwebp/COPYING and PATENTS. */
#define VP8CodeIntraModes VP8RefCodeIntraModes
#include "src/enc/tree_enc.c"
#undef VP8CodeIntraModes

// Top, left and selected mode determine a fixed path through the I4
// prediction tree. Support all four chroma modes (DC=0, TM=1, V=2, H=3).
static QWord32 block_mode[10][10][10];
static QWord32 big_mode[4][4], uv_mode[4], small_flag;

// The fixed VP8 mode probabilities have a tighter bound than arbitrary
// coefficient trees. All 128 initial ranges for every mode need at most
// 15 shifts. At 14 or 15 the increment is even, so 21 stored bits suffice.
// Check each packed entry against the full transition as we build it.
static void make_mode(QWord32* out, const uint16_t* code, int count) {
  QWord wide;
  qmake(&wide, code, count);
  for (int i = 0; i < 128; ++i) {
    const uint64_t full = wide.step[i];
    const unsigned shift = (full >> 7) & 63;
    const unsigned extra = shift >= 14;
    const uint32_t t =
        (uint32_t)((full & 2047) | ((full >> (13 + extra)) << 11));
    assert(shift <= 15);
    assert(((t & 2047) | ((uint64_t)(t >> 11) << (13 + extra))) == full);
    out->step[i] = t;
  }
}
QINLINE void apply_mode(QBits* q, const uint32_t* code) {
  const uint32_t t = code[q->r];
  const unsigned shift = (t >> 7) & 15;
  q->v = (q->v << shift) + ((t >> 11) << (shift >= 14));
  q->r = t & 127;
  q->n += shift;
  if (q->n > 32) flush32(q);
}
static void qadd_uv(PathBits* path, int c) {
  qadd(path, 142, c != 0);
  if (c != 0) {
    qadd(path, 114, c != 2);
    if (c != 2) qadd(path, 183, c != 3);
  }
}
static __attribute__((constructor)) void init_modes(void) {
  for (int a = 0; a < 10; a++)
    for (int b = 0; b < 10; b++)
      for (int m = 0; m < 10; m++) {
        const uint8_t* p = kBModesProba[a][b];
        PathBits code = {{0}, 0};
        qadd(&code, p[0], m > 0);
        if (m > 0) qadd(&code, p[1], m > 1);
        if (m > 1) qadd(&code, p[2], m > 2);
        if (m > 2) {
          qadd(&code, p[3], m >= 6);
          if (m < 6) {
            qadd(&code, p[4], m > 3);
            if (m > 3) qadd(&code, p[5], m > 4);
          } else {
            qadd(&code, p[6], m > 6);
            if (m > 6) qadd(&code, p[7], m > 7);
            if (m > 7) qadd(&code, p[8], m > 8);
          }
        }
        make_mode(&block_mode[a][b][m], code.code, code.pos);
      }
  for (int c = 0; c < 4; c++) {
    PathBits path = {{0}, 0};
    qadd_uv(&path, c);
    make_mode(&uv_mode[c], path.code, path.pos);
    for (int m = 0; m < 4; m++) {
      PathBits code = {{0}, 0};
      qadd(&code, 145, 1);
      qadd(&code, 156, m & 1);
      qadd(&code, (m & 1) ? 128 : 163, (m & 1) ? m == 1 : m == 2);
      qadd_uv(&code, c);
      make_mode(&big_mode[m][c], code.code, code.pos);
    }
  }
  const uint16_t code = 145 * 2;
  make_mode(&small_flag, &code, 1);
}
void VP8CodeIntraModes(VP8Encoder* enc) {
  const VP8EncProba* proba = &enc->proba;
  const uint8_t* probs = proba->segments;
  const int w = enc->mb_w, h = enc->mb_h, stride = enc->preds_w;
  QWord misc[4][2];
  const int use_map = enc->segment_hdr.update_map;
  const int use_skip = proba->use_skip_proba;
  for (int i = 0; i < 4; i++)
    for (int j = 0; j < 2; j++) {
      PathBits p = {{0}, 0};
      if (use_map) {
        qadd(&p, probs[0], i >= 2);
        qadd(&p, probs[1 + (i >= 2)], i & 1);
      }
      if (use_skip) qadd(&p, proba->skip_proba, j);
      qmake(&misc[i][j], p.code, p.pos);
    }
  VP8BitWriter* bw = &enc->bw;
  if (bw->error) return;
  // Continue the existing header. Materialize pending FF bytes so
  // flush32 can propagate carries over the boundary in either direction.
  QBits q = {(uint64_t)bw->value,
             (unsigned)bw->range + 1 - 128,
             (unsigned)(bw->nb_bits + 8),
             bw->buf,
             bw->buf ? bw->buf + bw->pos : NULL,
             bw->max_pos};
  if (!reserve(&q, (size_t)bw->run + 1024 + w * h)) goto fail;
  memset(q.ptr, 255, bw->run);
  q.ptr += bw->run;
  for (int y = 0; y < h; y++) {
    const VP8MBInfo* mb = enc->mb_info + y * w;
    const uint8_t* base = enc->preds + y * 4 * stride;
    // 3 segment/skip bits + 1 type + 16*7 I4 + 3 UV decisions at
    // up to 7 bits per decision, plus any partially accumulated word.
    if (!reserve(&q, 128 * w)) goto fail;
    for (int x = 0; x < w; x++, mb++) {
      const uint8_t* row = base + 4 * x;
      apply_token(&q, misc[mb->segment][mb->skip].step);
      if (mb->type)
        apply_mode(&q, big_mode[*row][mb->uv_mode].step);
      else {
        apply_mode(&q, small_flag.step);
        for (int i = 0; i < 4; i++) {
          for (int j = 0; j < 4; j++)
            apply_mode(&q,
                       block_mode[row[j - stride]][row[j - 1]][row[j]].step);
          row += stride;
        }
        apply_mode(&q, uv_mode[mb->uv_mode].step);
      }
    }
  }
  q.r += 128;
  finish(&q, bw);
  return;
fail:
  bw->error = 1;
  bw->buf = q.base;
  bw->max_pos = q.cap;
}
