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
  int skips;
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

// A signed level determines the leaf within its context, the following
// one or two suffix symbols (if any), and the context for the next level.
// Keep the common part independent of the preset and the frame probabilities.
typedef struct {
  uint16_t leaf, suffix, tail;
  uint8_t words, next;
} LevelCode;

static LevelCode levels[2 * MAX_LEVEL + 1];

static __attribute__((constructor)) void init_levels(void) {
  for (int n = -MAX_LEVEL; n <= MAX_LEVEL; ++n) {
    const int v = abs(n), sign = n < 0;
    LevelCode z = {.words = 1, .next = (v > 0) + (v > 1)};
    if (v <= 4) {
      z.leaf = v ? 2 * v + sign : 1;
    } else {
      z.leaf = 10 + (v >= 7) + (v >= 11) + (v >= 19) + (v >= 35) + (v >= 67);
      if (v < 67) {
        z.suffix = QFIXED + 2 * (v - 5) + sign;
        z.words = 2;
      } else {
        z.suffix = QMORE + ((v - 67) >> 6);
        z.tail = QLAST + ((v - 67) & 63) * 2 + sign;
        z.words = 3;
      }
    }
    levels[MAX_LEVEL + n] = z;
  }
}

static uint16_t* emit_block(uint16_t* restrict d, uint32_t (*restrict cnt)[16], int type, int ctx,
                            const int16_t* restrict a, int i, int nz) {
  if (nz) {
    const int last = lastpos(a);
    do {
      const LevelCode z = levels[MAX_LEVEL + a[i]];
      const int id = qidx(type, VP8EncBands[i], ctx);
      ++cnt[id][z.leaf];
      // Each position has three reserved words, including the last
      // coefficient of the last block. The following write overwrites
      // unused suffixes. Only committed words count towards the row.
      d[0] = 16 * id + z.leaf;
      d[1] = z.suffix;
      d[2] = z.tail;
      d += z.words;
      ctx = z.next;
    } while (++i <= last);
    if (i == 16) return d;
  }
  const int id = qidx(type, VP8EncBands[i], ctx);
  ++cnt[id][0];
  *d++ = 16 * id;
  return d;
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
static QWord32 fixed[QEND - QFIXED];
static PathBits wide_suffix[QEND - QFIXED];
static const void* suffixes[QEND - QFIXED];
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
    // Use the same representation as an adaptive leaf, so a suffix
    // needs no special case in the output loop.
    QWord wide;
    qmake(&wide, p.code, p.pos);
    int id = i - QFIXED;
    suffixes[id] = fixed[id].step;
    for (int r = 0; r < 128; r++) {
      uint64_t t = wide.step[r];
      if (((t >> 7) & 63) > 12) {
        wide_suffix[id] = p;
        suffixes[id] = (const void*)((uintptr_t)(wide_suffix + id) | 1u);
        break;
      }
      fixed[id].step[r] = (uint32_t)((t & 4095) + ((t >> 13) << 12));
    }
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
    // The sign is bypass-coded. Combine the two signed leaves before
    // fitting the probabilities for magnitudes one through four.
    const unsigned x[11] = {v[1],  v[2] + v[3], v[4] + v[5], v[6] + v[7], v[8] + v[9], v[10],
                            v[11], v[12],       v[13],       v[14],       v[15]};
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
    // The first branch is either end-of-block or zero. Its transitions
    // are already available for every probability in the single table.
    hot[i] = hflag & ~(has_eob(i) ? 1u : 2u);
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
        tab[i * 16 + k] =
            dst->pos == 1 ? (const void*)single[dst->code[0]] : (const void*)((uintptr_t)dst | 1u);
      }
    }
  });
  memcpy(tab + QFIXED, suffixes, sizeof(suffixes));
  return slab;
}
// The low bit distinguishes a path of single decisions from a compact table.
_Static_assert(_Alignof(PathBits) >= 2 && _Alignof(QWord32) >= 2, "VP8 token table alignment");

