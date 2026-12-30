/* SPDX-License-Identifier: Apache-2.0 */
/* The last pass of the slower methods. The transforms are fixed by now. This chooses copies,
 * colour cache hits and prefix code groups by what they cost:
 *
 *   find copies -> cheapest path through each strip -> group the tiles -> path again -> emit
 *
 * All costs are in eighths of a bit, computed with integers so that every machine writes
 * the same file. */
#ifndef QUICKWEBP_WRITE_REFINE_H
#define QUICKWEBP_WRITE_REFINE_H
#include "write_adaptive.h"
#include "write_search.h"
#include "write_stream.h"

enum {
  MIN_KEY_BITS = 12,
  SHORTEST_COPY = 3,
  LONG_COPY = 16,
  SKIP_CHAIN_AT = 32,  /* A local match this long skips the hash chain. */
  SKIP_RUN_AT = 128,   /* Skip positions inside long runs at normal effort. */
  LONGEST_COPY = 4096,
  REFINE_GROUPS = MAX_GROUPS,
  SWITCH_COST = 32,
  FINE_REGIONS = 3, /* Tiles of 8 to 32 pixels share a group. */
  COARSE_REGIONS = 5,
  TILE_WORTH = 48
};

/* As in Command.item, a copy fits in one word: distance code minus one
 * above length minus one. Zero is free since matches start at length 3. */
typedef uint32_t Copy;

static inline int copy_length(Copy copy) { return (copy & (LONGEST_COPY - 1)) + (copy != 0); }

/* Only the path itself needs to survive until backtracking. */
typedef struct {
  uint16_t length : 13; /* Zero for one pixel, otherwise up to 4096. */
  uint16_t kind : 3;    /* From the left, from above, or the copy that was found. */
} Step;

typedef struct {
  uint32_t literal[4][256];
  uint32_t cache[2048], length[24], distance[40];
} Prices;

typedef struct {
  Layout *fmt;
  const uint32_t *p;
  int high, workers, count, jobs, symbols, most;
  unsigned up; /* Distance code for the pixel directly above. */
  Strip *strips;
  int32_t *before; /* Previous pixels with the same key, then storage for steps and hits. */
  uint16_t *run, *above; /* Lengths of copies from the left and from above. */
  Copy *found;
  int16_t *hits; /* Colour cache slot, or -1. */
  Step *steps; /* Strip s uses steps[pixel + s], as its end is the start of the next. */
  Prices *prices;
  uint16_t *rates; /* Prices again, by symbol and then group. */
  Feature *features;
  uint8_t *regions;
  uint32_t *hist, *total; /* Counts of every strip, and their sum. */
  uint32_t (*totals)[REFINE_GROUPS]; /* A row of tiles for every worker. */
} Refine;

/* log2(n) in 1/4096. The error of the parabola is below 0.01 bits. */
static inline uint32_t log2_fixed(uint32_t n) {
  const int k = 31 - __builtin_clz(n);
  const uint32_t f = (uint32_t)(((uint64_t)n << 12) >> k) - 4096;
  return ((uint32_t)k << 12) + f + ((f * (4096 - f) >> 12) * 1407 >> 12);
}

static void price(const uint32_t *hist, int n, uint32_t *out) {
  uint32_t total = 0;
  int used = 0;
  for (int i = 0; i < n; i++) total += hist[i], used += hist[i] != 0;
  const uint32_t all = log2_fixed(total + !total);
  for (int i = 0; i < n; i++) {
    /* Prefix codes have whole bits, and only an alphabet of one symbol is free. A symbol
     * that is not in use needs a long code and a place in the table, and if it is the
     * second one, all the others need a bit from then on. */
    uint32_t bits = 12 << 12;
    if (used == 1) bits += (uint32_t)qw_min((int)total, 1000) << 12;
    if (hist[i]) bits = used < 2 ? 0 : (uint32_t)qw_max(4096, (int)(all - log2_fixed(hist[i])));
    out[i] = (bits + 256) >> 9;
  }
}

static void price_group(const uint32_t *hist, int slots, Prices *out) {
  uint32_t green[MAX_GREEN];
  price(hist + GREEN, 280 + slots, green);
  memcpy(out->literal[1], green, sizeof(out->literal[1]));
  memcpy(out->length, green + 256, sizeof(out->length));
  memcpy(out->cache, green + 280, (size_t)slots * sizeof(*green));
  price(hist + RED, 256, out->literal[0]);
  price(hist + BLUE, 256, out->literal[2]);
  price(hist + ALPHA, 256, out->literal[3]);
  price(hist + DIST, 40, out->distance);
  for (int i = 0; i < 24; i++) out->length[i] += 8 * (uint32_t)payload(i);
  for (int i = 0; i < 40; i++) out->distance[i] += 8 * (uint32_t)payload(i);
}

static inline uint32_t pixel_price(const Prices *c, uint32_t x, int hit) {
  if (hit >= 0) return c->cache[hit];
  return c->literal[0][x & 255] + c->literal[1][(x >> 8) & 255] +
         c->literal[2][(x >> 16) & 255] + c->literal[3][x >> 24];
}

static inline void count_token(uint32_t *h, uint32_t x, int hit) {
  if (hit >= 0)
    h[CACHE + hit]++;
  else
    count_pixel(h, x, 1, 1);
}

/* Link every pixel to the last one that starts with the same pixels. Runs of one colour use
 * the length of the run instead, or every pixel of a run would find all the others. */
