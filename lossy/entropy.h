/* Copyright 2011 Google Inc. All Rights Reserved.
 * Adapted for QuickWebP. See third_party/libwebp/COPYING and PATENTS. */
#include <arm_neon.h>
// The low eight bits belong to the current interval. Keep up to 31
// additional bits between triples of decisions. Three shifts add at most
// 21 bits, so a 64-bit accumulator has space even for a carry.
typedef struct {
  uint64_t v;
  unsigned r, n;
  uint8_t *base, *ptr;
  size_t cap;
} QBits;
#define QINLINE static inline __attribute__((always_inline))
static
    __attribute__((noinline)) void carry(uint8_t* restrict p, uint8_t* base) {
  while (p > base && ++*--p == 0) {
  }
}
QINLINE void flush32(QBits* q) {
  unsigned n = q->n - 32;
  const uint64_t v = q->v >> (n + 8);
  if (__builtin_expect(v >> 32, 0)) carry(q->ptr, q->base);
  uint32_t w = __builtin_bswap32((uint32_t)v);
  memcpy(q->ptr, &w, 4);
  q->ptr += 4;
  q->n = n;
  q->v &= (UINT64_C(1) << (n + 8)) - 1;
}
static int reserve(QBits* q, size_t n) {
  const size_t pos = q->ptr ? (size_t)(q->ptr - q->base) : 0;
  if (n <= q->cap - pos) return 1;
  size_t want = n + pos > q->cap * 2 ? n + pos : q->cap * 2;
  uint8_t* out = realloc(q->base, want);
  if (!out) return 0;
  q->ptr = out + pos;
  q->base = out;
  q->cap = want;
  return 1;
}
static void finish(QBits* q, VP8BitWriter* bw) {
  while (q->n > 8) {
    q->n -= 8;
    uint64_t v = q->v >> (q->n + 8);
    if (v >> 8) carry(q->ptr, q->base);
    *q->ptr++ = (uint8_t)v;
    q->v &= (UINT64_C(1) << (q->n + 8)) - 1;
  }
  bw->range = q->r - 1;
  bw->value = (int)q->v;
  bw->nb_bits = (int)q->n - 8;
  bw->run = 0;
  bw->buf = q->base;
  bw->max_pos = q->cap;
  bw->pos = q->ptr - q->base;
  while (bw->pos && bw->buf[bw->pos - 1] == 255) {
    --bw->pos;
    bw->run++;
  }
}
QINLINE int lastpos(const int16_t* a) {
  int8x16_t b =
      vcombine_s8(vqmovn_s16(vld1q_s16(a)), vqmovn_s16(vld1q_s16(a + 8)));
  uint64_t bits =
      vget_lane_u64(vreinterpret_u64_u8(vshrn_n_u16(
                        vreinterpretq_u16_u8(vmvnq_u8(vceqzq_s8(b))), 4)),
                    0);
  return bits ? 15 - (__builtin_clzll(bits) >> 2) : -1;
}

// A symbol is an index into a table of (probability, bit) pairs.
// The first 96 contexts use eleven adaptive probabilities each. The rest
// are fixed probabilities for coefficient suffixes and signs.
typedef struct {
  uint16_t* sym;
  size_t used, cap;
  uint32_t cnt[NUM_TYPES * NUM_BANDS * NUM_CTX][16];
} SymPart;
enum {
  QCTX = NUM_TYPES * NUM_BANDS * NUM_CTX,
  QFIXED = QCTX * 22,
  QEND = QFIXED + 512
};
#define EMIT_FIX(p, b) (QFIXED + (p) * 2 + (b))
static inline int qidx(int t, int b, int c) { return t * 24 + b * 3 + c; }

