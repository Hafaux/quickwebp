/* RFC 6386 §§7–13. Each partition has its own arithmetic decoder.
 * The first partition carries all the modes. The others carry successive
 * macroblock rows, striped round-robin, with shared coefficient contexts. */
#ifndef QUICKWEBP_READ_BITS_H
#define QUICKWEBP_READ_BITS_H
#include <arm_neon.h>
#include <string.h>
#include "core/frame.h"
#include "core/parallel.h"
#include "vp8/tables.h"

typedef struct {
  const uint8_t *next, *end;
  uint64_t value;
  unsigned range;
  int bits, error;
} Range;

static inline Range start_range(const uint8_t *p, size_t n) {
  return (Range){p, p + n, 0, 255, -8, 0};
}

/* The top byte compares directly with the split. Keep 56 bits of lookahead
 * below it. A refill can overlap the last byte with the next load, since
 * subtraction can only affect the high byte and the overlap is identical. */
static inline __attribute__((always_inline)) void refill(Range *r) {
  if (__builtin_expect(r->end - r->next >= 8, 1)) {
    uint64_t bits;
    memcpy(&bits, r->next, 8);
    r->value |= __builtin_bswap64(bits) >> (8 + r->bits);
    r->next += 7;
    r->bits += 56;
  } else if (r->next != r->end) {
    r->value |= (uint64_t)*r->next++ << (48 - r->bits);
    r->bits += 8;
  } else {
    r->error = 1;
    r->bits = 56;
  }
}

static inline __attribute__((always_inline)) unsigned decision(Range *r, unsigned p) {
  if (__builtin_expect(r->bits < 0, 0)) refill(r);
  const unsigned length = r->range;
  /* The right branch starts at floor(product / 256) + 1. Comparing the
   * top byte times 256 with the unrounded product lets the processor
   * decide the branch while it forms the interval widths. */
  const unsigned product = (length - 1) * p;
  const unsigned pivot = (product + 256) >> 8;
  const uint64_t base = (uint64_t)pivot << 56;
  const int right = ((r->value >> 48) & 0xff00u) > product;
  if (right) {
    unsigned part = length - pivot;
    unsigned s = __builtin_clz(part) - 24;
    r->value = (r->value - base) << s;
    r->bits -= (int)s;
    r->range = part << s;
  } else {
    unsigned s = __builtin_clz(pivot) - 24;
    r->value <<= s;
    r->bits -= (int)s;
    r->range = pivot << s;
  }
  return right;
}

/* Once the initial interval has been split, range stays in [128,254].
 * Thus dividing in half for a coefficient sign always consumes one bit. */
static inline __attribute__((always_inline)) int sign_value(Range *r, int value) {
  if (__builtin_expect(r->bits < 0, 0)) refill(r);
  const unsigned half = (r->range + 1) >> 1;
  const uint64_t pivot = (uint64_t)half << 56;
  const int negative = r->value >= pivot;
  r->range = 2 * (negative ? r->range - half : half);
  r->value = (r->value - (negative ? pivot : 0)) << 1;
  --r->bits;
  return negative ? -value : value;
}

/* Header fields occur once per frame. Share the decision loop across
 * field widths and the streaming and one-shot readers. */
static __attribute__((noinline)) int literal(Range *r, int width) {
  int value = 0;
  while (width--) value = 2 * value + decision(r, 128);
  return value;
}

static __attribute__((noinline)) int optional_delta(Range *r, int width) {
  if (!decision(r, 128)) return 0;
  const int v = literal(r, width);
  return decision(r, 128) ? -v : v;
}

typedef struct {
  int dc, ac;
} Step;

typedef struct {
  uint8_t inner, edge, variance;
} Filter;

typedef struct {
  Step y, uv, y2;
  Filter filter[2];
} Segment;

/* Most coefficients need only the first three binary decisions and a
 * sign. Compose those decisions for each possible initial range once per
 * probability band. The arithmetic code is split into five intervals:
 *
 *    [0, end)  [end, zero)  [zero, sign)  [sign, unit)  [unit, range)
 *       EOB       zero           +1            -1            |v| > 1
 *
 * Each decision normalizes by at most seven bits. The four upper bounds
 * need 8, 15, 23 and 22 bits respectively. Low bits store the shifts and
 * the normalized range for the next decision. Table use is optional. */