static void link_pixels(const uint32_t *p, int n, const uint16_t *run, int32_t *before,
                        int32_t *heads, int key_bits) {
  memset(heads, 0xff, sizeof(*heads) << key_bits);
  for (int i = 0; i + 2 < n; i++) {
    uint32_t key = run[i + 1] >= 2 ? run[i + 1] * 0x85ebca6bu : p[i + 1] * 197u + p[i + 2] * 17u;
    key = (key ^ p[i] * 0x9e3779b9u) * 0x27d4eb2fu >> (32 - key_bits);
    before[i] = heads[key];
    if (run[i + 1] == LONGEST_COPY) {
      /* Overlapping maximal runs share both their color and hash key.
       * Every link after the first simply points one pixel back. */
      int last = i;
      while (last + 17 < n && run[last + 17] == LONGEST_COPY) last += 16;
      for (int j = i + 1; j <= last; j++) before[j] = j - 1;
      i = last;
    }
    heads[key] = i;
  }
  before[n - 1] = -1;
  if (n > 1) before[n - 2] = -1;
}

static inline int region_of(const Layout *fmt, int x, int y) {
  if (fmt->groups <= 1) return 0;
  const int bits = region_bits(fmt);
  return fmt->regions[(y >> bits) * region_columns(fmt) + (x >> bits)];
}

/* Return the length of a run we can encode in one step, or zero to keep
 * searching. At high effort, only skip runs that reach the format limit. */
static inline int run_to_skip(const Refine *ctx, int i, int most) {
  const int length = qw_max(qw_min(ctx->run[i], most), ctx->above[i]);
  return length >= (ctx->high ? LONGEST_COPY : SKIP_RUN_AT) ? length : 0;
}

/* The next pixel's match extends the current one by one, up to the
 * format limit. Keep the running length in a register. */
static void match_lengths(const uint32_t *p, int start, int end, int distance, uint16_t *out) {
  const int first = qw_min(end, qw_max(start, distance));
  if (first > start) memset(out + start, 0, (size_t)(first - start) * sizeof(*out));
  /* A suffix minimum gives the first mismatch at or after each lane.
   * If there isn't one, extend through the first run in the next vector. */
  const uint16x8_t lane = {0, 1, 2, 3, 4, 5, 6, 7};
  const uint16x8_t none = vdupq_n_u16(UINT16_MAX);
  uint16x8_t carry = vdupq_n_u16(0);
  const uint16x8_t remaining = {8, 7, 6, 5, 4, 3, 2, 1};
  while (end - first >= 8) {
    /* Equal spans need no per-lane suffix scan. Generate the descending
     * lengths directly, capped at the maximum VP8L copy length. */
    const int block = qw_max(first, end - 64);
    if (end - block == 64 && p[block] == p[block - distance] &&
        !memcmp(p + block, p + block - distance, 64 * sizeof(*p))) {
      uint16x8_t lengths = vaddq_u16(carry, remaining);
      for (int j = 0; j < 64; j += 8) {
        end -= 8;
        vst1q_u16(out + end, vminq_u16(lengths, vdupq_n_u16(LONGEST_COPY)));
        lengths = vaddq_u16(lengths, vdupq_n_u16(8));
      }
      carry = vminq_u16(vaddq_u16(carry, vdupq_n_u16(64)), vdupq_n_u16(LONGEST_COPY));
      continue;
    }
    while (end - block >= 8) {
      end -= 8;
      const uint32_t *a = p + end, *b = a - distance;
      uint32x4_t lo = vceqq_u32(vld1q_u32(a), vld1q_u32(b));
      uint32x4_t hi = vceqq_u32(vld1q_u32(a + 4), vld1q_u32(b + 4));
      uint16x8_t stop = vorrq_u16(lane, vcombine_u16(vmovn_u32(lo), vmovn_u32(hi)));
      stop = vminq_u16(stop, vextq_u16(stop, none, 1));
      stop = vminq_u16(stop, vextq_u16(stop, none, 2));
      stop = vminq_u16(stop, vextq_u16(stop, none, 4));
      stop = vminq_u16(stop, vaddq_u16(carry, vdupq_n_u16(8)));
      uint16x8_t lengths = vminq_u16(vsubq_u16(stop, lane), vdupq_n_u16(LONGEST_COPY));
      vst1q_u16(out + end, lengths);
      carry = vdupq_laneq_u16(lengths, 0);
    }
  }
  int length = vgetq_lane_u16(carry, 0);
  for (int i = end - 1; i >= first; i--) {
    length = p[i] == p[i - distance] ? qw_min(length + 1, LONGEST_COPY) : 0;
    out[i] = (uint16_t)length;
  }
}

/* Scan backward for vertical matches, then forward for dictionary matches.
 * The path search skips the same runs, so it needs no entries inside them. */
static void find_strip(void *opaque, size_t task) {
  const Refine *ctx = opaque;
  const uint32_t *p = ctx->p;
  const int width = ctx->fmt->pitch, depth = ctx->high ? 64 : 12;
  for (int s = (int)task; s < ctx->count; s += ctx->jobs) {
    const int start = ctx->strips[s].start, end = ctx->strips[s].end;
    match_lengths(p, start, end, width, ctx->above);
    for (int i = start; i < end; i++) {
      const int most = qw_min(end - i, LONGEST_COPY);
      const int plain = run_to_skip(ctx, i, most);
      if (plain) {
        memset(ctx->found + i, 0, (size_t)plain * sizeof(*ctx->found));
        i += plain - 1;
        continue;
      }
      int best = qw_max(SHORTEST_COPY - 1, qw_max(qw_min(ctx->run[i], most), ctx->above[i]));
      Copy copy = 0;
      /* Reuse the suffix of a long match to avoid another chain search. */
      if (i > start && copy_length(ctx->found[i - 1]) > (ctx->high ? 64 : LONG_COPY)) {
        copy = ctx->found[i - 1] - 1;
        if (copy_length(copy) < LONGEST_COPY - 1) {
          ctx->found[i] = copy;
          continue;
        }
      }
      int left = best < SKIP_CHAIN_AT ? depth : 0, distance = 0;
      for (int q = ctx->before[i]; q >= 0 && left && best < most; q = ctx->before[q], left--) {
        if (i - q > MAX_COPY_DISTANCE) break;
        if (p[q + best] != p[i + best] || !same_pair(p + q, p + i)) continue;
        const int length = repeat_length(p + i, p + q, most);
        if (length > best) best = length, distance = i - q;
      }
      if (distance) copy = ((qw_near_code(distance, width) - 1) << 12) | (unsigned)(best - 1);
      ctx->found[i] = copy;
    }
  }
}