static uint16_t* emit_block(uint16_t* restrict d, uint32_t (*restrict cnt)[16],
                            int type, int ctx, const int16_t* restrict a, int i,
                            int nz) {
  int id = qidx(type, i, ctx);
  if (!nz) {
    cnt[id][0]++;
    *d++ = 22 * id;
    return d;
  }
  const int last = lastpos(a);
  int previous = 1;
  for (;;) {
    unsigned v = abs((int)a[i]);
    int sign = a[i] < 0;
    uint32_t* c = cnt[id];
    unsigned k = id * 22;
    *d = k + 1;
    d += previous;
    c[1] += !previous;
    *d++ = k + 2 + (v > 0);
    if (v == 0) {
      ++c[2];
    } else {
      *d++ = k + 4 + (v > 1);
      unsigned group = 0;
      if (v > 1) {
        *d++ = k + 6 + (v > 4);
        if (v <= 4) {
          *d++ = k + 8 + (v != 2);
          if (v != 2) *d++ = k + 10 + (v == 4);
        } else {
          *d++ = k + 12 + (v > 10);
          if (v <= 10) {
            *d++ = k + 14 + (v > 6);
            if (v <= 6)
              *d++ = EMIT_FIX(159, v == 6);
            else {
              *d++ = EMIT_FIX(165, v >= 9);
              *d++ = EMIT_FIX(145, !(v & 1));
            }
          } else {
            group = (v >= 19) + (v >= 35) + (v >= 67);
            *d++ = k + 16 + (group >> 1);
            *d++ = k + 18 + group;
            const uint8_t* tab = group < 2 ? (group ? VP8Cat4 : VP8Cat3)
                                           : (group == 2 ? VP8Cat5 : VP8Cat6);
            int b = group == 3 ? 11 : group + 3;
            unsigned u = v - (3 + (8u << group));
            while (b > 0) *d++ = EMIT_FIX(*tab++, (u >> --b) & 1);
          }
        }
      }
      ++c[(v <= 4 ? v : v <= 10 ? 5 + (v > 6) : 7 + group) + 2];
      *d++ = EMIT_FIX(128, sign);
    }
    if (++i == 16) return d;
    id = qidx(type, VP8EncBands[i], (v > 0) + (v > 1));
    previous = v > 0;
    if (i > last) {
      ++cnt[id][0];
      *d++ = id * 22;
      return d;
    }
  }
}
// Nonzero flags in raster order. Shift the interior bits and splice in
// the right/bottom edges of the left/top neighbors to form each context.
static uint16_t* emit_macro(SymPart* restrict s, uint16_t* restrict d,
                            const Macro* m, int i16) {
  const VP8ModeScore* rd = &m->rd;
  const unsigned top = m->nz[1], left = m->nz[0], nz = rd->nz;
  unsigned above = ((nz << 4) & 0xfff0) | ((top >> 12) & 15) |
                   ((nz << 2) & 0xcc0000) | ((top >> 2) & 0x330000);
  unsigned side = ((nz << 1) & 0xaaeeee) | ((left >> 3) & 0x1111) |
                  ((left >> 1) & 0x550000);
  if (i16)
    d = emit_block(d, s->cnt, 1, (top >> 24) + m->nz[2], rd->y_dc_levels, 0,
                   nz >> 24);
  for (int j = 0; j < 16; ++j) {
    int ctx = ((above >> j) & 1) + ((side >> j) & 1);
    d = emit_block(d, s->cnt, i16 ? 0 : 3, ctx, rd->y_ac_levels[j], i16,
                   (nz >> j) & 1);
  }
  for (int j = 0; j < 8; ++j) {
    int ctx = ((above >> (j + 16)) & 1) + ((side >> (j + 16)) & 1);
    d = emit_block(d, s->cnt, 2, ctx, rd->uv_levels[j], 0,
                   (nz >> (j + 16)) & 1);
  }
  return d;
}
static int qtally(SymPart* s, VP8Encoder* enc, const Macro* a, int i, int first,
                  int end) {
  const int w = enc->mb_w, p = enc->num_parts;
  size_t cap = s->cap;
  size_t pos = 0;
  for (int y = first + i; y < end; y += p) {
    for (int x = 0; x < w; ++x) {
      int j = y * w + x;
      const VP8MBInfo* mb = enc->mb_info + j;
      if (enc->proba.use_skip_proba && mb->skip) continue;
      if (pos + 8192 > cap) {
        cap *= 2;
        // The shared cache belongs to the calling thread. Grow this
        // partition privately, then return it to the cache after joining.
        uint16_t* tmp = wll_mem_alloc(NULL, cap * sizeof(*tmp));
        if (!tmp) return 0;
        memcpy(tmp, s->sym, pos * sizeof(*tmp));
        wll_mem_free(NULL, s->sym);
        s->sym = tmp;
      }
      pos = emit_macro(s, s->sym + pos, a + (j - first * w), mb->type) - s->sym;
    }
  }
  s->cap = cap;
  s->used = pos;
  return 1;
}
typedef struct {
  uint16_t f;
  int16_t add;
  int32_t flag;
} QWord;
static void qinit(QWord* w, int prob) {
  w[0] = (QWord){prob, 256 - prob, 0};
  w[1] = (QWord){256 - prob, prob - 1, -1};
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
static void qmerge(VP8Encoder* enc, SymPart* parts, QWord* tab) {
  for (int i = 0; i < QCTX; ++i) {
    unsigned v[16] = {0};
    for (int j = 0; j < enc->num_parts; ++j) {
      for (int k = 0; k < 16; k++) v[k] += parts[j].cnt[i][k];
    }
    unsigned* f = enc->proba.stats[i / 24][(i / 3) % 8][i % 3];
    unsigned* x = v + 2;
    unsigned b = x[7] + x[8], c = x[9] + x[10], d = b + c;
    unsigned e = x[5] + x[6], g = d + e;
    unsigned h = x[3] + x[4], u = x[2] + h, z = g + u;
    unsigned nz = x[1] + z;
    f[0] = qfreq(v[0], nz + x[0] - v[1]);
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
  FinalizeTokenProbas(&enc->proba);
  const uint8_t* p = (const uint8_t*)enc->proba.coeffs;
  for (int i = 0; i < QFIXED / 2; i++) qinit(tab + 2 * i, p[i]);
  for (int i = 0; i < 256; i++) qinit(tab + QFIXED + i * 2, i);
}
// Precompute the two affine forms of the VP8 split. For a one bit
// exchange the chosen and discarded intervals and advance the low bound.
QINLINE void qapply(QBits* q, QWord code) {
  unsigned t = q->r * code.f + code.add;
  unsigned s = __builtin_clz(t) - 16;
  unsigned raw = t >> 8;
  q->v = (q->v + ((q->r - raw) & code.flag)) << s;
  q->r = raw << s;
  q->n += s;
}
static int qout(VP8BitWriter* bw, QBits* state, const SymPart* a,
                const QWord* tab, int last) {
  QBits q = *state;
  if (!reserve(&q, a->used / 5 + 8192)) return 0;
  size_t j = 0;
  while (j + 6 <= a->used) {
    if ((size_t)(q.ptr - q.base) + 8192 > q.cap && !reserve(&q, 8192)) {
      *state = q;
      return 0;
    }
    size_t end = j + 8184 < a->used ? j + 8184 : a->used;
    for (; j + 6 <= end; j += 6) {
      for (int k = 0; k < 6; k++) {
        qapply(&q, tab[a->sym[j + k]]);
        if (k % 3 == 2 && q.n >= 32) flush32(&q);
      }
    }
  }
  for (; j < a->used; ++j) {
    qapply(&q, tab[a->sym[j]]);
    if (q.n >= 32) flush32(&q);
  }
  if (last) {
    finish(&q, bw);
    q.base = NULL;
  }
  *state = q;
  return 1;
}
