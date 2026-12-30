/* Interval encoder for VP8 boolean partitions (RFC 6386 section 7).
 * 'origin' is the left endpoint in units of the current range. After n
 * normalizations it has n pending bits plus eight fractional bits. A carry
 * into previously flushed data can only increase that prefix by one. */
#ifndef QUICKWEBP_WRITE_BOOL_H
#define QUICKWEBP_WRITE_BOOL_H
#if defined(__aarch64__)
#include <arm_neon.h>
#elif defined(__AVX2__) && !defined(SIMDE_NO_NATIVE)
#include <immintrin.h>
#endif
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
  uint64_t origin;
  unsigned pending, range;
  uint8_t *bytes;
  size_t used, capacity;
  int failed;
} Interval;

static void start_partition(Interval *a, size_t capacity) {
  *a = (Interval){.range = 255};
  a->bytes = malloc(capacity);
  a->capacity = a->bytes ? capacity : 0;
  a->failed = !a->bytes;
}

/* Keep infrequent buffer management out of the unrolled coding loops. */
static __attribute__((noinline)) int extend_partition(Interval *a) {
  if (a->failed || a->capacity > SIZE_MAX / 2 - 64) return 0;
  const size_t next = 2 * a->capacity + 64;
  uint8_t *data = realloc(a->bytes, next);
  if (!data) return 0;
  a->bytes = data;
  a->capacity = next;
  return 1;
}

static void propagate(uint8_t *bytes, size_t n) {
  while (n && !++bytes[--n]) {}
}

static __attribute__((noinline)) void flush_prefix(Interval *a) {
  if (a->capacity - a->used < 4 && !extend_partition(a)) {
    a->failed = 1;
    a->pending = 0;
    a->origin = 0;
    return;
  }
  a->pending -= 32;
  unsigned keep = a->pending + 8;
  uint64_t head = a->origin >> keep;
  a->origin &= (UINT64_C(1) << keep) - 1;
  if (head >> 32) propagate(a->bytes, a->used);
  const uint32_t word = __builtin_bswap32((uint32_t)head);
  memcpy(a->bytes + a->used, &word, 4);
  a->used += 4;
}

/* Record one binary decision. The caller chooses when to flush the
 * accumulator so the mode writer can batch decisions in registers. */
static inline void encode_decision(uint64_t *origin, unsigned *range, unsigned *pending,
                                   unsigned p, unsigned bit) {
  const unsigned split = 1 + (((*range - 1) * p) >> 8);
  const unsigned width = bit ? *range - split : split;
  const unsigned n = __builtin_clz(width) - 24;
  *origin = (*origin + (bit ? split : 0)) << n;
  *range = width << n;
  *pending += n;
}

static inline void put_decision(Interval *a, unsigned p, unsigned bit) {
  encode_decision(&a->origin, &a->range, &a->pending, p, bit);
  if (a->pending >= 32) flush_prefix(a);
}

static int finish_partition(Interval *a) {
  if (a->failed || (a->capacity - a->used < 8 && !extend_partition(a))) return 0;
  unsigned count = a->pending + 8;
  if (a->origin >> count) propagate(a->bytes, a->used);
  const uint64_t last = __builtin_bswap64(a->origin << (64 - count));
  memcpy(a->bytes + a->used, &last, 8);
  a->used += (count + 7) >> 3;
  return 1;
}

/* A symbol has a fixed sequence of at most eight binary decisions. Store
 * uncommon paths as (p, bit) pairs. For frequently used paths, precompute
 * the composition of the decisions for each possible starting range. */
typedef struct {
  uint16_t op[8];
  unsigned n;
} Branches;

typedef struct {
  uint32_t step[128];
} Transfers;

static inline void add_branch(Branches *b, unsigned p, unsigned bit) {
  b->op[b->n++] = (uint16_t)(p * 2 + bit);
}

static inline void add_bypass(Branches *b, const uint8_t *p, int len, unsigned v) {
  for (int i = 0; i < len; ++i) add_branch(b, p[i], (v >> (len - 1 - i)) & 1);
}