/* No token can reach more than LONGEST_COPY pixels ahead. */
static inline void reach(Step *steps, uint64_t *costs, int to, uint64_t cost, int length,
                         int kind) {
  uint64_t *best = costs + (to & (LONGEST_COPY - 1));
  if (cost < *best) {
    *best = cost;
    steps[to] = (Step){(uint16_t)length, (uint16_t)kind};
  }
}

static inline unsigned copy_code(const Refine *ctx, int i, int kind) {
  return kind == 0 ? 2 : kind == 1 ? ctx->up : (ctx->found[i] >> 12) + 1;
}

/* Each position is a possible token boundary. Try the longest match in
 * each prefix class because all lengths in the class cost the same.
 * For a continuation of the previous match, try only the full length. */
static uint64_t cheapest_path(const Refine *ctx, const Strip *st, Step *steps) {
  const Layout *fmt = ctx->fmt;
  const int width = fmt->pitch;
  const int bits = region_bits(fmt);
  const Prices *c = ctx->prices;
  const int left = prefix(2), up = prefix(ctx->up);
  uint64_t costs[LONGEST_COPY];
  memset(costs, 0xff, sizeof(costs));
  costs[st->start & (LONGEST_COPY - 1)] = 0;
  int last_distance = 0;
  int y = st->start / width, x = st->start - y * width, after_plain = 0;
  for (int i = st->start; i < st->end; i++) {
    const int slot = i & (LONGEST_COPY - 1);
    const uint64_t base = costs[slot];
    const int most = qw_min(st->end - i, LONGEST_COPY);
    if (x >= width) y += x / width, x %= width;
    const int plain = run_to_skip(ctx, i, most);
    if (fmt->groups > 1 && (after_plain || !(x & ((1 << bits) - 1))))
      c = ctx->prices + region_of(fmt, x, y);
    after_plain = plain != 0;
    if (plain) {
      /* Retire skipped positions before inserting the new endpoint. A
       * maximal copy ends in the same slot as its starting position. */
      const int first = qw_min(plain, LONGEST_COPY - slot);
      memset(costs + slot, 0xff, (size_t)first * sizeof(*costs));
      if (first < plain) memset(costs, 0xff, (size_t)(plain - first) * sizeof(*costs));
      const int kind = ctx->above[i] == plain;
      const uint32_t cost = c->distance[kind ? up : left] + c->length[prefix((unsigned)plain)];
      reach(steps, costs, i + plain, base + cost, plain, kind);
      i += plain - 1;
      x += plain;
      last_distance = 0;
      continue;
    }
    x++;
    costs[slot] = UINT64_MAX;
    reach(steps, costs, i + 1, base + pixel_price(c, ctx->p[i], ctx->hits[i]), 0, 0);
    const Copy copy = ctx->found[i];
    const int distance = (int)(copy >> 12) + 1;
    const int lengths[3] = {qw_min(ctx->run[i], most), ctx->above[i], copy_length(copy)};
    for (int kind = 0; kind < 3; kind++) {
      const int full = lengths[kind];
      if (full < SHORTEST_COPY) continue;
      const int cls = kind == 0 ? left : kind == 1 ? up : prefix((unsigned)distance);
      const uint64_t cost = base + c->distance[cls];
      const int most_class = prefix((unsigned)full);
      reach(steps, costs, i + full, cost + c->length[most_class], full, kind);
      const int continues_match = i > st->start &&
                          (kind == 0   ? ctx->run[i - 1] > full
                           : kind == 1 ? ctx->above[i - 1] > full
                                       : distance == last_distance);
      if (continues_match) continue;
      for (int k = 2; k < most_class; k++) {
        const int length = k < 4 ? k + 1 : (2 + (k & 1) + 1) << ((k >> 1) - 1);
        reach(steps, costs, i + length, cost + c->length[k], length, kind);
      }
    }
    last_distance = copy ? distance : 0;
  }
  return costs[st->end & (LONGEST_COPY - 1)];
}

/* Turn the path around, so that `length` belongs to the pixel where a token starts. */
static void reverse_path(const Strip *st, Step *steps) {
  Step next = steps[st->end];
  for (int i = st->end; i > st->start;) {
    const int from = i - (next.length ? next.length : 1);
    const Step token = next;
    next = from > st->start ? steps[from] : (Step){0};
    steps[from] = token;
    i = from;
  }
}

static void path_strip(void *opaque, size_t task) {
  const Refine *ctx = opaque;
  for (int s = (int)task; s < ctx->count; s += ctx->jobs) {
    Strip *st = ctx->strips + s;
    Step *steps = ctx->steps + s;
    st->cost = cheapest_path(ctx, st, steps);
    reverse_path(st, steps);
  }
}

