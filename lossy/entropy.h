/* Copyright 2011 Google Inc. All Rights Reserved.
 * Adapted for QuickWebP. See third_party/libwebp/COPYING and PATENTS. */
#include <arm_neon.h>
#include "lossy/boolean.h"
QINLINE int lastpos(const int16_t* a) {
  int8x16_t b = vcombine_s8(vqmovn_s16(vld1q_s16(a)), vqmovn_s16(vld1q_s16(a + 8)));
  uint64_t bits = vget_lane_u64(
      vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(vmvnq_u8(vceqzq_s8(b))), 4)), 0);
  return bits ? 15 - (__builtin_clzll(bits) >> 2) : -1;
}

// One symbol records the coefficient path and its context. Large
// magnitudes need one or two extra symbols for their fixed suffix.
typedef struct {
  size_t used;
  int simple, skips;
  uint32_t cnt[NUM_TYPES * NUM_BANDS * NUM_CTX][16];
} SymPart;
enum {
  QCTX = NUM_TYPES * NUM_BANDS * NUM_CTX,
  QFIXED = QCTX * 16,
  QMORE = QFIXED + 124,
  QLAST = QMORE + 32,
  QEND = QLAST + 128
};
static inline int qidx(int t, int b, int c) { return t * 24 + b * 3 + c; }