typedef struct {
  uint32_t end, zero, unit, sign;
} Prefix;

typedef struct {
  uint32_t category, two, three, tail;
} Larger;

typedef struct {
  Prefix state[3 * 128];
  Larger more[3 * 128];
} Table;

static const uint8_t bands[16] = {0, 1, 2, 3, 6, 4, 5, 6, 6, 6, 6, 6, 6, 6, 6, 7};
static const uint8_t zigzag[16] = {0, 1,  4,  8,  5, 2,  3,  6,
                                   9, 12, 13, 10, 7, 11, 14, 15};

static void prepare_table(Table *tab, const uint8_t prob[3][11], int first) {
  for (int c = 0; c < 3; ++c) {
    unsigned p0 = prob[c][0], p1 = prob[c][1], p2 = prob[c][2];
    /* Context zero following a zero token disallows end of block. The
     * first position of a plane always has its own band. */
    const int allow_end = first || c;
    for (unsigned i = 0; i < 128; ++i) {
      unsigned length = i + 128;
      unsigned a = allow_end ? 1 + (((length - 1) * p0) >> 8) : 0;
      unsigned s0 = __builtin_clz(a | 1) - 24;
      unsigned t0 = __builtin_clz(length - a) - 24;
      unsigned next = (length - a) << t0;
      unsigned b = 1 + (((next - 1) * p1) >> 8);
      unsigned s1 = __builtin_clz(b) - 24;
      unsigned t1 = __builtin_clz(next - b) - 24;
      unsigned rest = (next - b) << t1;
      unsigned d = 1 + (((rest - 1) * p2) >> 8);
      unsigned s2 = __builtin_clz(d) - 24;
      unsigned t2 = __builtin_clz(rest - d) - 24;
      unsigned low = a << 24;
      unsigned mid = low + (b << (24 - t0));
      unsigned high = mid + (d << (24 - t0 - t1));
      unsigned sign = mid + ((((d << s2) + 1) >> 1) << (24 - t0 - t1 - s2));
      Prefix *item = &tab->state[c * 128 + i];
      item->end =
          low | ((a << s0) << 16) | ((d << s2) << 8) | ((t0 + t1 + s2 + 1) << 3) | s0;
      item->zero = mid | ((b << s1) << 8) | (t0 + s1);
      item->unit = high | ((rest - d) << t2);
      item->sign = sign | (t0 + t1 + t2);
    }
    /* Beyond the unit interval the first decision separates magnitudes
     * 2, 3 and 4 from categories with additional bits. Tabulate that
     * subtree separately so the common path only reads one Prefix. */
    unsigned p3 = prob[c][3], p4 = prob[c][4], p5 = prob[c][5];
    for (unsigned i = 0; i < 128; ++i) {
      unsigned length = (uint8_t)tab->state[c * 128 + i].unit;
      unsigned a = 1 + (((length - 1) * p3) >> 8);
      unsigned s0 = __builtin_clz(length - a) - 24;
      unsigned t0 = __builtin_clz(a) - 24;
      unsigned next = a << t0;
      unsigned b = 1 + (((next - 1) * p4) >> 8);
      unsigned s1 = __builtin_clz(b) - 24;
      unsigned t1 = __builtin_clz(next - b) - 24;
      unsigned rest = (next - b) << t1;
      unsigned d = 1 + (((rest - 1) * p5) >> 8);
      unsigned s2 = __builtin_clz(d) - 24;
      unsigned t2 = __builtin_clz(rest - d) - 24;
      unsigned low = b << (24 - t0);
      unsigned mid = low + (d << (24 - t0 - t1));
      Larger *item = &tab->more[c * 128 + i];
      item->category = (a << 24) | (((length - a) << s0) << 8) | s0;
      item->two = low | ((b << s1) << 8) | (t0 + s1);
      item->three = mid;
      /* The upper and lower halves select the range/shift pairs for
       * magnitudes three and four, in the same format as item->two. */
      item->tail = ((d << s2) << 24) | ((t0 + t1 + s2) << 16) |
                   (((rest - d) << t2) << 8) | (t0 + t1 + t2);
    }
  }
}