static void initial_path(void *opaque, size_t task) {
  const Refine *ctx = opaque;
  for (int s = (int)task; s < ctx->count; s += ctx->jobs) {
    const Strip *st = ctx->strips + s;
    Step *steps = ctx->steps + s;
    /* No prices yet: take the longest copy, or a pixel. Short copies from far away would
     * make such distances look cheap. */
    for (int i = st->start; i < st->end;) {
      const int most = qw_min(st->end - i, LONGEST_COPY);
      int length = qw_min(ctx->run[i], most), kind = 0;
      if (ctx->above[i] > length) length = ctx->above[i], kind = 1;
      const int found = copy_length(ctx->found[i]);
      if (found > length + 1) length = found, kind = 2;
      if (length < SHORTEST_COPY || (kind == 2 && length < LONG_COPY)) length = 0;
      steps[i] = (Step){(uint16_t)length, (uint16_t)kind};
      i += length ? length : 1;
    }
  }
}

/* Calls for every token of a strip: its pixel, length (0 for a pixel) and distance code. */
#define EACH_TOKEN(ctx, s, i, length, code)                                                   \
  for (int i = (ctx)->strips[s].start, length, code;                                          \
       i < (ctx)->strips[s].end &&                                                            \
       (length = (ctx)->steps[i + (s)].length,                                                \
        code = length ? (int)copy_code(ctx, i, (ctx)->steps[i + (s)].kind)                    \
                      : 0,                                                                    \
        1);                                                                                   \
       i += length ? length : 1)

static void count_tokens(void *opaque, size_t task) {
  const Refine *ctx = opaque;
  const int width = ctx->fmt->pitch;
  for (int s = (int)task; s < ctx->count; s += ctx->jobs) {
    uint32_t *hist = ctx->hist + (size_t)s * ctx->fmt->groups * ctx->symbols;
    memset(hist, 0, (size_t)ctx->fmt->groups * ctx->symbols * sizeof(*hist));
    EACH_TOKEN(ctx, s, i, length, code) {
      uint32_t *h = hist + (size_t)region_of(ctx->fmt, i % width, i / width) * ctx->symbols;
      if (length) {
        h[LENGTH + prefix((unsigned)length)]++;
        h[DIST + prefix((unsigned)code)]++;
      } else {
        count_token(h, ctx->p[i], ctx->hits[i]);
      }
    }
  }
}

/* What the pixels of each tile cost on average, by channel. */
static void tile_features(void *opaque, size_t task) {
  const Refine *ctx = opaque;
  const Layout *fmt = ctx->fmt;
  const int width = fmt->pitch, bits = region_bits(fmt), columns = region_columns(fmt);
  const Prices *c = ctx->prices;
  for (int s = (int)task; s < ctx->count; s += ctx->jobs) {
    const int first = ctx->strips[s].start / width >> bits;
    const int last = ((ctx->strips[s].end - 1) / width >> bits) + 1;
    memset(ctx->features + first * columns, 0,
           (size_t)(last - first) * columns * sizeof(Feature));
    EACH_TOKEN(ctx, s, i, length, code) {
      Feature *f = ctx->features + (i / width >> bits) * columns + (i % width >> bits);
      const uint32_t x = ctx->p[i];
      if (length) {
        f->green += (int)c->length[prefix((unsigned)length)];
        f->green += (int)c->distance[prefix((unsigned)code)];
      } else if (ctx->hits[i] >= 0) {
        f->green += (int)c->cache[ctx->hits[i]];
      } else {
        f->red += (int)c->literal[0][x & 255];
        f->green += (int)c->literal[1][(x >> 8) & 255];
        f->blue += (int)c->literal[2][(x >> 16) & 255];
        if (c->literal[3][x >> 24] > 8) f->alpha += (int)c->literal[3][x >> 24];
      }
    }
    for (int k = first * columns; k < last * columns; k++) {
      Feature *f = ctx->features + k;
      const int shift = 2 * bits - 1; /* Sixteenths of a bit. */
      /* One that is not opaque makes the others of its group take a bit more. */
      const int alpha = f->alpha ? 64 + (f->alpha >> (shift + 1)) : 0;
      *f = (Feature){f->red >> shift, f->green >> shift, f->blue >> shift, alpha};
    }
  }
}

static void nearest_groups(uint32_t (*totals)[REFINE_GROUPS], int columns, int groups,
                           uint8_t *regions) {
  for (int x = 0; x < columns; x++) {
    /* The map repeats a group for next to nothing. */
    int best = x ? regions[x - 1] : regions[x];
    totals[x][best] -= (uint32_t)qw_min(SWITCH_COST, (int)totals[x][best]);
    for (int k = 0; k < groups; k++)
      if (totals[x][k] < totals[x][best]) best = k;
    regions[x] = (uint8_t)best;
  }
}

/* Keep a multiple of eight prices per symbol. A price is at most
 * (1000 + 12) * 8 plus the extra bits of a copy, so even four literal
 * prices can be combined in 16 bits before widening the tile totals. */
static inline int rate_stride(int groups) {
  _Static_assert(REFINE_GROUPS % 8 == 0, "tile totals fit whole vectors");
  return (groups + 7) & ~7;
}

static inline void add_rates(uint32_t *total, uint16x8_t prices) {
  vst1q_u32(total, vaddw_u16(vld1q_u32(total), vget_low_u16(prices)));
  vst1q_u32(total + 4, vaddw_u16(vld1q_u32(total + 4), vget_high_u16(prices)));
}