QINLINE void emit_path(QBits* q, uintptr_t raw) {
  const PathBits* p = (const PathBits*)(raw & ~(uintptr_t)1u);
  for (int k = 0; k < p->pos; k++) apply_compact(q, single[p->code[k]][q->r]);
}
QINLINE void emit_one(QBits* q, uintptr_t raw) {
  if (__builtin_expect(!(raw & 1u), 1))
    apply_compact(q, ((const uint32_t*)raw)[q->r]);
  else
    emit_path(q, raw);
}

// Each range selects the next table entry in its own stream. Read two
// independent entries together so neither lookup has to wait on the other.
QINLINE void emit_pair(QBits* a, uintptr_t x, QBits* b, uintptr_t y) {
  if (__builtin_expect(!((x | y) & 1u), 1)) {
    const uint32_t u = ((const uint32_t*)x)[a->r];
    const uint32_t v = ((const uint32_t*)y)[b->r];
    apply_compact(a, u);
    apply_compact(b, v);
  } else {
    emit_one(a, x);
    emit_one(b, y);
  }
}

// VP8 allows 1, 2, 4 or 8 partitions. For two or more, this call owns
// adjacent partitions and advances both by one row at a time. A stripe
// can have an odd last row or no rows at all for one of the partitions.
// A batch of 1024 symbols needs at most 49 bits per symbol plus pending
// bits and the final eight-byte store. Reserve 8192 bytes per stream.
static int qout(VP8BitWriter* bw, QBits* state, const Row* rows, int first, int endrow, int step,
                const void* const* tab, int last) {
  const int pair = step > 1;
  size_t used_a = 0, used_b = 0;
  for (int y = first; y < endrow; y += step) {
    used_a += rows[y].used;
    if (pair && y + 1 < endrow) used_b += rows[y + 1].used;
  }
  if (!reserve(state, used_a / 2 + 8192) ||
      (pair && !reserve(state + 1, used_b / 2 + 8192)))
    return 0;
  QBits a = state[0], b = pair ? state[1] : (QBits){.r = 255};
  a.r -= 128;
  b.r -= 128;
  for (int y = first; y < endrow; y += step) {
    const Row* r = rows + y;
    const size_t na = r[0].used, nb = pair && y + 1 < endrow ? r[1].used : 0;
    const size_t common = na < nb ? na : nb;
    const size_t total = na > nb ? na : nb;
    size_t j = 0;
    while (j < total) {
      if ((size_t)(a.ptr - a.base) + 8192 > a.cap && !reserve(&a, 8192)) goto fail;
      if (pair && (size_t)(b.ptr - b.base) + 8192 > b.cap && !reserve(&b, 8192)) goto fail;
      const size_t stop = j + 1024;
      const size_t both = stop < common ? stop : common;
      for (; j < both; ++j)
        emit_pair(&a, (uintptr_t)tab[r[0].sym[j]], &b, (uintptr_t)tab[r[1].sym[j]]);
      // Only the longer row has symbols left once the common prefix ends.
      const size_t end = stop < total ? stop : total;
      if (na > nb) {
        for (; j < end; ++j) emit_one(&a, (uintptr_t)tab[r[0].sym[j]]);
      } else {
        for (; j < end; ++j) emit_one(&b, (uintptr_t)tab[r[1].sym[j]]);
      }
    }
  }
  a.r += 128;
  b.r += 128;
  if (last) {
    finish_tokens(&a, bw);
    a.base = NULL;
    if (pair) {
      finish_tokens(&b, bw + 1);
      b.base = NULL;
    }
  }
  state[0] = a;
  if (pair) state[1] = b;
  return 1;

fail:
  // A successful resize of one buffer can precede failure of the other.
  state[0] = a;
  if (pair) state[1] = b;
  return 0;
}
