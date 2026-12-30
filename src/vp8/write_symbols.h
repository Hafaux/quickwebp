/* Coefficient contexts and key-frame prediction symbols (RFC 6386, 11/13).
 * Each 16-bit index identifies one complete path through a decision tree.
 * Small magnitudes include the sign. Larger ones use the same fixed suffix
 * across all models, so the uncommon tail costs no per-image table space. */
#ifndef QUICKWEBP_WRITE_SYMBOLS_H
#define QUICKWEBP_WRITE_SYMBOLS_H

#include <math.h>
#include <stdatomic.h>
#ifndef _WIN32
#include <unistd.h>
#endif
#include "vp8/analyze.h"
#include "vp8/tables.h"
#include "vp8/write_bool.h"
#if defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
#endif
#include "vp8/write_types.h"
#include "core/parallel.h"

enum {
  MODELS = 4 * 8 * 3, VARIABLE = MODELS * 16,
  TAIL6 = VARIABLE + (67 - 5) * 2,
  LOW6 = TAIL6 + 32, TOTAL = LOW6 + 128, MAX_CODES = 3 * 384
};

typedef struct {
  uint32_t count[VARIABLE];
  uint32_t skipped, segment[4];
} Census;

typedef struct {
  uint8_t p[MODELS][11], segment[3];
  int skip;
  Branches branch[VARIABLE];
  const Transfers *lut[TOTAL];
} Alphabet;

/* Paths of the prediction map, whose probabilities are fixed. A small mode depends on those
 * above and to the left: 100 * above + 10 * left + mode. The other paths hold all decisions
 * of a macroblock with one luma mode, 4 * luma + chroma, or chroma after small modes. */
enum { WHOLE_BLOCK = 1000, SMALL_CHROMA = WHOLE_BLOCK + 16, PREDICTIONS = SMALL_CHROMA + 4 };

static Branches suffix[TOTAL - VARIABLE], intra[PREDICTIONS];
static Transfers tail_steps[TOTAL - VARIABLE], intra_steps[PREDICTIONS];
/* Keep the seven-bit next index separate so the dependent lookup chain
 * only loads one byte per path. The full steps also encode the output. */
static uint8_t intra_next[PREDICTIONS][128];
static uint16_t mode_rate[100][10], rate[257];
static uint32_t priority[100][12];
static const Transfers direct_only;
static const uint8_t bands[16] = {0,3,6,9,18,12,15,18,18,18,18,18,18,18,18,21};

/* Cost of repeatedly choosing a branch of probability p, in 1/256 bits.
 * The normalized range has only 128 states. Follow its recurrence into
 * the eventual cycle, then measure exactly how many bits one lap costs.
 * Rounding up after averaging resolves near ties on smooth gradients. */
static unsigned branch_rate(unsigned p) {
  unsigned w = 255;
  for (int k = 0; k < 128; ++k) {
    unsigned v = 1 + (((w - 1) * p) >> 8);
    w = v << (__builtin_clz(v) - 24);
  }
  unsigned first = w, bits = 0, length = 0;
  do {
    unsigned v = 1 + (((w - 1) * p) >> 8);
    unsigned n = __builtin_clz(v) - 24;
    w = v << n;
    bits += n;
    ++length;
  } while (w != first);
  return (256 * bits + length - 1) / length;
}

static int branch_cost(Branches b, const uint16_t *costs) {
  int cost = 0;
  for (unsigned i = 0; i < b.n; i++) {
    int p = b.op[i] >> 1;
    cost += costs[(b.op[i] & 1) ? 255 - p : p];
  }
  return cost;
}

static void prediction_code(Branches *b, const uint8_t *p, int mode) {
  for (int k = 0; k < 3; k++) {
    add_branch(b, p[k], mode != k);
    if (mode == k) return;
  }
  const int left = mode == 3 || mode == 5 || mode == 6;
  add_branch(b, p[3], !left);
  if (left) {
    add_branch(b, p[4], mode != 3);
    if (mode != 3) add_branch(b, p[5], mode == 6);
  } else {
    add_branch(b, p[6], mode != 4);
    if (mode != 4) add_branch(b, p[7], mode != 7);
    if (mode >= 8) add_branch(b, p[8], mode == 9);
  }
}