typedef struct {
  Table *fast[4][16];
  uint16_t empty[2][128];
  int empty_y, empty_uv;
  Range modes, tokens[8];
  int parts, simple, map, skip;
  uint8_t tree[3];
  Segment segment[4];
  uint8_t prob[4][16][3][11];
} Format;

static int qindex(int i) {
  return qw_max(0, qw_min(i, 127));
}

static Filter thresholds(int level, int sharpness) {
  if (level <= 0) return (Filter){0};
  level = qw_min(level, 63);
  int limit = level;
  if (sharpness) limit = qw_min(level >> (1 + (sharpness > 4)), 9 - sharpness);
  limit = qw_max(1, limit);
  return (Filter){limit, level * 2 + limit, (level >= 15) + (level >= 40)};
}

static unsigned get24(const uint8_t *p) {
  return p[0] | p[1] << 8 | p[2] << 16;
}

static void prepare_plane(Format *fmt, Table *tables, int t) {
  for (int i = 0; i < 16; ++i) {
    Table *tab = tables ? tables + 8 * t + bands[i] : NULL;
    fmt->fast[t][i] = tab;
    if (tab && (i <= 6 || i == 15))
      prepare_table(tab, fmt->prob[t][i], i == (t == 0));
  }
}

/* With no explicit skip flags, a blank plane still needs an end-of-block
 * symbol in every square. Starting from zero neighbour contexts, every
 * such symbol takes the same left branch. Compose these nested intervals
 * once per frame, storing the final normalized range and total shift.
 * The caller requires p >= 220, so one shift always suffices per step. */
static void empty_table(uint16_t *table, unsigned p, int count) {
  static const uint16_t base[8] = {128, 129, 130, 131, 132, 133, 134, 135};
  const uint16x8_t one = vdupq_n_u16(1);
  for (int i = 0; i < 128; i += 8) {
    uint16x8_t width = vaddq_u16(vld1q_u16(base), vdupq_n_u16(i));
    uint16x8_t shift = vdupq_n_u16(0);
    for (int j = 0; j < count; j++) {
      uint16x8_t prod = vmulq_n_u16(vsubq_u16(width, one), p);
      uint16x8_t part = vsraq_n_u16(one, prod, 8);
      uint16x8_t small = vcltq_u16(part, vdupq_n_u16(128));
      width = vaddq_u16(part, vandq_u16(part, small));
      shift = vsubq_u16(shift, small);
    }
    vst1q_u16(table + i, vorrq_u16(shift, vshlq_n_u16(width, 8)));
  }
}

/* A plane has eight bands of 33 coefficient probabilities. A whole
 * pair of bands often keeps its defaults. The interval for 66 left
 * branches starts at zero, so a single comparison recognizes that
 * path. Read flags individually on any change or near the input end. */
static void coefficient_updates(Range *r, int type, uint8_t prob[264]) {
  const uint8_t *updates = (const uint8_t *)&qw_coeff_update[type];
  memcpy(prob, qw_coeff_default[type], 264);
  for (int pair = 0; pair < 4; ++pair) {
    unsigned entry = qw_unchanged[type * 4 + pair][r->range - 128];
    unsigned width = entry >> 8;
    int shift = (uint8_t)entry;
    if (r->bits >= shift && r->value < ((uint64_t)width << (56 - shift))) {
      r->bits -= shift;
      r->value <<= shift;
      r->range = width;
    } else {
      for (int i = pair * 66; i < (pair + 1) * 66; ++i)
        if (decision(r, updates[i])) prob[i] = (uint8_t)literal(r, 8);
    }
  }
}

/* The first partition must already be present. A streaming reader only
 * knows offsets for the later partitions. Return -1 if their directory is
 * incomplete, 0 for an invalid layout or 1 for a complete header. */