static inline void slow_symbol(Interval *a, const Branches *b) {
  for (unsigned i = 0; i < b->n; ++i)
    put_decision(a, b->op[i] >> 1, b->op[i] & 1);
}

/* Vectorize over input ranges. The whole code path fits in a word if
 * the length gain is at most 12. A zero entry means use the decisions. */
static void fill_transfers(Transfers *out, const Branches *b) {
#if defined(__AVX2__) && !defined(SIMDE_NO_NATIVE)
  const __m256i one = _mm256_set1_epi32(1), bias = _mm256_set1_epi32(127 + 7);
  for (unsigned base = 0; base < 128; base += 8) {
    __m256i w = _mm256_setr_epi32(128 + base, 129 + base, 130 + base, 131 + base, 132 + base,
                                  133 + base, 134 + base, 135 + base);
    __m256i l = _mm256_setzero_si256(), n = l;
    for (unsigned k = 0; k < b->n; ++k) {
      const __m256i p = _mm256_set1_epi32(b->op[k] >> 1);
      const __m256i select = _mm256_set1_epi32(-(int)(b->op[k] & 1));
      __m256i cut = _mm256_add_epi32(
          one, _mm256_srli_epi32(_mm256_mullo_epi32(_mm256_sub_epi32(w, one), p), 8));
      __m256i value = _mm256_blendv_epi8(cut, _mm256_sub_epi32(w, cut), select);
      /* Every width is 1..255. Its float representation is exact, and
       * the biased exponent gives the normalization distance directly. */
      __m256i distance = _mm256_sub_epi32(
          bias, _mm256_srli_epi32(_mm256_castps_si256(_mm256_cvtepi32_ps(value)), 23));
      l = _mm256_sllv_epi32(_mm256_add_epi32(l, _mm256_and_si256(cut, select)), distance);
      n = _mm256_add_epi32(n, distance);
      w = _mm256_sllv_epi32(value, distance);
    }
    __m256i x = _mm256_or_si256(
        _mm256_or_si256(_mm256_slli_epi32(l, 12), _mm256_slli_epi32(n, 8)), w);
    x = _mm256_and_si256(x, _mm256_cmpgt_epi32(_mm256_set1_epi32(13), n));
    _mm256_storeu_si256((__m256i *)(void *)(out->step + base), x);
  }
#else
  for (unsigned base = 0; base < 128; base += 8) {
    typedef uint32_t four __attribute__((vector_size(16)));
    four l[2] = {{0}, {0}}, n[2] = {{0}, {0}};
    four w[2] = {(four){128,129,130,131} + base,
                 (four){132,133,134,135} + base};
    for (unsigned k = 0; k < b->n; k++) {
      const unsigned p = b->op[k] >> 1;
      const unsigned select = 0u - (b->op[k] & 1);
      for (int j = 0; j < 2; j++) {
        const four cut = 1 + (((w[j] - 1) * p) >> 8);
        const four value = (cut & ~select) | ((w[j] - cut) & select);
        four distance;
#if defined(__aarch64__)
        distance = vclzq_u32(value) - 24;
#else
        for (int x = 0; x < 4; ++x) distance[x] = __builtin_clz(value[x]) - 24;
#endif
        l[j] = (l[j] + (cut & select)) << distance;
        n[j] += distance;
        w[j] = value << distance;
      }
    }
    for (int j = 0; j < 2; j++) {
      four x = ((l[j] << 12) | (n[j] << 8) | w[j]) & (four)(n[j] < 13);
      memcpy(out->step + base + 4 * j, &x, 16);
    }
  }
#endif
}

static inline void advance(Interval *a, uint32_t x) {
  const unsigned n = (x >> 8) & 15;
  a->range = x & 255;
  a->origin = (a->origin << n) + (x >> 12);
  a->pending += n;
  if (__builtin_expect(a->pending >= 32, 0)) flush_prefix(a);
}

static inline void emit_symbol(Interval *a, const Transfers *steps,
                               const Branches *b) {
  const uint32_t x = steps->step[a->range - 128];
  if (__builtin_expect(x == 0, 0))
    slow_symbol(a, b);
  else
    advance(a, x);
}
#endif