/* Move every tile to the group whose codes suit its tokens best. */
static void assign_tiles(void *opaque, size_t task) {
  const Refine *ctx = opaque;
  const Layout *fmt = ctx->fmt;
  const int width = fmt->pitch, bits = region_bits(fmt), columns = region_columns(fmt);
  const int groups = fmt->groups, stride = rate_stride(groups);
  for (int s = (int)task; s < ctx->count; s += ctx->jobs) {
    uint32_t(*totals)[REFINE_GROUPS] = ctx->totals + task * columns;
    int row = ctx->strips[s].start / width >> bits;
    memset(totals, 0, (size_t)columns * sizeof(*totals));
    EACH_TOKEN(ctx, s, i, length, code) {
      const int y = i / width >> bits;
      if (y != row) {
        nearest_groups(totals, columns, groups, ctx->regions + row * columns);
        memset(totals, 0, (size_t)columns * sizeof(*totals));
        row = y; /* No token starts in the tiles between. */
      }
      const uint32_t x = ctx->p[i];
      uint32_t *total = totals[i % width >> bits];
      const uint16_t *a, *b;
      if (length || ctx->hits[i] >= 0) {
        const int first = length ? LENGTH + prefix((unsigned)length) : CACHE + ctx->hits[i];
        const int second = length ? DIST + prefix((unsigned)code) : ctx->symbols; /* Free. */
        a = ctx->rates + first * stride;
        b = ctx->rates + second * stride;
        for (int k = 0; k < stride; k += 8)
          add_rates(total + k, vaddq_u16(vld1q_u16(a + k), vld1q_u16(b + k)));
      } else {
        const uint16_t *red = ctx->rates + (RED + (x & 255)) * stride;
        const uint16_t *blue = ctx->rates + (BLUE + ((x >> 16) & 255)) * stride;
        a = ctx->rates + (GREEN + ((x >> 8) & 255)) * stride;
        b = ctx->rates + (ALPHA + (x >> 24)) * stride;
        for (int k = 0; k < stride; k += 8) {
          uint16x8_t ga = vaddq_u16(vld1q_u16(a + k), vld1q_u16(b + k));
          uint16x8_t rb = vaddq_u16(vld1q_u16(red + k), vld1q_u16(blue + k));
          add_rates(total + k, vaddq_u16(ga, rb));
        }
      }
    }
    nearest_groups(totals, columns, groups, ctx->regions + row * columns);
  }
}

/* Bits of a group with its tables. */
static size_t group_size(const uint32_t *hist, int slots) {
  return tables(NULL, hist, slots, NULL);
}

static size_t merged_size(const uint32_t *a, const uint32_t *b, int symbols) {
  uint32_t sum[CACHE + 2048];
  for (int i = 0; i < symbols; i++) sum[i] = a[i] + b[i];
  return group_size(sum, symbols - CACHE);
}

/* Join groups for as long as that makes the file smaller. */
static int merge_groups(uint32_t *hist, int groups, int symbols, uint8_t *regions, int tiles) {
  int64_t sizes[REFINE_GROUPS], gains[REFINE_GROUPS][REFINE_GROUPS];
  uint8_t into[REFINE_GROUPS];
  for (int i = 0; i < groups; i++) {
    into[i] = (uint8_t)i;
    sizes[i] = (int64_t)group_size(hist + i * symbols, symbols - CACHE);
    for (int j = 0; j < i; j++)
      gains[i][j] = sizes[i] + sizes[j] -
                    (int64_t)merged_size(hist + i * symbols, hist + j * symbols, symbols);
  }
  for (;;) {
    int64_t best = 0;
    int a = 0, b = 0;
    for (int i = 0; i < groups; i++)
      for (int j = 0; j < i; j++)
        if (into[i] == i && into[j] == j && gains[i][j] > best) best = gains[i][j], a = j, b = i;
    if (a == b) break;
    for (int i = 0; i < symbols; i++) hist[a * symbols + i] += hist[b * symbols + i];
    sizes[a] += sizes[b] - best;
    for (int i = 0; i < groups; i++) {
      if (into[i] == b) into[i] = (uint8_t)a;
      if (into[i] != i || i == a) continue;
      gains[qw_max(i, a)][qw_min(i, a)] =
          sizes[i] + sizes[a] -
          (int64_t)merged_size(hist + i * symbols, hist + a * symbols, symbols);
    }
  }
  uint8_t id[REFINE_GROUPS];
  int count = 0;
  for (int i = 0; i < groups; i++) {
    if (into[i] != i) continue;
    if (count != i) memcpy(hist + count * symbols, hist + i * symbols, (size_t)symbols * 4);
    id[i] = (uint8_t)count++;
  }
  for (int i = 0; i < tiles; i++) regions[i] = id[into[regions[i]]];
  return count;
}

/* Bits that an alphabet takes, and about four more for the length of every code. */
static uint64_t alphabet_price(const uint32_t *hist, int n) {
  uint8_t lens[2048];
  uint64_t bits = 0;
  int used = 0;
  for (int i = 0; i < n; i++) used += hist[i] != 0;
  if (used < 2) return 0;
  lengths(hist, n, 15, lens);
  for (int i = 0; i < n; i++) bits += (uint64_t)hist[i] * lens[i];
  return bits + 4 * (uint64_t)used;
}

/* The cache holds every pixel that came before, however that was coded. */
typedef struct {
  const Refine *ctx;
  uint64_t cost[12];
  uint8_t sizes[12];
  int count, jobs;
} CacheWork;

static uint64_t cache_cost(const uint32_t *hist, const uint32_t *hits, int bits) {
  uint64_t cost = alphabet_price(hist + GREEN, 256) + alphabet_price(hist + RED, 256) +
                  alphabet_price(hist + BLUE, 256) + alphabet_price(hist + ALPHA, 256);
  /* Pixels and cache hits share an alphabet. */
  if (bits) {
    uint32_t pixels = 0, slots = 0;
    for (int i = 0; i < 256; i++) pixels += hist[GREEN + i];
    for (int i = 0; i < 1 << bits; i++) slots += hits[i];
    const uint32_t both[2] = {pixels, slots};
    cost += alphabet_price(hits, 1 << bits) + alphabet_price(both, 2);
  }
  return cost;
}

/* Each smaller cache uses a prefix of the same hash. A miss in one
 * must miss in every smaller cache. Record the four colour counts at
 * the largest miss and accumulate them at the end of the scan. */
