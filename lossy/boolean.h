/* Copyright 2011 Google Inc. All Rights Reserved.
 * Adapted for QuickWebP. See third_party/libwebp/COPYING and PATENTS. */
#include <arm_neon.h>
#ifndef QUICKWEBP_BOOLEAN_H
#define QUICKWEBP_BOOLEAN_H
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "src/utils/bit_writer_utils.h"

// The low eight bits belong to the current interval. Keep up to 32
// additional bits between symbols plus one bit for a possible carry.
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
// Coefficient streams stand alone. Emit the low endpoint of the final
// arithmetic interval, with the eight bits needed by a reader and zero
// fill to a full 32-bit word. This also keeps word-at-a-time readers on
// their regular path for the last intra16 block of each partition.
static void finish_tokens(QBits* q, VP8BitWriter* bw) {
  const size_t pos = (size_t)(q->ptr - q->base);
  const unsigned bits = q->n + 8;
  assert(bits >= 8 && bits <= 40 && q->cap - pos >= 8);
  if (q->v >> bits) carry(q->ptr, q->base);
  const uint64_t tail = __builtin_bswap64(q->v << (64 - bits));
  memcpy(q->ptr, &tail, 8);
  bw->buf = q->base;
  bw->max_pos = q->cap;
  bw->pos = (pos + (bits + 7) / 8 + 3) & ~(size_t)3;
  bw->nb_bits = -8;
  bw->run = 0;
}
// For each possible initial range, precompute the equivalent of a whole
// path in the VP8 boolean coder. Each entry contains the final range minus
// 128 (bits 0-6), shift (7-12), and the increment to the shifted value.
// Eight lanes use 32-bit increments. Recompute the few wider ones exactly.
typedef struct {
  uint64_t step[128];
} QWord;
typedef struct {
  uint32_t step[128];
} QWord32;
static void qplain(QWord* out, const uint16_t* code, int count) {
  for (unsigned r = 128; r < 256; r++) {
    unsigned width = r, s = 0;
    uint64_t delta = 0;
    for (int k = 0; k < count; k++) {
      unsigned split = 1 + (((width - 1) * (code[k] >> 1)) >> 8);
      int bit = code[k] & 1;
      width = bit ? width - split : split;
      unsigned shift = __builtin_clz(width) - 24;
      width <<= shift;
      s += shift;
      delta = (delta + (bit ? split : 0)) << shift;
    }
    // A symbol has at most seven decisions. The first six shift by at
    // most 42 bits. For a longer total, enough low bits of delta are
    // therefore zero to fit it exactly in the 51-bit slot.
    if (s > 43) delta >>= s - 43;
    out->step[r - 128] = (width - 128) + (s << 7) + (delta << 13);
  }
}
typedef struct {
  uint16x8_t width, shift;
  uint32x4_t a, b;
} Run8;
QINLINE Run8 start8(int i) {
  static const uint16_t w[8] = {128, 129, 130, 131, 132, 133, 134, 135};
  Run8 q = {vaddq_u16(vld1q_u16(w), vdupq_n_u16(i)), vdupq_n_u16(0),
            vdupq_n_u32(0), vdupq_n_u32(0)};
  return q;
}
QINLINE Run8 move8(Run8 q, int prob, int bit) {
  int m = bit ? 256 - prob : prob;
  int add = bit ? prob - 1 : 256 - prob;
  uint16x8_t w = vshrq_n_u16(vmlaq_n_u16(vdupq_n_u16(add), q.width, m), 8);
  uint16x8_t off = bit ? vsubq_u16(q.width, w) : vdupq_n_u16(0);
  int16x8_t s = vreinterpretq_s16_u16(vsubq_u16(vclzq_u16(w), vdupq_n_u16(8)));
  q.width = vshlq_u16(w, s);
  q.shift = vaddq_u16(q.shift, vreinterpretq_u16_s16(s));
  q.a =
      vshlq_u32(vaddw_u16(q.a, vget_low_u16(off)), vmovl_s16(vget_low_s16(s)));
  q.b = vshlq_u32(vaddw_high_u16(q.b, off), vmovl_high_s16(s));
  return q;
}
QINLINE void put4(uint64_t* out, uint16x4_t lo, uint32x4_t hi) {
  uint32x4_t bits = vmovl_u16(lo);
  vst1q_u64(out, vsliq_n_u64(vmovl_u32(vget_low_u32(bits)),
                             vmovl_u32(vget_low_u32(hi)), 13));
  vst1q_u64(out + 2, vsliq_n_u64(vmovl_high_u32(bits), vmovl_high_u32(hi), 13));
}
QINLINE void put8(uint64_t* out, Run8 q) {
  uint16x8_t lo =
      vorrq_u16(vsubq_u16(q.width, vdupq_n_u16(128)), vshlq_n_u16(q.shift, 7));
  put4(out, vget_low_u16(lo), q.a);
  put4(out + 4, vget_high_u16(lo), q.b);
}
QINLINE void put8_32(uint32_t* out, Run8 q) {
  uint16x8_t lo =
      vorrq_u16(vsubq_u16(q.width, vdupq_n_u16(128)), vshlq_n_u16(q.shift, 7));
  vst1q_u32(out, vsliq_n_u32(vmovl_u16(vget_low_u16(lo)), q.a, 12));
  vst1q_u32(out + 4, vsliq_n_u32(vmovl_high_u16(lo), q.b, 12));
}
static void qmake(QWord* out, const uint16_t* code, int count) {
  for (int i = 0; i < 128; i += 8) {
    Run8 q = start8(i);
    for (int k = 0; k < count; k++) q = move8(q, code[k] >> 1, code[k] & 1);
    if (__builtin_expect(vmaxvq_u16(q.shift) > 24, 0)) {
      qplain(out, code, count);
      return;
    }
    put8(out->step + i, q);
  }
}
typedef struct {
  uint16_t code[7];
  int pos;
} PathBits;
QINLINE void qadd(PathBits* p, int prob, int bit) {
  assert(p->pos < 7);
  p->code[p->pos++] = 2 * prob + bit;
}
// Only the first coefficient can have context zero without following
// a zero. It starts at band one for Intra16 AC, band zero otherwise.
static inline int has_eob(int i) {
  return (i % 3) || (i / 3 % 8 == (i / 24 == 0));
}
static PathBits qpath(const uint8_t* p, int i, int k) {
  const int full = has_eob(i);
  PathBits path = {{0}, 0};
  if (full) qadd(&path, p[0], k != 0);
  if (k) {
    qadd(&path, p[1], k > 1);
    if (k > 1) {
      qadd(&path, p[2], k >= 4);
      if (k >= 4) {
        qadd(&path, p[3], k >= 10);
        if (k < 10) {
          qadd(&path, p[4], k >= 6);
          if (k >= 6) qadd(&path, p[5], k >= 8);
        } else {
          qadd(&path, p[6], k >= 12);
          if (k < 12)
            qadd(&path, p[7], k >= 11);
          else {
            qadd(&path, p[8], k >= 14);
            qadd(&path, p[9 + (k >= 14)], k & 1);
          }
        }
      }
      if (k < 10) qadd(&path, 128, k & 1);
    }
  }
  return path;
}
// Build only the leaves seen in this frame, sharing the work along
// common prefixes. Leaves are EOB, zero, signed magnitudes 1-4, and the
// six category prefixes for larger magnitudes. k is the leaf number.
// A compact step packs the range and shift in 12 bits. Its 20-bit
// increment can accommodate at most 12 shifts plus 8 interval bits.
// Use individual decisions for the entire leaf if any lane is wider.
QINLINE void ladder_store32(QWord32** out, int k, Run8 q, int x,
                            unsigned* overflow) {
  if (__builtin_expect(vmaxvq_u16(q.shift) > 12, 0)) {
    *overflow |= 1u << k;
    return;
  }
  put8_32(out[k]->step + x, q);
}
QINLINE void ladder_signs32(QWord32** out, int k, Run8 q, int x,
                            unsigned* overflow) {
  ladder_store32(out, k, move8(q, 128, 0), x, overflow);
  ladder_store32(out, k + 1, move8(q, 128, 1), x, overflow);
}
static inline unsigned qtree32(QWord32** out, int id, unsigned have,
                               const uint8_t* p) {
  int full = has_eob(id);
  unsigned overflow = 0;
  for (int x = 0; x < 128; x += 8) {
    Run8 q = start8(x);
    if (have & 1) ladder_store32(out, 0, move8(q, p[0], 0), x, &overflow);
    if (have < 2) continue;
    if (full) q = move8(q, p[0], 1);
    if (have & 2) ladder_store32(out, 1, move8(q, p[1], 0), x, &overflow);
    if (have < 4) continue;
    q = move8(q, p[1], 1);
    if (have & 12) ladder_signs32(out, 2, move8(q, p[2], 0), x, &overflow);
    if (have < 16) continue;
    q = move8(q, p[2], 1);
    if (have & 1008) {
      Run8 z = move8(q, p[3], 0);
      if (have & 48) ladder_signs32(out, 4, move8(z, p[4], 0), x, &overflow);
      if (have & 960) {
        z = move8(z, p[4], 1);
        if (have & 192) ladder_signs32(out, 6, move8(z, p[5], 0), x, &overflow);
        if (have & 768) ladder_signs32(out, 8, move8(z, p[5], 1), x, &overflow);
      }
    }
    if (have < 1024) continue;
    q = move8(q, p[3], 1);
    if (have & 3072) {
      Run8 z = move8(q, p[6], 0);
      if (have & 1024) ladder_store32(out, 10, move8(z, p[7], 0), x, &overflow);
      if (have & 2048) ladder_store32(out, 11, move8(z, p[7], 1), x, &overflow);
    }
    if (have < 4096) continue;
    q = move8(q, p[6], 1);
    if (have & 12288) {
      Run8 z = move8(q, p[8], 0);
      if (have & 4096) ladder_store32(out, 12, move8(z, p[9], 0), x, &overflow);
      if (have & 8192) ladder_store32(out, 13, move8(z, p[9], 1), x, &overflow);
    }
    if (have < 16384) continue;
    q = move8(q, p[8], 1);
    if (have & 16384) ladder_store32(out, 14, move8(q, p[10], 0), x, &overflow);
    if (have & 32768) ladder_store32(out, 15, move8(q, p[10], 1), x, &overflow);
  }
  return overflow;
}
// Single decisions share the compact layout with longer paths. This
// lets all frames reuse the same tables for end-of-block and zero bits.
static uint32_t single[512][128];
static __attribute__((constructor)) void init_single(void) {
  for (int k = 0; k < 512; k++)
    for (unsigned i = 0; i < 128; i++) {
      unsigned w = i + 128, split = 1 + (((w - 1) * (k >> 1)) >> 8);
      unsigned a = (k & 1) ? w - split : split;
      unsigned s = __builtin_clz(a) - 24;
      single[k][i] =
          ((a << s) - 128) + (s << 7) + ((w - a) << (12 + s)) * (k & 1);
    }
}
QINLINE void apply_compact(QBits* q, uint32_t t) {
  const unsigned s = (t >> 7) & 31;
  q->v = (q->v << s) + (t >> 12);
  q->r = t & 127;
  q->n += s;
  if (q->n > 32) flush32(q);
}
QINLINE void apply_token(QBits* q, const uint64_t* code) {
  uint64_t t = code[q->r];
  unsigned s = (t >> 7) & 63;
  if (__builtin_expect(s > 23, 0)) {
    while (q->n > 8) {
      q->n -= 8;
      uint64_t v = q->v >> (q->n + 8);
      if (v >> 8) carry(q->ptr, q->base);
      *q->ptr++ = (uint8_t)v;
      q->v &= (UINT64_C(1) << (q->n + 8)) - 1;
    }
    if (s > 43) {
      q->v = (q->v << 43) + (t >> 13);
      q->n += 43;
      flush32(q);
      q->v <<= s - 43;
      q->n += s - 43;
      q->r = t & 127;
      return;
    }
  }
  q->v = (q->v << s) + (t >> 13);
  q->r = t & 127;
  q->n += s;
  if (q->n > 32) flush32(q);
}
#endif