/* Luma is negative after small modes (RFC 6386, section 11.2). */
static void block_code(Branches *b, int luma, int chroma) {
  static const uint8_t order[4] = {0, 3, 1, 2};
  if (luma >= 0) {
    const unsigned y = order[luma];
    add_branch(b, 145, 1);
    add_branch(b, 156, y >> 1);
    add_branch(b, y < 2 ? 163 : 128, y & 1);
  }
  const unsigned uv = order[chroma];
  add_branch(b, 142, uv != 0);
  if (uv) add_branch(b, 114, uv != 1);
  if (uv >= 2) add_branch(b, 183, uv == 3);
}

static uint32_t level_code[133];

static int category(unsigned v) {
  return v >= 67 ? 5 : 29 - __builtin_clz(v - 3) + 1;
}

/* Initialize on first use, including in statically linked programs whose
 * entry point does not run C constructors. An outer job pool can call this
 * concurrently even if codec workers were compiled out. If a POSIX child
 * inherits a half-built table, it can replace the departed initializer. */
static void init_writer(void) {
  static atomic_int state;
  int owner = atomic_load_explicit(&state, memory_order_acquire);
  if (owner == -1) return;
#ifdef _WIN32
  const int process = 1;
#else
  const int process = (int)getpid();
#endif
  while (owner == process || !atomic_compare_exchange_weak_explicit(
          &state, &owner, process, memory_order_acquire, memory_order_relaxed)) {
    qw_relax();
    owner = atomic_load_explicit(&state, memory_order_acquire);
    if (owner == -1) return;
  }
  uint16_t costs[256];
  for (int i = 0; i < 256; ++i) costs[i] = (uint16_t)branch_rate(i);
  rate[0] = 8 * 256;
  for (int i = 1; i <= 256; ++i)
    rate[i] = (uint16_t)(0.5 - 256 * log2(i / 256.0));
  for (int k = 0; k < 100; k++) {
    for (int j = 0; j < 10; j++) {
      Branches *b = &intra[10 * k + j];
      *b = (Branches){0};
      prediction_code(b, qw_bmode[k / 10][k % 10], j);
      mode_rate[k][j] = (uint16_t)branch_cost(*b, costs);
      priority[k][j] = (11u * mode_rate[k][j] << 4) + j;
    }
    priority[k][10] = priority[k][11] = UINT32_MAX;
  }
  for (int k = WHOLE_BLOCK; k < PREDICTIONS; k++) {
    intra[k] = (Branches){0};
    block_code(&intra[k], k < SMALL_CHROMA ? (k - WHOLE_BLOCK) >> 2 : -1, k & 3);
  }
  for (int k = 0; k < PREDICTIONS; k++) {
    fill_transfers(&intra_steps[k], &intra[k]);
    for (int j = 0; j < 128; j++) intra_next[k][j] = intra_steps[k].step[j] & 127;
  }
  static const uint8_t fixed[6][11] = {
    {159}, {165,145}, {173,148,140}, {176,155,140,135},
    {180,157,141,134,130}, {254,254,243,230,196,177,153,140,133,130,129}
  };
  /* Common levels need one model symbol and at most one fixed suffix.
   * Keep the primary ID in bits 0..3, next context in 4..5, number
   * of output words in 6..7 and optional suffix in the top half. */
  for (int coeff = -66; coeff <= 66; ++coeff) {
    unsigned mag = (unsigned)abs(coeff);
    unsigned id = mag < 5 ? 2 * mag + (coeff <= 0) : 10u + category(mag);
    unsigned next = mag < 2 ? mag : 2;
    unsigned words = 1 + (mag >= 5);
    unsigned extra = mag >= 5 ? VARIABLE + 2 * (mag - 5) + (coeff < 0) : 0;
    level_code[coeff + 66] = id | (next << 4) | (words << 6) | (extra << 16);
  }
  for (int i = VARIABLE; i < TOTAL; i++) {
    Branches *b = &suffix[i - VARIABLE];
    *b = (Branches){0};
    if (i < TAIL6) {
      unsigned magnitude = 5 + (i - VARIABLE) / 2;
      unsigned c = category(magnitude);
      add_bypass(b, fixed[c], c + 1, magnitude - (2u << c) - 3);
    } else if (i < LOW6)
      add_bypass(b, fixed[5], 5, i - TAIL6);
    else
      add_bypass(b, fixed[5] + 5, 6, (i - LOW6) >> 1);
    if (i < TAIL6 || i >= LOW6) add_branch(b, 128, i & 1);
    fill_transfers(tail_steps + (i - VARIABLE), b);
  }
  atomic_store_explicit(&state, -1, memory_order_release);
}