static __attribute__((cold, noinline)) int
partition_layout(Format *fmt, const qw_frame *frame, size_t total, size_t *starts, size_t *ends) {
  const uint8_t *p = frame->image;
  if (frame->size < 10 || (p[0] & 25) != 16 || memcmp(p + 3, "\x9d\x01\x2a", 3))
    return 0;
  const size_t head = get24(p) >> 5;
  if (head == 0 || head > frame->size - 10) return 0;
  Range r = start_range(p + 10, head);
  (void)literal(&r, 2); /* Color space and clamping hint. */
  int absolute = 0, q[4] = {0}, f[4] = {0};
  fmt->map = 0;
  if (decision(&r, 128)) {
    fmt->map = decision(&r, 128);
    if (decision(&r, 128)) {
      absolute = decision(&r, 128);
      for (int i = 0; i < 4; ++i) q[i] = optional_delta(&r, 7);
      for (int i = 0; i < 4; ++i) f[i] = optional_delta(&r, 6);
    }
    if (fmt->map) {
      for (int i = 0; i < 3; ++i)
        fmt->tree[i] = decision(&r, 128) ? literal(&r, 8) : 255;
    }
  }
  fmt->simple = decision(&r, 128);
  const int level = literal(&r, 6);
  const int sharpness = literal(&r, 3);
  int lf[8] = {0};
  if (decision(&r, 128) && decision(&r, 128))
    for (int i = 0; i < 8; ++i) lf[i] = optional_delta(&r, 6);

  fmt->parts = 1 << literal(&r, 2);
  const uint8_t *sizes = r.end;
  const size_t directory = 3 * (fmt->parts - 1);
  size_t pos = 10 + head + directory;
  if (total < pos) return 0;
  if (frame->size < pos) return -1;
  for (int i = 0; i < fmt->parts; ++i) {
    const size_t n = i + 1 == fmt->parts ? total - pos : get24(sizes + 3 * i);
    /* A short image can have fewer macroblock rows than partitions. */
    if (n > total - pos || (!n && i < (frame->height + 15) / 16)) return 0;
    if (starts) {
      starts[i] = pos;
      ends[i] = pos + n;
      fmt->tokens[i] = start_range(p, 0);
    } else {
      fmt->tokens[i] = start_range(p + pos, n);
    }
    pos += n;
  }

  const int base = literal(&r, 7);
  int delta[5];
  for (int i = 0; i < 5; ++i) delta[i] = optional_delta(&r, 4);
  for (int i = 0; i < 4; ++i) {
    Segment *s = &fmt->segment[i];
    int index = q[i] + (absolute ? 0 : base);
    s->y = (Step){qw_qdc[qindex(index + delta[0])], qw_qac[qindex(index)]};
    s->y2.dc = 2 * qw_qdc[qindex(index + delta[1])];
    s->y2.ac = qw_max(8, 155 * qw_qac[qindex(index + delta[2])] / 100);
    s->uv.dc = qw_min(132, qw_qdc[qindex(index + delta[3])]);
    s->uv.ac = qw_qac[qindex(index + delta[4])];
    int strength = f[i] + (absolute ? 0 : level) + lf[0];
    s->filter[0] = thresholds(level ? strength : 0, sharpness);
    s->filter[1] = thresholds(level ? strength + lf[4] : 0, sharpness);
  }
  (void)decision(&r, 128); /* Refresh entropy probabilities after this frame. */
  for (int t = 0; t < 4; ++t) {
    uint8_t prob[264];
    coefficient_updates(&r, t, prob);
    for (int i = 0; i < 16; ++i)
      memcpy(fmt->prob[t][i], prob + 33 * bands[i], sizeof(fmt->prob[t][i]));
  }
  fmt->skip = decision(&r, 128) ? literal(&r, 8) : -1;
  /* The run check pays off when the initial EOB is very likely. */
  unsigned py = fmt->prob[0][1][0][0], puv = fmt->prob[2][0][0][0];
  fmt->empty_y = fmt->skip < 0 && py >= 220;
  fmt->empty_uv = fmt->skip < 0 && puv >= 220;
  if (fmt->empty_y) empty_table(fmt->empty[0], py, 16);
  if (fmt->empty_uv) empty_table(fmt->empty[1], puv, 8);
  fmt->modes = r;
  return !r.error;
}

/* The type of a macroblock and its chroma mode have fixed probabilities and take over
 * 1.5 bits. So a few damaged bytes that claim a large image need no memory for it. */
static inline int modes_fit(const qw_frame *frame) {
  const size_t count = (size_t)((frame->width + 15) / 16) * ((frame->height + 15) / 16);
  return count * 3 / 16 <= (get24(frame->image) >> 5) + 16;
}

static inline int partition_header(Format *fmt, const qw_frame *frame) {
  return partition_layout(fmt, frame, frame->size, NULL, NULL) == 1 && modes_fit(frame);
}