typedef struct {
  uint32_t literals[12][CACHE];
  uint32_t previous[4096], hits[4096];
} CacheScan;

WRITE_INLINE void insert_all(CacheScan *scan, uint32_t x, int literal) {
  /* Adding a leading one locates each cache in a disjoint range.
   * Shift it out with one hash bit to select the next smaller cache. */
  const unsigned index = 2048 + cache_slot(x, 11);
  if (literal) {
    int miss = 11;
    for (unsigned j = index; miss && scan->previous[j] == x; j >>= 1) {
      ++scan->hits[j];
      --miss;
    }
    count_pixel(scan->literals[miss], x, 1, 1);
    if (!miss) return;
  }
  WRITE_UNROLL
  for (int k = 0; k < 11; k++) scan->previous[index >> k] = x;
}

WRITE_INLINE void cache_tokens(const Refine *ctx, int bits, uint32_t *hist, uint32_t *cache,
                               CacheScan *scan) {
  for (int s = 0; s < ctx->count; s++) {
    const Strip *st = ctx->strips + s;
    for (int i = st->start; i < st->end;) {
      const Step token = ctx->steps[i + s];
      if (token.length) {
        const int end = i + token.length;
        if (bits) {
          /* The last period of an overlapping copy overwrites all
           * earlier cache entries. One update per run suffices. */
          const int width = ctx->fmt->pitch;
          const int distance = token.kind == 0 ? 1 : token.kind == 1 ? width
              : (int)qw_back_pixels(copy_code(ctx, i, token.kind), width);
          int j = qw_max(i, end - distance);
          for (;;) {
            const uint32_t x = ctx->p[j];
            if (scan)
              insert_all(scan, x, 0);
            else
              cache[cache_slot(x, bits)] = x;
            if (++j == end) break;
            j += ctx->run[j];
            if (j >= end) break;
          }
        }
        i = end;
        continue;
      }
      const uint32_t x = ctx->p[i++];
      if (scan) {
        insert_all(scan, x, 1);
        continue;
      }
      const unsigned slot = bits ? cache_slot(x, bits) : 0;
      count_token(hist, x, bits && cache[slot] == x ? (int)slot : -1);
      cache[slot] = x;
    }
  }
}

static void scan_caches(CacheWork *work, CacheScan *scan) {
  memset(scan, 0, sizeof(*scan));
  for (int i = 1; i < 12; i++) scan->previous[1 << i] = UINT32_MAX;
  cache_tokens(work->ctx, 11, NULL, NULL, scan);
  for (int i = 11; i >= 0; i--) {
    uint32_t *h = scan->literals[i];
    work->cost[i] = cache_cost(h, scan->hits + (1 << i), i);
    if (i)
      for (int j = 0; j < CACHE; j++) scan->literals[i - 1][j] += h[j];
  }
}

static void price_cache(void *opaque, size_t task) {
  CacheWork *work = opaque;
  const Refine *ctx = work->ctx;
  for (int k = (int)task; k < work->count; k += work->jobs) {
    const int bits = work->sizes[k];
    uint32_t cache[2048], hist[CACHE + 2048] = {0};
    clear_cache(cache, bits);
    cache_tokens(ctx, bits, hist, cache, NULL);
    work->cost[k] = cache_cost(hist, hist + CACHE, bits);
  }
}

static void fill_hits(const uint32_t *p, int n, int bits, int16_t *hits) {
  uint32_t cache[2048];
  if (!bits) {
    memset(hits, 0xff, (size_t)n * sizeof(*hits));
    return;
  }
  clear_cache(cache, bits);
  for (int i = 0; i < n; i++) {
    const unsigned slot = cache_slot(p[i], bits);
    hits[i] = cache[slot] == p[i] ? (int16_t)slot : (int16_t)-1;
    cache[slot] = p[i];
  }
}

static void count_all(const Refine *ctx) {
  uint32_t *total = ctx->total;
  qw_parallel(ctx->jobs, (void *)ctx, count_tokens);
  const size_t n = (size_t)ctx->fmt->groups * ctx->symbols;
  memset(total, 0, n * sizeof(*total));
  for (int s = 0; s < ctx->count; s++)
    for (size_t i = 0; i < n; i++) total[i] += ctx->hist[s * n + i];
}

static void write_tokens(void *opaque, size_t task) {
  const Refine *ctx = opaque;
  const int width = ctx->fmt->pitch;
  for (int s = (int)task; s < ctx->count; s += ctx->jobs) {
    Strip *st = ctx->strips + s;
    st->bits = 0;
    st->hist = ctx->hist + (size_t)s * ctx->fmt->groups * ctx->symbols;
    st->cursor = st->begin;
    memset(st->hist, 0, (size_t)ctx->fmt->groups * ctx->symbols * sizeof(*st->hist));
    EACH_TOKEN(ctx, s, i, length, code) {
      uint32_t *h = st->hist + (size_t)region_of(ctx->fmt, i % width, i / width) * ctx->symbols;
      if (length) {
        copy_pixels(st, h, i, length, (unsigned)code);
      } else {
        count_token(h, ctx->p[i], ctx->hits[i]);
        if (ctx->hits[i] >= 0) *st->cursor++ = (Command){i, (unsigned)ctx->hits[i] << 12};
      }
    }
  }
}