/* Coefficients are in scan order. Find the last nonzero 16-bit lane
 * using a vector mask or the existing little-endian word scan. */
static inline int last_level(const int16_t *v) {
#if defined(__SSE2__) || defined(_M_X64)
  const __m128i z = _mm_setzero_si128();
  __m128i a = _mm_cmpeq_epi16(_mm_loadu_si128((const __m128i *)(const void *)v), z);
  __m128i b = _mm_cmpeq_epi16(_mm_loadu_si128((const __m128i *)(const void *)(v + 8)), z);
  unsigned mask = (unsigned)_mm_movemask_epi8(_mm_packs_epi16(a, b)) ^ 65535u;
  return 31 - __builtin_clz(mask | 1);
#elif defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
  int last = 15;
  while (last && !v[last]) --last;
  return last;
#else
  uint64_t a, b, c, d;
  memcpy(&a, v, 8);
  memcpy(&b, v + 4, 8);
  memcpy(&c, v + 8, 8);
  memcpy(&d, v + 12, 8);
  int end = d ? 15 : c ? 11 : b ? 7 : 3;
  uint64_t word = d ? d : c ? c : b ? b : (a | 1);
  return end - (__builtin_clzll(word) >> 4);
#endif
}

static __attribute__((noinline)) uint16_t *describe_values(uint16_t *dst, Census *hist,
                                                           const int16_t *v, int kind,
                                                           int context) {
  int i = kind == 0;
  unsigned index = 16 * (24 * kind + bands[i] + context);
  int last = last_level(v);
  for (; i <= last;) {
    const int coeff = v[i];
    if (__builtin_expect((unsigned)(coeff + 66) <= 132, 1)) {
      uint32_t code = level_code[coeff + 66];
      const unsigned id = index + (code & 15);
      hist->count[id]++;
      /* MAX_CODES reserves three words per coefficient. When the
       * suffix is absent the next symbol overwrites this spare word. */
      dst[0] = (uint16_t)id;
      dst[1] = (uint16_t)(code >> 16);
      dst += (code >> 6) & 3;
      context = code & 48;
    } else {
      const unsigned excess = (unsigned)abs(coeff) - 67;
      hist->count[index + 15]++;
      *dst++ = (uint16_t)(index + 15);
      *dst++ = (uint16_t)(TAIL6 + (excess >> 6));
      *dst++ = (uint16_t)(LOW6 + (excess & 63) * 2 + (coeff < 0));
      context = 32;
    }
    ++i;
    index = 16 * (24 * kind + bands[i & 15]) + context;
  }
  if (i == 16) return dst;
  hist->count[index]++;
  *dst++ = (uint16_t)index;
  return dst;
}

static inline uint16_t *describe(uint16_t *dst, Census *hist, const int16_t *v, int kind,
                                 int context, int has_values) {
  if (has_values) return describe_values(dst, hist, v, kind, context);
  const unsigned index = 16 * (24 * kind + bands[kind == 0] + context);
  hist->count[index]++;
  *dst++ = (uint16_t)index;
  return dst;
}