/* The luma modes are DC, V, H and TM at 0 to 3; 4 splits the block. */
enum { DC, UP, LEFT, SPLIT = 4 };
typedef struct {
  uint8_t segment, skip, y, uv, small[16];
} Choice;

static inline int small_mode(Range *r, const uint8_t *p) {
  if (!decision(r, p[0])) return 0;
  if (!decision(r, p[1])) return 1;
  if (!decision(r, p[2])) return 2;
  if (!decision(r, p[3])) {
    if (!decision(r, p[4])) return 3;
    return 5 + decision(r, p[5]);
  }
  if (!decision(r, p[6])) return 4;
  if (!decision(r, p[7])) return 7;
  return 8 + decision(r, p[8]);
}

static void mode_row(Format *fmt, Choice *row, uint8_t *above, int cols) {
  uint8_t left[4] = {0};
  Range r = fmt->modes;
  for (int x = 0; x < cols; ++x, above += 4) {
    Choice *m = row + x;
    int id = 0;
    if (fmt->map) {
      int root = decision(&r, fmt->tree[0]);
      id = 2 * root + decision(&r, fmt->tree[root + 1]);
    }
    m->segment = id;
    m->skip = fmt->skip >= 0 && decision(&r, (unsigned)fmt->skip);
    if (decision(&r, 145)) {
      const int high = decision(&r, 156);
      m->y = 2 * high + decision(&r, high ? 128 : 163);
      static const uint8_t context[4] = {0, 2, 3, 1};
      memset(above, context[m->y], 4);
      memset(left, context[m->y], 4);
    } else {
      m->y = SPLIT;
      for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) {
          const int mode = small_mode(&r, qw_bmode[above[j]][left[i]]);
          m->small[4 * i + j] = above[j] = left[i] = (uint8_t)mode;
        }
    }
    m->uv = !decision(&r, 142)   ? DC
            : !decision(&r, 114) ? UP
                                 : LEFT + decision(&r, 183);
  }
  fmt->modes = r;
}

typedef struct {
  uint8_t y2, y[4], uv[4];
} Neighbors;

typedef struct {
  uint32_t ac, dc;
  int16_t coeff[25][16];
} Residue;

static inline __attribute__((always_inline)) unsigned category(Range *r,
                                                               const uint8_t *p) {
  if (!decision(r, p[6])) {
    if (!decision(r, p[7])) return 5 + decision(r, 159);
    unsigned high = decision(r, 165);
    return 7 + 2 * high + decision(r, 145);
  }
  static const uint8_t extra[4][11] = {
      {173, 148, 140},
      {176, 155, 140, 135},
      {180, 157, 141, 134, 130},
      {254, 254, 243, 230, 196, 177, 153, 140, 133, 130, 129},
  };
  const int high = decision(r, p[8]);
  const int cat = 2 * high + decision(r, p[9 + high]);
  unsigned value = 0;
  for (int i = 0; i < (cat == 3 ? 11 : 3 + cat); ++i)
    value = value * 2 + decision(r, extra[cat][i]);
  return value + (8u << cat) + 3;
}

static inline __attribute__((always_inline)) unsigned magnitude(Range *r,
                                                                const uint8_t *p) {
  if (!decision(r, p[3])) {
    if (!decision(r, p[4])) return 2;
    return 3 + decision(r, p[5]);
  }
  return category(r, p);
}

/* Check for 16 bits of lookahead after the high byte before using a
 * table. Leave room for that lookahead by refilling five bytes at a time. */
static inline __attribute__((always_inline)) int lookahead(Range *r) {
  if (__builtin_expect(r->bits < 16, 0)) {
    if (__builtin_expect(r->end - r->next < 8, 0)) return 0;
    uint64_t bits;
    memcpy(&bits, r->next, 8);
    r->value |= __builtin_bswap64(bits) >> (8 + r->bits);
    r->bits += 40;
    r->next += 5;
  }
  return 1;
}

/* Compare the high bits directly with a packed table entry. Setting
 * the corresponding low bits of the code to ones makes an exact tie
 * fall on the right, regardless of the entry's shift/range metadata.
 * The processor can prepare the code while the table load is pending. */
static inline int below(uint64_t code, uint32_t entry, unsigned bits) {
  const uint32_t suffix = (UINT32_C(1) << (32 - bits)) - 1;
  return ((uint32_t)(code >> 32) | suffix) < entry;
}