static uint16_t* emit_block(uint16_t* restrict d, uint32_t (*restrict cnt)[16], int type, int ctx,
                            const int16_t* restrict a, int i, int nz) {
  int id = qidx(type, i, ctx);
  if (!nz) {
    cnt[id][0]++;
    *d++ = 16 * id;
    return d;
  }
  const int last = lastpos(a);
  for (;;) {
    unsigned v = abs((int)a[i]);
    int sign = a[i] < 0;
    uint32_t* c = cnt[id];
    if (v <= 4) {
      ++c[v + 2];
      *d++ = 16 * id + (v ? 2 * v + sign : 1);
    } else {
      unsigned cat = (v >= 7) + (v >= 11) + (v >= 19) + (v >= 35) + (v >= 67);
      ++c[cat + 7];
      *d++ = 16 * id + 10 + cat;
      if (v < 67)
        *d++ = QFIXED + 2 * (v - 5) + sign;
      else {
        unsigned tail = v - 67;
        *d++ = QMORE + (tail >> 6);
        *d++ = QLAST + ((tail & 63) * 2) + sign;
      }
    }
    if (++i == 16) return d;
    id = qidx(type, VP8EncBands[i], (v > 0) + (v > 1));
    if (i > last) {
      ++cnt[id][0];
      *d++ = 16 * id;
      return d;
    }
  }
}
// Nonzero flags in raster order. Shift the interior bits and splice in
// the right/bottom edges of the left/top neighbors to form each context.
static uint16_t* emit_macro(SymPart* restrict s, uint16_t* restrict d, const Macro* m, int i16) {
  const VP8ModeScore* rd = &m->rd;
  const unsigned top = m->nz[1], left = m->nz[0], nz = rd->nz;
  unsigned above =
      ((nz << 4) & 0xfff0) | ((top >> 12) & 15) | ((nz << 2) & 0xcc0000) | ((top >> 2) & 0x330000);
  unsigned side = ((nz << 1) & 0xaaeeee) | ((left >> 3) & 0x1111) | ((left >> 1) & 0x550000);
  if (i16) d = emit_block(d, s->cnt, 1, (top >> 24) + m->nz[2], rd->y_dc_levels, 0, nz >> 24);
  for (int j = 0; j < 16; ++j) {
    int ctx = ((above >> j) & 1) + ((side >> j) & 1);
    d = emit_block(d, s->cnt, i16 ? 0 : 3, ctx, rd->y_ac_levels[j], i16, (nz >> j) & 1);
  }
  for (int j = 0; j < 8; ++j) {
    int ctx = ((above >> (j + 16)) & 1) + ((side >> (j + 16)) & 1);
    d = emit_block(d, s->cnt, 2, ctx, rd->uv_levels[j], 0, (nz >> (j + 16)) & 1);
  }
  return d;
}
static QWord fixed[QEND - QFIXED];
static __attribute__((constructor)) void suffix_table(void) {
  for (int i = QFIXED; i < QEND; i++) {
    PathBits p = {{0}, 0};
    if (i < QMORE) {
      int v = 5 + (i - QFIXED) / 2;
      if (v < 7)
        qadd(&p, 159, v == 6);
      else if (v < 11) {
        qadd(&p, 165, v >= 9);
        qadd(&p, 145, !(v & 1));
      } else {
        int cat = (v >= 19) + (v >= 35);
        const uint8_t* t = cat == 0 ? VP8Cat3 : cat == 1 ? VP8Cat4 : VP8Cat5;
        int n = 3 + cat;
        unsigned rest = v - (3 + (8 << cat));
        for (int b = n - 1; b >= 0; --b) qadd(&p, *t++, (rest >> b) & 1);
      }
      qadd(&p, 128, i & 1);
    } else if (i < QLAST) {
      for (int k = 0; k < 5; k++) qadd(&p, VP8Cat6[k], ((i - QMORE) >> (4 - k)) & 1);
    } else {
      for (int k = 0; k < 6; k++) qadd(&p, VP8Cat6[k + 5], ((i - QLAST) >> (6 - k)) & 1);
      qadd(&p, 128, i & 1);
    }
    qmake(fixed + (i - QFIXED), p.code, p.pos);
  }
}
static uint32_t qfreq(unsigned a, unsigned b) {
  unsigned n = a + b;
  while (n > 65535) {
    n >>= 1;
    b >>= 1;
  }
  return (n << 16) | b;
}
// Count leaves once during symbol generation. Recover branch frequencies
// for the probability update by adding the corresponding subtrees. The
// end-of-block test is implicit immediately after a zero coefficient.
static void* qmerge(VP8Encoder* enc, SymPart* parts, int kparts, const void** tab, wll_mem* mem,
                    int jobs, int update) {
  int flags0[QCTX], hot0[QCTX];
  int* flags = flags0;
  int* hot = hot0;
  enum { HOT_MIN = 8 };
  for (int i = 0; i < QCTX; ++i) {
    unsigned v[16] = {0};
    for (int j = 0; j < kparts; ++j) {
      for (int k = 0; k < 16; k++) v[k] += parts[j].cnt[i][k];
    }
    unsigned* f = enc->proba.stats[i / 24][(i / 3) % 8][i % 3];
    unsigned* x = v + 2;
    unsigned flag = (v[0] != 0) + 2 * (x[0] != 0);
    unsigned hflag = (v[0] >= HOT_MIN) + 2 * (x[0] >= HOT_MIN);
    for (int k = 1; k <= 4; k++) {
      if (x[k]) flag |= 3u << (k * 2);
      if (x[k] >= 2 * HOT_MIN) hflag |= 3u << (k * 2);
    }
    for (int k = 5; k < 11; k++) {
      if (x[k]) flag |= 1u << (k + 5);
      if (x[k] >= HOT_MIN) hflag |= 1u << (k + 5);
    }
    flags[i] = flag;
    hot[i] = hflag;
    unsigned b = x[7] + x[8], c = x[9] + x[10], d = b + c;
    unsigned e = x[5] + x[6], g = d + e;
    unsigned h = x[3] + x[4], u = x[2] + h, z = g + u;
    unsigned nz = x[1] + z;
    f[0] = qfreq(v[0], has_eob(i) ? nz + x[0] : 0);
    f[1] = qfreq(x[0], nz);
    f[2] = qfreq(x[1], z);
    f[3] = qfreq(u, g);
    f[4] = qfreq(x[2], h);
    f[5] = qfreq(x[3], x[4]);
    f[6] = qfreq(e, d);
    f[7] = qfreq(x[5], x[6]);
    f[8] = qfreq(b, c);
    f[9] = qfreq(x[7], x[8]);
    f[10] = qfreq(x[9], x[10]);
  }
  if (update) FinalizeTokenProbas(&enc->proba);
  const uint8_t* p = (const uint8_t*)enc->proba.coeffs;
  int hoff[QCTX + 1] = {0}, poff[QCTX + 1] = {0};
  for (int i = 0; i < QCTX; i++) {
    hoff[i + 1] = hoff[i] + __builtin_popcount(hot[i]);
    poff[i + 1] = poff[i] + __builtin_popcount(flags[i]);
  }
  int* hoffsets = hoff;
  int* poffsets = poff;
  size_t hcount = hoff[QCTX];
  size_t pcount = poff[QCTX] ? poff[QCTX] : 1;
  size_t qbytes = hcount * sizeof(QWord32);
  size_t pbytes = pcount * sizeof(PathBits);
  uint8_t* slab = wll_mem_alloc(mem, qbytes + pbytes);
  if (!slab) return NULL;
  QWord32* qtables = (QWord32*)slab;
  PathBits* paths = (PathBits*)(slab + qbytes);
  parts[0].simple = (hcount == 0);
  int tjobs = hcount >= 32 ? jobs : 1;
  qw_apply(tjobs, ^(size_t l) {
    for (int i = l; i < QCTX; i += tjobs) {
      unsigned f = flags[i];
      if (!f) continue;
      unsigned h = hot[i];
      int pi = poffsets[i];
      if (h) {
        int hi = hoffsets[i];
        QWord32* out[16];
        for (unsigned bits = h; bits; bits &= bits - 1) {
          int k = __builtin_ctz(bits);
          out[k] = qtables + hi++;
          tab[i * 16 + k] = out[k]->step;
        }
        unsigned ov = qtree32(out, i, h, p + 11 * i);
        f = (f & ~h) | ov;
      }
      for (unsigned bits = f; bits; bits &= bits - 1) {
        int k = __builtin_ctz(bits);
        PathBits* dst = paths + pi++;
        *dst = qpath(p + 11 * i, i, k);
        tab[i * 16 + k] = (const void*)((uintptr_t)dst | 1u);
      }
    }
  });
  for (int i = QFIXED; i < QEND; i++)
    tab[i] = (const void*)((uintptr_t)fixed[i - QFIXED].step | 2u);
  return slab;
}
// Table pointers use the two low bits as tags. Common paths use a
// 32-bit transition, rare or wide paths use tag 1 and fixed suffixes
// use tag 2. Every element in each table is at least 4-byte aligned.
_Static_assert(_Alignof(PathBits) >= 4 && _Alignof(QWord32) >= 4 &&
               _Alignof(QWord) >= 4, "VP8 token table alignment");