static inline uint16_t *record_block_or_empty(uint16_t *out, Census *hist,
                                              Presence *above, Presence *left,
                                              Prediction *mode, const Levels *l,
                                              int allow_skip) {
  uint32_t mask = l->nonempty;
  const int small = mode->y == 4;
  hist->segment[mode->seg]++;
  mode->skip = !mask && allow_skip;
  if (mode->skip) {
    ++hist->skipped;
    memset(above, 0, 8);
    memset(left, 0, 8);
    if (!small) above->second = left->second = 0;
    return out;
  }
  if (!small) {
    int dc = mask >> 24;
    out = describe(out, hist, l->v[24], 1, left->second + above->second, dc);
    above->second = left->second = (uint8_t)dc;
  }
  for (int y = 0; y < 4; ++y) {
    int west = left->y[y];
    for (int x = 0; x < 4; ++x) {
      int k = 4 * y + x;
      int nz = (mask >> k) & 1;
      out = describe(out, hist, l->v[k], small ? 3 : 0, west + above->y[x], nz);
      west = above->y[x] = (uint8_t)nz;
    }
    left->y[y] = (uint8_t)west;
  }
  for (int y = 0; y < 4; ++y) {
    int west = left->uv[y];
    for (int x = 0; x < 2; ++x) {
      int k = 16 + 2 * y + x;
      int nz = (mask >> k) & 1;
      uint8_t *up = &above->uv[(y & 2) + x];
      out = describe(out, hist, l->v[k], 2, west + *up, nz);
      west = *up = (uint8_t)nz;
    }
    left->uv[y] = (uint8_t)west;
  }
  return out;
}

static inline uint16_t *record_block(uint16_t *out, Census *hist, Presence *above,
                                     Presence *left, Prediction *mode,
                                     const Levels *l) {
  return record_block_or_empty(out, hist, above, left, mode, l, 1);
}

static void coefficient_code(Branches *b, const uint8_t *p, int id, int first) {
  b->n = 0;
  if (first) add_branch(b, p[0], id != 0);
  if (id == 0) return;
  add_branch(b, p[1], id != 1);
  if (id == 1) return;
  add_branch(b, p[2], id >= 4);
  if (id >= 4) {
    add_branch(b, p[3], id >= 10);
    if (id < 10) {
      add_branch(b, p[4], id >= 6);
      if (id >= 6) add_branch(b, p[5], id >= 8);
    } else {
      add_branch(b, p[6], id >= 12);
      if (id < 12)
        add_branch(b, p[7], id == 11);
      else {
        add_branch(b, p[8], id >= 14);
        add_branch(b, p[9 + (id >= 14)], id & 1);
      }
    }
  }
  if (id < 10) add_branch(b, 128, id & 1);
}

static unsigned chance(unsigned zero, unsigned n) {
  if (!n) return 255;
  unsigned p = (unsigned)((zero * UINT64_C(256) + n / 2) / n);
  return p < 255 ? p : 255;
}

#if defined(__aarch64__)
/* Build paths together so siblings reuse all decisions before the fork.
 * Each lane starts from a different normalized range. Widths and shifts
 * fit in 16 bits. The interval offsets need two groups of 32-bit lanes. */
typedef struct {
  uint16x8_t width, shifts;
  uint32x4_t offset0, offset1;
} CodeRun;

static inline CodeRun take_path(CodeRun r, unsigned p, int right) {
  /* (width - 1) * p is at most 254 * 255. */
  uint16x8_t cut = 1 + (((r.width - 1) * (uint16_t)p) >> 8);
  uint16x8_t w = right ? r.width - cut : cut;
  uint16x8_t n = vclzq_u16(w) - 8;
  if (right) {
    r.offset0 = vaddw_u16(r.offset0, vget_low_u16(cut));
    r.offset1 = vaddw_high_u16(r.offset1, cut);
  }
  r.width = w << n;
  r.shifts += n;
  r.offset0 <<= vmovl_u16(vget_low_u16(n));
  r.offset1 <<= vmovl_high_u16(n);
  return r;
}

