/* Copyright 2011 Google Inc. All Rights Reserved.
 * Adapted for QuickWebP. See third_party/libwebp/COPYING and PATENTS. */
// Used only with at least 24 input bytes available before a coefficient.
// This also covers any lookahead needed for the longest category suffix.
// Near the end of a partition, switch to checked, byte-granular refills.
QI void ahead(Reader* r) {
  uint64_t data;
  memcpy(&data, r->src, 8);
  unsigned count = (56 - r->n) >> 3;
  r->v |= __builtin_bswap64(data) >> (8 + r->n);
  r->src += count;
  r->n += count * 8;
}

static __attribute__((cold, noinline)) int tail_read(
    Reader* restrict q, const VP8BandProbas* const prob[], int ctx,
    const quant_t dq, int n, int16_t* out, int first) {
  while (n < 16) {
    const uint8_t* p = prob[n]->probas[ctx];
    if ((ctx || n == first) && !rb(q, p[0])) return n;
    if (!rb(q, p[1])) {
      ++n;
      ctx = 0;
      continue;
    }
    int val = rb(q, p[2]) ? q_large(q, p) : 1;
    out[kZigzag[n]] = rs(q, val) * dq[n != 0];
    ctx = 1 + (val > 1);
    ++n;
    continue;
  }
  return 16;
}
QI int q_high(Reader* restrict br, const uint8_t* p) {
  if (!nofill(br, p[6])) {
    if (!nofill(br, p[7])) return 5 + nofill(br, 159);
    int v = 7 + 2 * nofill(br, 165);
    return v + nofill(br, 145);
  }
  int top = nofill(br, p[8]);
  int group = 2 * top + nofill(br, p[9 + top]);
  const uint8_t* t = kCat3456[group];
  int x = 0;
  while (*t) {
    if (__builtin_expect(br->n < 0, 0)) ahead(br);
    x = x * 2 + nofill(br, *t++);
  }
  return x + 3 + (8 << group);
}
QI int q_read(Reader* restrict state, int type,
              const VP8BandProbas* const prob[], int ctx, const quant_t dq,
              int n, int16_t* out) {
  Reader tmp = *state;
  Reader* q = &tmp;
  const Lookup* table = q->tab;
  Group* const* pos = table->pos[type];
  int first = n;
  // Fold context and range into one index. Context 0 stores the range
  // minus 128 in the table. After a signed one the range itself is the
  // index for context 1. Larger magnitudes add 128 for context 2.
  unsigned index = 128 * ctx + q->r - 128;
  while (n < 16) {
    ctx = index >> 7;
    q->r = (index & 127) + 128;
    if (__builtin_expect(q->n < 24, 0)) {
      if (__builtin_expect(q->end - q->src < 24, 0)) {
        Reader tail = tmp;
        int ret = tail_read(&tail, prob, ctx, dq, n, out, first);
        *state = tail;
        return ret;
      }
      ahead(q);
    }
    const Transition* tr = pos[n]->go + index;
    unsigned v = q->v >> 32;
    if (v >> 24 < tr->end) {
      q->r = (unsigned)tr->end << tr->s_end;
      q->v <<= tr->s_end;
      q->n -= tr->s_end;
      *state = tmp;
      return n;
    } else if (v < tr->cut_zero) {
      index = tr->r_zero;
      q->v = (q->v - ((uint64_t)tr->end << 56)) << tr->s_zero;
      q->n -= tr->s_zero;
    } else if (v < tr->cut_one) {
      int sign = v >= tr->sign_one;
      unsigned off = sign ? tr->sign_one : tr->cut_zero;
      q->v = (q->v - ((uint64_t)off << 32)) << tr->s_one;
      q->n -= tr->s_one;
      index = (tr->r_one + 1 - sign) & ~1U;
      out[kZigzag[n]] = sign ? -dq[n != 0] : dq[n != 0];
    } else {
      if (__builtin_expect(tr->s_five == 255 || q->end - q->src < 24, 0)) {
        Reader tail = tmp;
        int ret = tail_read(&tail, prob, ctx, dq, n, out, first);
        *state = tail;
        return ret;
      }
      int val;
      if (v < tr->cut_two) {
        q->r = tr->r_two;
        q->v = (q->v - ((uint64_t)tr->cut_one << 32)) << tr->s_two;
        q->n -= tr->s_two;
        val = 2;
      } else if (v < tr->cut_four) {
        q->r = tr->r_three;
        q->v = (q->v - ((uint64_t)tr->cut_two << 32)) << tr->s_three;
        q->n -= tr->s_three;
        val = 3 + nofill(q, prob[n]->probas[ctx][5]);
        if (__builtin_expect(q->n < 0, 0)) ahead(q);
      } else {
        q->r = tr->r_five;
        q->v = (q->v - ((uint64_t)tr->cut_four << 32)) << tr->s_five;
        q->n -= tr->s_five;
        if (__builtin_expect(q->n < 24, 0)) ahead(q);
        val = q_high(q, prob[n]->probas[ctx]);
        if (__builtin_expect(q->n < 0, 0)) ahead(q);
      }
      out[kZigzag[n]] = rs0(q, val) * dq[n != 0];
      index = 128 + q->r;
    }
    ++n;
  }
  q->r = (index & 127) + 128;
  *state = tmp;
  return n;
}