QINLINE void emit_path(QBits* q, uintptr_t raw) {
  const PathBits* p = (const PathBits*)(raw & ~(uintptr_t)3u);
  for (int k = 0; k < p->pos; k++) {
    unsigned t = single[p->code[k]][q->r];
    unsigned s = (t >> 7) & 7;
    q->v = (q->v + (t >> 10)) << s;
    q->n += s;
    q->r = t & 127;
    if (q->n > 32) flush32(q);
  }
}
// Each partition interleaves whole rows. A 1024-symbol batch fits in
// 8192 output bytes even if every symbol shifts by the maximum 49 bits.
// That leaves room for 32 pending bits and the final eight-byte store.
static int qout(VP8BitWriter* bw, QBits* state, int simple, const Row* rows, int first, int endrow,
                int step, const void* const* tab, int last) {
  QBits q = *state;
  size_t used = 0;
  for (int y = first; y < endrow; y += step) used += rows[y].used;
  if (!reserve(&q, used / 2 + 8192)) return 0;
  q.r -= 128;
  for (int y = first; y < endrow; y += step) {
    const Row* a = rows + y;
    size_t j = 0;
    while (j < a->used) {
      if ((size_t)(q.ptr - q.base) + 8192 > q.cap && !reserve(&q, 8192)) {
        *state = q;
        return 0;
      }
      size_t end = j + 1024 < a->used ? j + 1024 : a->used;
      if (simple) {
        for (; j < end; j++) {
          unsigned id = a->sym[j];
          const uintptr_t raw = (uintptr_t)tab[id];
          if (raw & 1u) {
            emit_path(&q, raw);
          } else {
            apply_token(&q, (const uint64_t*)(raw & ~(uintptr_t)3u));
          }
        }
      } else {
        for (; j < end; j++) {
          const uintptr_t raw = (uintptr_t)tab[a->sym[j]];
          if (__builtin_expect(!(raw & 3u), 1)) {
            const uint32_t t = ((const uint32_t*)raw)[q.r];
            const unsigned s = (t >> 7) & 31;
            q.v = (q.v << s) + (t >> 12);
            q.r = t & 127;
            q.n += s;
            if (q.n > 32) flush32(&q);
          } else if (raw & 1u) {
            emit_path(&q, raw);
          } else {
            apply_token(&q, (const uint64_t*)(raw & ~(uintptr_t)3u));
          }
        }
      }
    }
  }
  q.r += 128;
  if (last) {
    finish_tokens(&q, bw);
    q.base = NULL;
  }
  *state = q;
  return 1;
}