static inline __attribute__((always_inline)) unsigned larger_value(
    Range *r, const uint8_t *p, const Larger *item) {
  uint64_t v = r->value;
  if (!below(v, item->category, 8)) {
    int shift = (uint8_t)item->category;
    r->value = (v - ((uint64_t)(item->category >> 24) << 56)) << shift;
    r->bits -= shift;
    r->range = (uint8_t)(item->category >> 8);
    return category(r, p);
  }
  uint64_t two = (uint64_t)(item->two >> 16) << 48;
  uint64_t three = (uint64_t)(item->three >> 8) << 40;
  int is_two = below(v, item->two, 16), is_four = (uint32_t)(v >> 32) >= item->three;
  uint64_t start = is_four ? three : two;
  unsigned choice = is_four ? item->tail : item->tail >> 16;
  choice = is_two ? item->two : choice;
  uint64_t base = is_two ? 0 : start;
  int shift = (uint8_t)choice;
  r->value = (v - base) << shift;
  r->bits -= shift;
  r->range = (uint8_t)(choice >> 8);
  return 3 + is_four - is_two;
}

/* Return the number of positions before EOB, including an omitted DC.
 * A zero token rules out EOB at the next position. */
static __attribute__((noinline)) int read_slow(Range *reader,
                                               const uint8_t prob[16][3][11],
                                               int16_t *out, Step q, int pos,
                                               int context, int first) {
  Range r = *reader;
  for (;;) {
    const uint8_t *p = prob[pos][context];
    if ((context || pos == first) && !decision(&r, p[0])) break;
    while (!decision(&r, p[1])) {
      if (++pos == 16) goto done;
      p = prob[pos][0];
    }
    const int big = decision(&r, p[2]);
    const int val = big ? (int)magnitude(&r, p) : 1;
    out[zigzag[pos]] = (int16_t)(sign_value(&r, val) * (pos ? q.ac : q.dc));
    if (++pos == 16) break;
    context = big + 1;
  }
done:
  *reader = r;
  return pos;
}

/* Switch to individual binary decisions near the end of a partition. */
static __attribute__((noinline)) int read_table(
    Range *reader, const Format *fmt, int type, int16_t *out, Step q, int pos, int context) {
  Range r = *reader;
  /* The low seven bits are range - 128, the rest are the context.
   * For context one the slot is simply the normalized range. */
  unsigned slot = (context << 7) + r.range - 128;
  while (lookahead(&r)) {
    const Table *tab = fmt->fast[type][pos];
    const Prefix *item = &tab->state[slot];
    uint64_t v = r.value;
    if (below(v, item->end, 8)) {
      int shift = item->end & 7;
      r.value = v << shift;
      r.bits -= shift;
      r.range = (uint8_t)(item->end >> 16);
      goto done;
    }
    int value;
    if (below(v, item->unit, 24)) {
      uint64_t sign = (uint64_t)(item->sign >> 8) << 40;
      unsigned positive = below(v, item->sign, 24);
      uint64_t start = (uint64_t)(item->zero >> 16) << 48;
      int nz = !below(v, item->zero, 16);
      uint64_t base =
          nz ? (positive ? start : sign) : (uint64_t)(item->end >> 24) << 56;
      int shift = nz ? (uint8_t)item->end >> 3 : (uint8_t)item->zero;
      r.value = (v - base) << shift;
      r.bits -= shift;
      /* The two sign intervals get the even neighbours of the
       * pre-sign range, rounded up for a positive coefficient. */
      slot = nz ? ((item->end >> 8) + positive) & 254 : (item->zero >> 8) & 127;
      value = positive ? nz : -1;
    } else {
      int shift = (uint8_t)item->sign;
      /* If the second lookup would overrun the partition, rewind
       * to individual decisions by leaving this token unconsumed. */
      if (r.bits - shift < 16 && r.end - r.next < 8) break;
      r.value = (v - ((uint64_t)(item->unit >> 8) << 40)) << shift;
      r.bits -= shift;
      r.range = (uint8_t)item->unit;
      (void)lookahead(&r);
      value = larger_value(&r, fmt->prob[type][pos][slot >> 7], &tab->more[slot]);
      value = sign_value(&r, value);
      slot = 128 + r.range;
    }
    out[zigzag[pos]] = (int16_t)(value * (pos ? q.ac : q.dc));
    if (++pos == 16) {
      r.range = 128 + (slot & 127);
      goto done;
    }
  }
  context = slot >> 7;
  r.range = 128 + (slot & 127);
  *reader = r;
  return read_slow(reader, fmt->prob[type], out, q, pos, context, type == 0);
done:
  *reader = r;
  return pos;
}

