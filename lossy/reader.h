/* Copyright 2011 Google Inc. All Rights Reserved.
 * Adapted for QuickWebP. See third_party/libwebp/COPYING and PATENTS. */
// The arithmetic code occupies the high byte of v. r is the full
// normalized interval width (128..255). n counts lookahead bits below it.
// Keep this representation across blocks, converting at row boundaries.
_Static_assert(BITS == 56, "64-bit VP8 reader required");
#define QI static inline __attribute__((always_inline))
#define QNO static __attribute__((noinline))
typedef struct {
  uint64_t v;
  unsigned r;
  int n;
  const uint8_t* src;
  const uint8_t* end;
  int eof;
  const void* tab;
} Reader;

QI Reader from_br(const VP8BitReader* br) {
  return (Reader){(uint64_t)br->value << (56 - br->bits),
                  br->range + 1,
                  br->bits,
                  br->buf,
                  br->buf_end,
                  br->eof,
                  NULL};
}
QI int save_br(VP8BitReader* br, const Reader* q) {
  br->value = q->v >> (56 - q->n);
  br->range = q->r - 1;
  br->bits = q->n;
  br->buf = q->src;
  br->eof = q->eof;
  return !q->eof;
}
QI void refill(Reader* r) {
  if (__builtin_expect(r->n < 0, 0)) {
    size_t rem = r->end - r->src;
    uint64_t v = 0;
    if (__builtin_expect(rem >= 8, 1)) {
      memcpy(&v, r->src, 8);
      v = __builtin_bswap64(v) >> 8;
      r->src += 7;
      r->n += 56;
    } else {
      if (rem) {
        memcpy(&v, r->src, rem);
        r->src += rem;
        v = __builtin_bswap64(v) >> (64 - rem * 8);
        r->n += (int)rem * 8;
      } else {
        r->eof = 1;
        r->n += 56;
      }
    }
    r->v |= v << (56 - r->n);
  }
}
QI int nofill(Reader* restrict q, unsigned p) {
  unsigned width = q->r;
  unsigned split = ((width - 1) * p >> 8) + 1;
  uint64_t cut = (uint64_t)split << 56;
  int bit = q->v >= cut;
  unsigned next = bit ? width - split : split;
  int shift = __builtin_clz(next) - 24;
  q->v = (q->v - (bit ? cut : 0)) << shift;
  q->r = next << shift;
  q->n -= shift;
  return bit;
}
QI int rb(Reader* restrict q, unsigned p) {
  refill(q);
  return nofill(q, p);
}
QI int rs0(Reader* restrict q, int v) {
  unsigned width = q->r;
  unsigned split = (width + 1) >> 1;
  uint64_t cut = (uint64_t)split << 56;
  int bit = q->v >= cut;
  q->v = (q->v - (bit ? cut : 0)) << 1;
  q->r = (width + 1 - bit) & ~1U;
  --q->n;
  return bit ? -v : v;
}

QI int rs(Reader* restrict q, int v) {
  refill(q);
  return rs0(q, v);
}
QNO int q_large(Reader* restrict br, const uint8_t* const p) {
  int v;
  if (!rb(br, p[3])) {
    if (!rb(br, p[4])) {
      v = 2;
    } else {
      v = 3 + rb(br, p[5]);
    }
  } else {
    if (!rb(br, p[6])) {
      if (!rb(br, p[7])) {
        v = 5 + rb(br, 159);
      } else {
        v = 7 + 2 * rb(br, 165);
        v += rb(br, 145);
      }
    } else {
      const uint8_t* tab;
      const int bit1 = rb(br, p[8]);
      const int bit0 = rb(br, p[9 + bit1]);
      const int cat = 2 * bit1 + bit0;
      v = 0;
      for (tab = kCat3456[cat]; *tab; ++tab) {
        v += v + rb(br, *tab);
      }
      v += 3 + (8 << cat);
    }
  }
  return v;
}