static inline void store_ranges(Transfers *out, int base, CodeRun r) {
  uint16x8_t low = (r.shifts << 8) | r.width;
  int16x8_t valid = vreinterpretq_s16_u16(vcltq_u16(r.shifts, vdupq_n_u16(13)));
  uint32x4_t a = (r.offset0 << 12) | vmovl_u16(vget_low_u16(low));
  uint32x4_t b = (r.offset1 << 12) | vmovl_high_u16(low);
  /* A longer code leaves a zero step, selecting the individual decisions. */
  vst1q_u32(out->step + base, a & vreinterpretq_u32_s32(vmovl_s16(vget_low_s16(valid))));
  vst1q_u32(out->step + base + 4, b & vreinterpretq_u32_s32(vmovl_high_s16(valid)));
}

static inline void store_signs(Transfers *out, int base, CodeRun r) {
  store_ranges(out, base, take_path(r, 128, 0));
  store_ranges(out + 1, base, take_path(r, 128, 1));
}

/* The live bits name the leaves of coefficient_code in symbol order.
 * Discard an entire subtree when all its symbols use direct coding. */
static __attribute__((noinline)) void expand_model(Transfers *out, unsigned mask,
                                                    const uint8_t *p, unsigned live,
                                                    int first) {
  for (int j = 0; j < 128; j += 8) {
    CodeRun r = {.width = (uint16x8_t){128,129,130,131,132,133,134,135} + (uint16_t)j};
    if (live & 1) store_ranges(out + mask, j, first ? take_path(r, p[0], 0) : r);
    if (!(live & 0xfffe)) continue;
    if (first) r = take_path(r, p[0], 1);
    if (live & 2) store_ranges(out + (1 ^ mask), j, take_path(r, p[1], 0));
    if (!(live & 0xfffc)) continue;
    r = take_path(r, p[1], 1);
    if (live & 12) store_signs(out + (2 ^ mask), j, take_path(r, p[2], 0));
    if (!(live & 0xfff0)) continue;
    r = take_path(r, p[2], 1);
    if (live & 0x3f0) {
      CodeRun small = take_path(r, p[3], 0);
      if (live & 0x30) store_signs(out + (4 ^ mask), j, take_path(small, p[4], 0));
      if (live & 0x3c0) {
        small = take_path(small, p[4], 1);
        if (live & 0xc0) store_signs(out + (6 ^ mask), j, take_path(small, p[5], 0));
        if (live & 0x300) store_signs(out + (8 ^ mask), j, take_path(small, p[5], 1));
      }
    }
    if (!(live & 0xfc00)) continue;
    r = take_path(r, p[3], 1);
    if (live & 0xc00) {
      CodeRun pair = take_path(r, p[6], 0);
      if (live & 0x400) store_ranges(out + (10 ^ mask), j, take_path(pair, p[7], 0));
      if (live & 0x800) store_ranges(out + (11 ^ mask), j, take_path(pair, p[7], 1));
    }
    if (!(live & 0xf000)) continue;
    r = take_path(r, p[6], 1);
    if (live & 0x3000) {
      CodeRun pair = take_path(r, p[8], 0);
      if (live & 0x1000) store_ranges(out + (12 ^ mask), j, take_path(pair, p[9], 0));
      if (live & 0x2000) store_ranges(out + (13 ^ mask), j, take_path(pair, p[9], 1));
    }
    if (live & 0xc000) {
      CodeRun pair = take_path(r, p[8], 1);
      if (live & 0x4000) store_ranges(out + (14 ^ mask), j, take_path(pair, p[10], 0));
      if (live & 0x8000) store_ranges(out + (15 ^ mask), j, take_path(pair, p[10], 1));
    }
  }
}
#endif