// When the other incoming contexts are clear, four consecutive end
// markers all use context zero after the first one. Their combined
// arithmetic interval starts at zero, so a single threshold suffices.
QI int four_empty(Reader* q, int type, int ctx) {
  const Lookup* t = q->tab;
  unsigned v = t->empty[type][ctx][q->r - 128];
  int s = v >> 8;
  unsigned r = v & 255;
  if (q->n < s && q->end - q->src >= 24) ahead(q);
  if (q->n >= s && (q->v >> (56 - s)) < r) {
    q->v <<= s;
    q->r = r;
    q->n -= s;
    return 1;
  }
  return 0;
}
static int qresidual(VP8Decoder* const dec, VP8MB* const mb,
                     Reader* restrict original) {
  // Keep the live arithmetic state local across all blocks. Only the
  // checked tail reader needs its state materialized in memory.
  Reader local = *original;
  Reader* token_br = &local;
  const VP8BandProbas*(*const bands)[16 + 1] = dec->proba.bands_ptr;
  const VP8BandProbas* const* ac_proba;
  VP8MBData* const block = dec->mb_data + dec->mb_x;
  const VP8QuantMatrix* const q = &dec->dqm[block->segment];
  int16_t* dst = block->coeffs;
  VP8MB* const left_mb = dec->mb_info - 1;
  uint8_t tnz, lnz;
  uint32_t non_zero_y = 0;
  uint32_t non_zero_uv = 0;
  int x, y, ch;
  uint32_t out_t_nz, out_l_nz;
  int first;

  memset(dst, 0, 384 * sizeof(*dst));
  if (!block->is_i4x4) {  // parse DC
    int16_t dc[16] = {0};
    const int ctx = mb->nz_dc + left_mb->nz_dc;
    const int nz = q_read(token_br, 1, bands[1], ctx, q->y2_mat, 0, dc);
    mb->nz_dc = left_mb->nz_dc = (nz > 0);
    if (nz > 1) {  // more than just the DC -> perform the full transform
      VP8TransformWHT(dc, dst);
    } else {  // only DC is non-zero -> inlined simplified transform
      int i;
      const int dc0 = (dc[0] + 3) >> 3;
      for (i = 0; i < 16 * 16; i += 16) dst[i] = dc0;
    }
    first = 1;
    ac_proba = bands[0];
  } else {
    first = 0;
    ac_proba = bands[3];
  }

  tnz = mb->nz & 0x0f;
  lnz = left_mb->nz & 0x0f;
#pragma clang loop unroll(disable)
  for (y = 0; y < 4; ++y) {
    int l = lnz & 1;
    if (!(tnz & 14) && four_empty(token_br, first ? 0 : 3, l + (tnz & 1))) {
      // An intra16 block may still have DC from the Walsh transform.
      unsigned z = (dst[0] != 0) * 64 + (dst[16] != 0) * 16 +
                   (dst[32] != 0) * 4 + (dst[48] != 0);
      non_zero_y = (non_zero_y << 8) + z;
      dst += 64;
      lnz >>= 1;
      tnz = 0;
      continue;
    }
    uint32_t nz_coeffs = 0;
#pragma clang loop unroll(disable)
    for (x = 0; x < 4; ++x) {
      const int ctx = l + (tnz & 1);
      const int nz =
          q_read(token_br, first ? 0 : 3, ac_proba, ctx, q->y1_mat, first, dst);
      l = (nz > first);
      tnz = (tnz >> 1) | (l << 7);
      nz_coeffs = NzCodeBits(nz_coeffs, nz, dst[0] != 0);
      dst += 16;
    }
    tnz >>= 4;
    lnz = (lnz >> 1) | (l << 7);
    non_zero_y = (non_zero_y << 8) | nz_coeffs;
  }
  out_t_nz = tnz;
  out_l_nz = lnz >> 4;

#pragma clang loop unroll(disable)
  for (ch = 0; ch < 4; ch += 2) {
    uint32_t nz_coeffs = 0;
    tnz = mb->nz >> (4 + ch);
    lnz = left_mb->nz >> (4 + ch);
    if (!((lnz | tnz) & 2) && four_empty(token_br, 2, (lnz & 1) + (tnz & 1))) {
      dst += 64;
      continue;
    }
#pragma clang loop unroll(disable)
    for (y = 0; y < 2; ++y) {
      int l = lnz & 1;
#pragma clang loop unroll(disable)
      for (x = 0; x < 2; ++x) {
        const int ctx = l + (tnz & 1);
        const int nz = q_read(token_br, 2, bands[2], ctx, q->uv_mat, 0, dst);
        l = (nz > 0);
        tnz = (tnz >> 1) | (l << 3);
        nz_coeffs = NzCodeBits(nz_coeffs, nz, dst[0] != 0);
        dst += 16;
      }
      tnz >>= 2;
      lnz = (lnz >> 1) | (l << 5);
    }
    // Note: we don't really need the per-4x4 details for U/V blocks.
    non_zero_uv |= nz_coeffs << (4 * ch);
    out_t_nz |= (tnz << 4) << ch;
    out_l_nz |= (lnz & 0xf0) << ch;
  }
  mb->nz = out_t_nz;
  left_mb->nz = out_l_nz;

  block->non_zero_y = non_zero_y;
  block->non_zero_uv = non_zero_uv;

  // We look at the mode-code of each block and check if some blocks have less
  // than three non-zero coeffs (code < 2). This is to avoid dithering flat and
  // empty blocks.
  block->dither = (non_zero_uv & 0xaaaa) ? 0 : q->dither;

  *original = local;
  return !(non_zero_y | non_zero_uv);  // will be used for further optimization
}

//------------------------------------------------------------------------------
// Main loop

QI int read_macro(VP8Decoder* const dec, Reader* restrict token_br) {
  VP8MB* const left = dec->mb_info - 1;
  VP8MB* const mb = dec->mb_info + dec->mb_x;
  VP8MBData* const block = dec->mb_data + dec->mb_x;
  int skip = dec->use_skip_proba ? block->skip : 0;

  if (!skip) {
    skip = qresidual(dec, mb, token_br);
  } else {
    left->nz = mb->nz = 0;
    if (!block->is_i4x4) {
      left->nz_dc = mb->nz_dc = 0;
    }
    block->non_zero_y = 0;
    block->non_zero_uv = 0;
    block->dither = 0;
  }

  if (dec->filter_type > 0) {  // store filter info
    VP8FInfo* const finfo = dec->f_info + dec->mb_x;
    *finfo = dec->fstrengths[block->segment][block->is_i4x4];
    finfo->f_inner |= !skip;
  }

  return !token_br->eof;
}