static inline __attribute__((always_inline)) int read_coeff(
    Range *r, const Format *fmt, int type, int16_t *out, Step q, int pos, int context) {
  if (!fmt->fast[type][0])
    return read_slow(r, fmt->prob[type], out, q, pos, context, type == 0);
  /* Empty chroma and 16x16-mode blocks are common. The first interval
   * needs just the high byte, so an EOB can bypass the coefficient loop
   * even when its wider lookahead would require a refill. */
  if (r->bits >= 0 && type != 3) {
    unsigned slot = (context << 7) + r->range - 128;
    unsigned end = fmt->fast[type][pos]->state[slot].end;
    if (below(r->value, end, 8)) {
      unsigned shift = end & 7;
      r->value <<= shift;
      r->bits -= (int)shift;
      r->range = (uint8_t)(end >> 16);
      return pos;
    }
  }
  return read_table(r, fmt, type, out, q, pos, context);
}

static inline int empty_group(Range *r, const uint16_t *table, const uint8_t *top,
                              const uint8_t *side) {
  uint32_t t, s;
  memcpy(&t, top, 4);
  memcpy(&s, side, 4);
  if (t | s) return 0;
  unsigned entry = table[r->range - 128];
  int shift = (uint8_t)entry;
  unsigned length = entry >> 8;
  /* All EOB intervals start at zero. Test the narrowest one before
   * advancing, leaving the neighbouring contexts at zero on success. */
  if (r->bits < shift || r->value >= ((uint64_t)length << (56 - shift))) return 0;
  r->bits -= shift;
  r->value <<= shift;
  r->range = length;
  return 1;
}

static __attribute__((noinline)) void token_block(Range *r, const Format *fmt,
                                                  const Choice *m, Neighbors *top,
                                                  Neighbors *side, Residue *dst) {
  const int split = m->y == SPLIT;
  if (m->skip) {
    memset(top->y, 0, 4);
    memset(top->uv, 0, 4);
    memset(side->y, 0, 4);
    memset(side->uv, 0, 4);
    if (!split) side->y2 = top->y2 = 0;
    dst->ac = dst->dc = 0;
    return;
  }
  const Segment *s = fmt->segment + m->segment;
  memset(dst->coeff, 0, sizeof(dst->coeff));
  uint32_t ac = 0, dc = 0;
  if (!split) {
    int n = read_coeff(r, fmt, 1, dst->coeff[24], s->y2, 0, top->y2 + side->y2);
    side->y2 = top->y2 = n > 0;
    dc = (n > 0) << 24;
    ac = (n > 1) << 24;
  }
  if (split || !fmt->empty_y || !empty_group(r, fmt->empty[0], top->y, side->y)) {
    for (int i = 0; i < 4; ++i) {
      int left = side->y[i];
      for (int j = 0; j < 4; ++j) {
        const int b = i * 4 + j;
        const int n = read_coeff(r, fmt, split ? 3 : 0, dst->coeff[b], s->y, !split,
                                 left + top->y[j]);
        left = top->y[j] = n > !split;
        dc |= (n > 0 && split) << b;
        ac |= (n > 1) << b;
      }
      side->y[i] = left;
    }
  }
  if (!fmt->empty_uv || !empty_group(r, fmt->empty[1], top->uv, side->uv)) {
    for (int i = 0; i < 4; ++i) {
      int left = side->uv[i];
      for (int j = 0; j < 2; ++j) {
        const int b = 16 + i * 2 + j;
        uint8_t *up = top->uv + (i & 2) + j;
        int n = read_coeff(r, fmt, 2, dst->coeff[b], s->uv, 0, left + *up);
        left = *up = n > 0;
        dc |= (n > 0) << b;
        ac |= (n > 1) << b;
      }
      side->uv[i] = left;
    }
  }
  dst->ac = ac;
  dst->dc = dc;
}
#endif