static void fit_model(Alphabet *a, Transfers *bank, const Census *h, int k,
                      int optimize) {
  const uint32_t *c = &h->count[16 * k];
  const int kind = k / 24, band = k / 3 % 8, ctx = k % 3;
  const uint8_t *def = qw_coeff_default[kind][band][ctx];
  const uint8_t *upd = qw_coeff_update[kind][band][ctx];
  uint8_t *p = a->p[k];
  memcpy(p, def, 11);
  const int first = ctx != 0 || band == (kind == 0);
  const uint32_t one = c[2] + c[3], two = c[4] + c[5];
  const uint32_t three = c[6] + c[7], four = c[8] + c[9];
  const uint32_t medium = two + three + four;
  const uint32_t many = c[12] + c[13] + c[14] + c[15];
  const uint32_t big = c[10] + c[11] + many;
  const uint32_t positive = one + medium + big;
  if (positive + c[1] + c[0] == 0) return;
  if (optimize) {
    const uint32_t yes[] = {first ? c[1] + positive : 0, positive, medium + big,
                             big, three + four, four, many, c[11],
                             c[14] + c[15], c[13], c[15]};
    const uint32_t no[] = {c[0], c[1], one, medium, two, three, c[10] + c[11],
                            c[10], c[12] + c[13], c[12], c[14]};
    for (int j = 0; j < 11; j++) {
      const uint32_t n = yes[j] + no[j];
      if (n < 2) continue;
      const unsigned q = chance(no[j], n);
      const int64_t gain =
          (int64_t)no[j] * (rate[p[j]] - rate[q]) +
          (int64_t)yes[j] * (rate[256 - p[j]] - rate[256 - q]);
      const int expense = 8 * 256 + rate[256 - upd[j]] - rate[upd[j]];
      if (gain > expense) p[j] = (uint8_t)q;
    }
  }
  /* Rotate the frequent leaves among cache sets instead of repeating
   * the same addresses modulo 8192. Adjacent sign pairs stay together. */
  const unsigned mask = (2u * k) & 14;
#if defined(__aarch64__)
  unsigned live = 0;
#endif
  for (int j = 0; j < 16; ++j) {
    if (!c[j]) continue;
    const int id = k * 16 + j;
    Branches *path = a->branch + id;
    coefficient_code(path, p, j, first);
    Transfers *table = bank + (id ^ mask);
#if defined(__aarch64__)
    if (c[j] >= 3 || (j >= 2 && j < 10 && c[j ^ 1] >= 3)) {
      live |= 1u << j;
#else
    if (c[j] >= 8) {
      fill_transfers(table, path);
#endif
      a->lut[id] = table;
    } else {
      a->lut[id] = &direct_only;
    }
  }
#if defined(__aarch64__)
  if (live) expand_model(bank + 16 * k, mask, p, live, first);
#endif
}

static __attribute__((noinline)) void write_individual(
    Interval *a, const Alphabet *book, const uint16_t *src, size_t count) {
  for (size_t i = 0; i < count; ++i) {
    const unsigned id = src[i];
    const Branches *b = id < VARIABLE ? book->branch + id : suffix + (id - VARIABLE);
    emit_symbol(a, book->lut[id], b);
  }
}

/* Every successful transition sets bit 7 of the next range. Mask the
 * indices so a missing transition can safely be followed speculatively. */
typedef struct {
  uint32_t a, b, c, d;
} CodeSteps;

static inline CodeSteps next_steps(const Alphabet *book, const uint16_t *src,
                                   unsigned range) {
  const uint32_t a = book->lut[src[0]]->step[range & 127];
  const uint32_t b = book->lut[src[1]]->step[a & 127];
  const uint32_t c = book->lut[src[2]]->step[b & 127];
  const uint32_t d = book->lut[src[3]]->step[c & 127];
  return (CodeSteps){a, b, c, d};
}

/* The hot path keeps the changing parts of the interval in registers.
 * Synchronize with the full interval only on fallback and row boundaries. */
typedef struct {
  uint64_t origin;
  unsigned pending, range;
  size_t used;
  uint8_t *dst;
} CodeWriter;

static inline CodeWriter resume_writer(const Interval *a) {
  return (CodeWriter){a->origin, a->pending, a->range, a->used, a->bytes};
}

static inline void save_writer(Interval *a, CodeWriter r) {
  a->origin = r.origin;
  a->pending = r.pending;
  a->range = r.range;
  a->used = r.used;
}

enum { MAX_PENDING = 64 - 8 - 1 };

/* The left endpoint needs eight fractional bits and one carry bit.
 * Keep one additional byte, when available, to catch most carries in
 * the accumulator. Flush any complete bytes preceding that byte. */
static inline __attribute__((always_inline)) CodeWriter
flush_steps(CodeWriter r, Interval *restrict a) {
  if (__builtin_expect(a->capacity - r.used < 8, 0)) {
    if (!extend_partition(a)) {
      a->failed = 1;
      r.pending = 0;
      r.origin = 0;
      return r;
    }
    r.dst = a->bytes;
  }
  const unsigned bytes = r.pending > 8 ? (r.pending - 8) >> 3 : 0;
  r.pending -= 8 * bytes;
  const unsigned keep = 8 + r.pending;
  const uint64_t head = r.origin >> keep;
  r.origin &= (UINT64_C(1) << keep) - 1;
  if (__builtin_expect(head >> (8 * bytes), 0)) {
    propagate(r.dst, r.used);
  }
  const uint64_t word = __builtin_bswap64(head << ((0u - 8 * bytes) & 63));
  memcpy(r.dst + r.used, &word, 8);
  r.used += bytes;
  return r;
}

static inline __attribute__((always_inline)) CodeWriter
write_steps(CodeWriter r, Interval *restrict a, const Alphabet *book,
            const uint16_t *src, CodeSteps t) {
  const unsigned n0 = (t.a >> 8) & 15, n1 = (t.b >> 8) & 15;
  const unsigned n2 = (t.c >> 8) & 15, n3 = (t.d >> 8) & 15;
  const unsigned pending = r.pending + n0 + n1 + n2 + n3;
  if (__builtin_expect(!((t.a & t.b & t.c & t.d) & 128) || pending > MAX_PENDING, 0)) {
    save_writer(a, r);
    write_individual(a, book, src, 4);
    r = resume_writer(a);
  } else {
    uint64_t base = r.origin;
    base = (base << n0) + ((uint64_t)t.a >> 12);
    base = (base << n1) + ((uint64_t)t.b >> 12);
    base = (base << n2) + ((uint64_t)t.c >> 12);
    r.origin = (base << n3) + ((uint64_t)t.d >> 12);
    r.range = (uint8_t)t.d;
    r.pending = pending;
  }
  return flush_steps(r, a);
}

static inline void stream_codes(Interval *restrict a, const Alphabet *restrict book,
                                const uint16_t *restrict src, size_t count) {
  CodeWriter r = resume_writer(a);
  for (; count >= 4; count -= 4, src += 4)
    r = write_steps(r, a, book, src, next_steps(book, src, r.range));
  save_writer(a, r);
  if (count) write_individual(a, book, src, count);
}

/* Interleave independent partitions so one range lookup can run while
 * the other waits for its result. Finish the longer row by itself. */
static inline void stream_pair(Interval *restrict a, Interval *restrict b,
                               const Alphabet *restrict book,
                               const uint16_t *restrict x, size_t nx,
                               const uint16_t *restrict y, size_t ny) {
  CodeWriter p = resume_writer(a), q = resume_writer(b);
  size_t i = 0, n = nx < ny ? nx : ny;
  for (; n - i >= 4; i += 4) {
    CodeSteps first = next_steps(book, x + i, p.range);
    CodeSteps second = next_steps(book, y + i, q.range);
    p = write_steps(p, a, book, x + i, first);
    q = write_steps(q, b, book, y + i, second);
  }
  save_writer(a, p);
  save_writer(b, q);
  if (nx > i) stream_codes(a, book, x + i, nx - i);
  if (ny > i) stream_codes(b, book, y + i, ny - i);
}
#endif