static int refine_memory(qw_workspace *mem, Refine *ctx, int n) {
  const int tiles = region_count(ctx->fmt), columns = region_columns(ctx->fmt);
  ctx->strips = qw_scratch_zero(mem, ctx->count, sizeof(*ctx->strips));
  ctx->run = qw_scratch(mem, (size_t)n * 2 * sizeof(*ctx->run));
  ctx->above = ctx->run ? ctx->run + n : NULL;
  ctx->found = qw_scratch(mem, (size_t)qw_max(n, 1 << MIN_KEY_BITS) * sizeof(*ctx->found));
  ctx->regions = qw_scratch_zero(mem, tiles, 1);
  ctx->features = qw_scratch(mem, (size_t)tiles * sizeof(*ctx->features));
  ctx->prices = qw_scratch(mem, (size_t)ctx->most * sizeof(*ctx->prices));
  ctx->totals = qw_scratch(mem, (size_t)ctx->jobs * columns * sizeof(*ctx->totals));
  return ctx->strips && ctx->run && ctx->found && ctx->regions && ctx->features && ctx->prices &&
         ctx->totals;
}

/* The size of these depends on the colour cache. */
static int count_memory(qw_workspace *mem, Refine *ctx) {
  const size_t all = (size_t)ctx->most * ctx->symbols;
  ctx->hist = qw_scratch(mem, ctx->count * all * sizeof(*ctx->hist));
  ctx->total = qw_scratch(mem, all * sizeof(*ctx->total));
  /* The last vector may include padding, ignored by nearest_groups(). */
  ctx->rates = qw_scratch_zero(mem, (size_t)(ctx->symbols + 1) * rate_stride(ctx->most),
                               sizeof(*ctx->rates));
  return ctx->hist && ctx->total && ctx->rates;
}

static void refine_free(qw_workspace *mem, Refine *ctx) {
  qw_drop(mem, ctx->rates);
  qw_drop(mem, ctx->total);
  qw_drop(mem, ctx->hist);
  qw_drop(mem, ctx->totals);
  qw_drop(mem, ctx->prices);
  qw_drop(mem, ctx->features);
  qw_drop(mem, ctx->regions);
  qw_drop(mem, ctx->before);
  qw_drop(mem, ctx->found);
  qw_drop(mem, ctx->run);
  qw_drop(mem, ctx->strips);
}

/* Returns 0 if out of memory. */
static int find_copies(qw_workspace *mem, Refine *ctx, int n) {
  const uint32_t *p = ctx->p;
  match_lengths(p, 0, n, 1, ctx->run);
  const int max_bits = ctx->fmt->entries ? 16 : 20;
  const int key_bits = qw_min(max_bits, qw_max(MIN_KEY_BITS, 31 - __builtin_clz((unsigned)n)));
  ctx->before = qw_scratch(mem, ((size_t)n + ctx->count) * sizeof(*ctx->before));
  if (!ctx->before) return 0;
  /* The heads are dead before the first match is stored. Use the same
   * space, capped at the distance window or less for packed indices. */
  link_pixels(p, n, ctx->run, ctx->before, (int32_t *)ctx->found, key_bits);
  qw_parallel(ctx->jobs, ctx, find_strip);
  /* The chains are dead once every strip has its matches. A step and a
   * cache index fit in each link, plus one extra endpoint per strip. */
  _Static_assert(sizeof(Step) == 2, "path fits in chains");
  ctx->steps = (Step *)ctx->before;
  ctx->hits = (int16_t *)(ctx->steps + n + ctx->count);
  qw_parallel(ctx->jobs, ctx, initial_path);
  return 1;
}

static void choose_cache(Refine *ctx, int n, uint32_t seen) {
  CacheWork work = {.ctx = ctx};
  for (int i = 0; i < 12; i++)
    if (ctx->high || i == 0 || i == 6 || i == 10) work.sizes[work.count++] = (uint8_t)i;
  if (!(seen & 0xffff00ffu)) {
    work.count = 1;
  } else {
    work.jobs = qw_workers(ctx->workers, work.count, 1);
    if (ctx->high && work.jobs == 1 && (size_t)n * 2 >= sizeof(CacheScan) + 2) {
      /* Borrow the space for hits until the result is known. Round
       * up to the next whole link for 32-bit alignment. */
      CacheScan *scan = (CacheScan *)(ctx->before + ((n + ctx->count + 1) / 2));
      scan_caches(&work, scan);
    } else {
      qw_parallel(work.jobs, &work, price_cache);
    }
  }
  int best = 0;
  /* A cache makes tables longer, and takes from what groups save. */
  for (int i = 1; i < work.count; i++)
    if (work.cost[i] < (best ? work.cost[best] : work.cost[0] / 100 * 97)) best = i;
  ctx->fmt->cache_bits = work.sizes[best];
  ctx->symbols = CACHE + slots(ctx->fmt);
  fill_hits(ctx->p, n, ctx->fmt->cache_bits, ctx->hits);
}

static void price_groups(const Refine *ctx) {
  for (int k = 0; k < ctx->fmt->groups; k++)
    price_group(ctx->total + (size_t)k * ctx->symbols, ctx->symbols - CACHE, ctx->prices + k);
}

/* The same prices in the order in which assign_tiles() compares them. */
static void fill_rates(const Refine *ctx) {
  const int groups = rate_stride(ctx->fmt->groups);
  for (int k = 0; k < ctx->fmt->groups; k++) {
    const Prices *c = ctx->prices + k;
    uint16_t *rates = ctx->rates + k;
    for (int i = 0; i < 256; i++) {
      rates[(RED + i) * groups] = (uint16_t)c->literal[0][i];
      rates[(GREEN + i) * groups] = (uint16_t)c->literal[1][i];
      rates[(BLUE + i) * groups] = (uint16_t)c->literal[2][i];
      rates[(ALPHA + i) * groups] = (uint16_t)c->literal[3][i];
    }
    for (int i = 0; i < 24; i++) rates[(LENGTH + i) * groups] = (uint16_t)c->length[i];
    for (int i = 0; i < 40; i++) rates[(DIST + i) * groups] = (uint16_t)c->distance[i];
    for (int i = CACHE; i < ctx->symbols; i++)
      rates[i * groups] = (uint16_t)c->cache[i - CACHE];
    rates[ctx->symbols * groups] = 0;
  }
}

/* A tile of the map takes a bit or two. That is much where tiles have few bits themselves. */
static void size_regions(const Refine *ctx) {
  uint64_t cost = 0;
  for (int s = 0; s < ctx->count; s++) cost += ctx->strips[s].cost;
  int bits = FINE_REGIONS;
  for (; bits < COARSE_REGIONS; bits++) {
    ctx->fmt->region_shift = bits - ctx->fmt->tile_bits;
    if (cost / 8 > (uint64_t)region_count(ctx->fmt) * TILE_WORTH) break;
  }
  ctx->fmt->region_shift = bits - ctx->fmt->tile_bits;
}

/* The first groups have similar costs by channel. Then tiles move to where they cost least. */
static void group_tiles(Refine *ctx, int restart) {
  Layout *fmt = ctx->fmt;
  const int tiles = region_count(fmt);
  if (restart) {
    Feature centres[MAX_GROUPS];
    qw_parallel(ctx->jobs, ctx, tile_features);
    fmt->groups = cluster(ctx->features, tiles, qw_min(ctx->most, tiles), ctx->regions, centres);
    assign_regions(ctx->features, centres, fmt->groups, ctx->regions, 0, tiles);
  }
  count_all(ctx);
  if (fmt->groups == 1) return;
  for (int turn = 0; turn < (ctx->high ? 4 : 2); turn++) {
    price_groups(ctx);
    fill_rates(ctx);
    qw_parallel(ctx->jobs, ctx, assign_tiles);
    count_all(ctx);
  }
  fmt->groups = merge_groups(ctx->total, fmt->groups, ctx->symbols, ctx->regions, tiles);
}

/* Every copy and cache hit takes a command. */
static Command *command_memory(qw_workspace *mem, const Refine *ctx) {
  size_t total = 0, counts[MAX_STRIPS] = {0};
  for (int s = 0; s < ctx->count; s++) {
    EACH_TOKEN(ctx, s, i, length, code) {
      (void)code;
      counts[s] += length || ctx->hits[i] >= 0;
    }
    total += counts[s];
  }
  Command *events = qw_scratch(mem, (total + 1) * sizeof(*events)), *next = events;
  for (int s = 0; events && s < ctx->count; next += counts[s++]) ctx->strips[s].begin = next;
  return events;
}

/* Writes the image if that takes less than `limit` bytes. Returns 0 if out of memory, and
 * leaves *out alone if the image is not smaller. `seen` has the bits that differ from zero
 * in any pixel. */
static int refine(qw_workspace *mem, int workers, Layout fmt, const uint32_t *p, uint32_t seen,
                  int high, size_t limit, uint8_t **out, size_t *size) {
  const int n = fmt.pitch * fmt.height;
  fmt.refined = 1;
  fmt.groups = 1;
  fmt.region_shift = FINE_REGIONS - fmt.tile_bits;
  /* No tile belongs to two strips. */
  const int rows = (fmt.height + (1 << COARSE_REGIONS) - 1) >> COARSE_REGIONS;
  const int count = qw_min(rows, qw_min(MAX_STRIPS, qw_max(1, n / 65536)));
  Refine ctx = {.fmt = &fmt, .p = p, .high = high, .workers = workers, .count = count,
                .jobs = qw_workers(workers, count, 1),
                .up = qw_near_code(fmt.pitch, fmt.pitch),
                .most = qw_min(high ? REFINE_GROUPS : 8,
                               qw_min(region_count(&fmt), 1 + n / 4096))};
  Command *events = NULL;
  int ok = 0;
  if (!refine_memory(mem, &ctx, n)) goto done;
  fmt.regions = ctx.regions;
  for (int i = 0; i < count; i++) {
    ctx.strips[i].start = (i * rows / count << COARSE_REGIONS) * fmt.pitch;
    ctx.strips[i].end =
        qw_min(fmt.height, (i + 1) * rows / count << COARSE_REGIONS) * fmt.pitch;
    ctx.strips[i].mask = seen;
  }
  if (!find_copies(mem, &ctx, n)) goto done;
  choose_cache(&ctx, n, seen);
  if (!count_memory(mem, &ctx)) goto done;
  count_all(&ctx);
  price_groups(&ctx);
  for (int pass = 0; pass < 1 + high; pass++) {
    qw_parallel(ctx.jobs, &ctx, path_strip);
    if (!pass) size_regions(&ctx);
    group_tiles(&ctx, !pass);
    if (high) price_groups(&ctx);
  }
  if (high) qw_parallel(ctx.jobs, &ctx, path_strip);

  if (!out && !high) {
    /* The final grouping already counted every token. Only the extra
     * bits of copy lengths and distances are missing from its cost. */
    Strip all = {.hist = ctx.total};
    for (int k = 0; k < fmt.groups; k++) {
      const uint32_t *h = ctx.total + k * ctx.symbols;
      for (int i = 4; i < 24; i++) all.bits += (size_t)h[LENGTH + i] * payload(i);
      for (int i = 4; i < 40; i++) all.bits += (size_t)h[DIST + i] * payload(i);
    }
    ok = emit(mem, &fmt, p, &all, 1, 1, NULL, size);
    goto done;
  }
  events = command_memory(mem, &ctx);
  if (!events) goto done;
  qw_parallel(ctx.jobs, &ctx, write_tokens);
  fmt.limit = limit;
  ok = emit(mem, &fmt, p, ctx.strips, count, ctx.jobs, out, size);
done:
  qw_drop(mem, events);
  refine_free(mem, &ctx);
  return ok;
}

#endif
