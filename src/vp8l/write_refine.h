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
  KEY_BITS = 16,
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

/* A copy that starts at a pixel. A length of 0 means none. */
typedef struct {
  int32_t distance;
  uint16_t length, class; /* The prefix class of the distance code. */
} Copy;

/* How the cheapest path gets to a pixel: the last token ends here. */
typedef struct {
  uint32_t cost;   /* Of the path so far. This can wrap around in large images. */
  uint16_t length; /* Zero for one pixel. */
  uint16_t kind;   /* Of a copy: from the left, from above, or the one that was found. */
} Step;

/* Initial cost relative to the current position, beyond any candidate in the window. */
#define UNREACHED (UINT32_C(1) << 30)

typedef struct {
  uint32_t literal[4][256];
  uint32_t cache[2048], length[24], distance[40];
} Prices;

typedef struct {
  Layout *fmt;
  const uint32_t *p;
  int high, workers, count, jobs, symbols, first, most;
  Strip *strips;
  int32_t *before; /* The previous pixel with the same key. Only for find_copies(). */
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
                        int32_t *heads) {
  memset(heads, 0xff, sizeof(*heads) << KEY_BITS);
  for (int i = 0; i < n; i++) {
    before[i] = -1;
    if (i + 2 >= n) break;
    uint32_t key = run[i + 1] >= 2 ? run[i + 1] * 0x85ebca6bu : p[i + 1] * 197u + p[i + 2] * 17u;
    key = (key ^ p[i] * 0x9e3779b9u) * 0x27d4eb2fu >> (32 - KEY_BITS);
    before[i] = heads[key];
    heads[key] = i;
  }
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

/* Scan backward for vertical matches, then forward for dictionary matches.
 * The path search skips the same runs, so it needs no entries inside them. */
static void find_strip(void *opaque, size_t task) {
  const Refine *ctx = opaque;
  const uint32_t *p = ctx->p;
  const int width = ctx->fmt->pitch, depth = ctx->high ? 64 : 12;
  for (int s = (int)task; s < ctx->count; s += ctx->jobs) {
    const int start = ctx->strips[s].start, end = ctx->strips[s].end;
    for (int i = end - 1; i >= start; i--) {
      const int more = i + 1 < end;
      ctx->above[i] = 0;
      if (i >= width && p[i] == p[i - width])
        ctx->above[i] = (uint16_t)qw_min(LONGEST_COPY, 1 + (more ? ctx->above[i + 1] : 0));
    }
    for (int i = start; i < end; i++) {
      const int most = qw_min(end - i, LONGEST_COPY);
      const int plain = run_to_skip(ctx, i, most);
      if (plain) {
        memset(ctx->found + i, 0, (size_t)plain * sizeof(*ctx->found));
        i += plain - 1;
        continue;
      }
      int best = qw_max(SHORTEST_COPY - 1, qw_max(qw_min(ctx->run[i], most), ctx->above[i]));
      Copy copy = {0};
      /* Reuse the suffix of a long match to avoid another chain search. */
      if (i > start && ctx->found[i - 1].length > (ctx->high ? 64 : LONG_COPY)) {
        copy = ctx->found[i - 1];
        copy.length--;
        if (copy.length < LONGEST_COPY - 1) {
          ctx->found[i] = copy;
          continue;
        }
      }
      int left = best < SKIP_CHAIN_AT ? depth : 0;
      for (int q = ctx->before[i]; q >= 0 && left && best < most; q = ctx->before[q], left--) {
        if (i - q > MAX_COPY_DISTANCE) break;
        if (p[q + best] != p[i + best] || p[q] != p[i]) continue;
        const int length = repeat_length(p + i, p + q, most);
        if (length > best) best = length, copy = (Copy){i - q, (uint16_t)length, 0};
      }
      if (copy.length) copy.class = (uint16_t)prefix(qw_near_code(copy.distance, width));
      ctx->found[i] = copy;
    }
  }
}

static inline void reach(Step *to, uint32_t cost, int length, int kind) {
  if ((int32_t)(cost - to->cost) < 0) *to = (Step){cost, (uint16_t)length, (uint16_t)kind};
}

static inline int copy_distance(const Refine *ctx, int i, int kind) {
  return kind == 0 ? 1 : kind == 1 ? ctx->fmt->pitch : ctx->found[i].distance;
}

/* Each position is a possible token boundary. Try the longest match in
 * each prefix class because all lengths in the class cost the same.
 * For a continuation of the previous match, try only the full length. */
static void cheapest_path(const Refine *ctx, const Strip *st, Step *steps) {
  const Layout *fmt = ctx->fmt;
  const int width = fmt->pitch;
  const int bits = region_bits(fmt);
  const Prices *c = ctx->prices;
  const int left = prefix(qw_near_code(1, width)), up = prefix(qw_near_code(width, width));
  uint32_t base = 0;
  int last_distance = 0, ready = st->start; /* Steps up to there have a cost. */
  int y = st->start / width, x = st->start - y * width, after_plain = 0;
  for (int i = st->start; i < st->end; i++) {
    if (i > st->start) base = steps[i].cost;
    const int most = qw_min(st->end - i, LONGEST_COPY);
    while (ready < i + most) steps[++ready] = (Step){base + UNREACHED, 0, 0};
    if (x >= width) y += x / width, x %= width;
    const int plain = run_to_skip(ctx, i, most);
    if (fmt->groups > 1 && (after_plain || !x || !(x & ((1 << bits) - 1))))
      c = ctx->prices + region_of(fmt, x, y);
    after_plain = plain;
    if (plain) {
      const int kind = ctx->above[i] == plain;
      const uint32_t cost = c->distance[kind ? up : left] + c->length[prefix((unsigned)plain)];
      reach(steps + i + plain, base + cost, plain, kind);
      i += plain - 1;
      x += plain;
      last_distance = 0;
      continue;
    }
    x++;
    reach(steps + i + 1, base + pixel_price(c, ctx->p[i], ctx->hits[i]), 0, 0);
    const int lengths[3] = {qw_min(ctx->run[i], most), ctx->above[i], ctx->found[i].length};
    const int classes[3] = {left, up, ctx->found[i].class};
    for (int kind = 0; kind < 3; kind++) {
      const int full = lengths[kind];
      if (full < SHORTEST_COPY) continue;
      const uint32_t cost = base + c->distance[classes[kind]];
      const int most_class = prefix((unsigned)full);
      reach(steps + i + full, cost + c->length[most_class], full, kind);
      const int continues_match = i > st->start &&
                          (kind == 0   ? ctx->run[i - 1] > full
                           : kind == 1 ? ctx->above[i - 1] > full
                                       : ctx->found[i].distance == last_distance);
      if (continues_match) continue;
      for (int k = 2; k < most_class; k++) {
        const int length = k < 4 ? k + 1 : (2 + (k & 1) + 1) << ((k >> 1) - 1);
        reach(steps + i + length, cost + c->length[k], length, kind);
      }
    }
    last_distance = ctx->found[i].distance;
  }
}

/* Turn the path around, so that `length` belongs to the pixel where a token starts. Returns
 * what the path costs. */
static uint64_t reverse_path(const Strip *st, Step *steps) {
  Step next = steps[st->end];
  uint64_t cost = 0;
  for (int i = st->end; i > st->start;) {
    const int from = i - (next.length ? next.length : 1);
    const Step token = next;
    next = from > st->start ? steps[from] : (Step){0};
    cost += token.cost - next.cost;
    steps[from].length = token.length;
    steps[from].kind = token.kind;
    i = from;
  }
  return cost;
}

static void path_strip(void *opaque, size_t task) {
  const Refine *ctx = opaque;
  for (int s = (int)task; s < ctx->count; s += ctx->jobs) {
    Strip *st = ctx->strips + s;
    Step *steps = ctx->steps + s;
    if (!ctx->first) {
      cheapest_path(ctx, st, steps);
      st->cost = reverse_path(st, steps);
      continue;
    }
    /* No prices yet: take the longest copy, or a pixel. Short copies from far away would
     * make such distances look cheap. */
    for (int i = st->start; i < st->end;) {
      const int most = qw_min(st->end - i, LONGEST_COPY);
      int length = qw_min(ctx->run[i], most), kind = 0;
      if (ctx->above[i] > length) length = ctx->above[i], kind = 1;
      if (ctx->found[i].length > length + 1) length = ctx->found[i].length, kind = 2;
      if (length < SHORTEST_COPY || (kind == 2 && length < LONG_COPY)) length = 0;
      steps[i].length = (uint16_t)length;
      steps[i].kind = (uint16_t)kind;
      i += length ? length : 1;
    }
  }
}

/* Calls for every token of a strip: its pixel, length (0 for a pixel) and distance code. */
#define EACH_TOKEN(ctx, s, i, length, code)                                                   \
  for (int i = (ctx)->strips[s].start, length, code;                                          \
       i < (ctx)->strips[s].end &&                                                            \
       (length = (ctx)->steps[i + (s)].length,                                                \
        code = length ? (int)qw_near_code(copy_distance(ctx, i, (ctx)->steps[i + (s)].kind),  \
                                          (ctx)->fmt->pitch)                                  \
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

/* Move every tile to the group whose codes suit its tokens best. */
static void assign_tiles(void *opaque, size_t task) {
  const Refine *ctx = opaque;
  const Layout *fmt = ctx->fmt;
  const int width = fmt->pitch, bits = region_bits(fmt), columns = region_columns(fmt);
  const int groups = fmt->groups;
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
        a = ctx->rates + first * groups;
        b = ctx->rates + second * groups;
        for (int k = 0; k < groups; k++) total[k] += (uint32_t)a[k] + b[k];
      } else {
        const uint16_t *red = ctx->rates + (RED + (x & 255)) * groups;
        const uint16_t *blue = ctx->rates + (BLUE + ((x >> 16) & 255)) * groups;
        a = ctx->rates + (GREEN + ((x >> 8) & 255)) * groups;
        b = ctx->rates + (ALPHA + (x >> 24)) * groups;
        for (int k = 0; k < groups; k++) total[k] += (uint32_t)a[k] + b[k] + red[k] + blue[k];
      }
    }
    nearest_groups(totals, columns, groups, ctx->regions + row * columns);
  }
}

/* Bits of a group with its tables. */
static size_t group_size(const uint32_t *hist, int slots) {
  uint8_t bytes[4096];
  Code codes[CACHE + 2048];
  Sink s = {bytes, 0, 0, NULL};
  tables(&s, hist, slots, codes);
  return bit_position(&s, bytes) + bit_cost(hist, codes, CACHE + slots);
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

static void price_cache(void *opaque, size_t task) {
  CacheWork *work = opaque;
  const Refine *ctx = work->ctx;
  for (int k = (int)task; k < work->count; k += work->jobs) {
    const int bits = work->sizes[k];
    uint32_t cache[2048], hist[CACHE + 2048] = {0};
    clear_cache(cache, bits);
    for (int s = 0; s < ctx->count; s++) {
      const Strip *st = ctx->strips + s;
      int next = st->start;
      for (int i = st->start; i < st->end; i++) {
        const uint32_t x = ctx->p[i];
        const int length = i == next ? ctx->steps[i + s].length : 1;
        if (i == next) next += length ? length : 1;
        if (length && i > st->start && x == ctx->p[i - 1]) continue;
        const unsigned slot = bits ? cache_slot(x, bits) : 0;
        if (!length) count_token(hist, x, bits && cache[slot] == x ? (int)slot : -1);
        cache[slot] = x;
      }
    }
    work->cost[k] = alphabet_price(hist + GREEN, 256) + alphabet_price(hist + RED, 256) +
                    alphabet_price(hist + BLUE, 256) + alphabet_price(hist + ALPHA, 256);
    /* Pixels and cache hits share an alphabet. */
    uint32_t pixels = 0, slots = 0;
    for (int i = 0; i < 256; i++) pixels += hist[GREEN + i];
    for (int i = 0; i < 1 << bits; i++) slots += hist[CACHE + i];
    if (bits) {
      const uint32_t both[2] = {pixels, slots};
      work->cost[k] += alphabet_price(hist + CACHE, 1 << bits) + alphabet_price(both, 2);
    }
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
  ctx->found = qw_scratch(mem, (size_t)n * sizeof(*ctx->found));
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
  ctx->rates = qw_scratch(mem, (all + ctx->most) * sizeof(*ctx->rates));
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
  qw_drop(mem, ctx->steps);
  qw_drop(mem, ctx->hits);
  qw_drop(mem, ctx->found);
  qw_drop(mem, ctx->run);
  qw_drop(mem, ctx->strips);
}

/* Returns 0 if out of memory. */
static int find_copies(qw_workspace *mem, Refine *ctx, int n) {
  const uint32_t *p = ctx->p;
  ctx->run[0] = 0;
  for (int i = n - 1; i > 0; i--) {
    const int more = i + 1 < n ? ctx->run[i + 1] : 0;
    ctx->run[i] = p[i] == p[i - 1] ? (uint16_t)qw_min(more + 1, LONGEST_COPY) : 0;
  }
  ctx->before = qw_scratch(mem, ((size_t)n + (1 << KEY_BITS)) * sizeof(*ctx->before));
  if (!ctx->before) return 0;
  link_pixels(p, n, ctx->run, ctx->before, ctx->before + n);
  qw_parallel(ctx->jobs, ctx, find_strip);
  qw_drop(mem, ctx->before);
  ctx->hits = qw_scratch(mem, (size_t)n * sizeof(*ctx->hits));
  ctx->steps = qw_scratch(mem, (size_t)(n + ctx->count) * sizeof(*ctx->steps));
  if (!ctx->hits || !ctx->steps) return 0;
  ctx->first = 1;
  qw_parallel(ctx->jobs, ctx, path_strip);
  ctx->first = 0;
  return 1;
}

static void choose_cache(Refine *ctx, int n, uint32_t seen) {
  CacheWork work = {.ctx = ctx};
  for (int i = 0; i < 12; i++)
    if (ctx->high || i == 0 || i == 6 || i == 10) work.sizes[work.count++] = (uint8_t)i;
  if (!(seen & 0xffff00ffu)) work.count = 1;
  work.jobs = qw_workers(ctx->workers, work.count, 1);
  qw_parallel(work.jobs, &work, price_cache);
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
  const int groups = ctx->fmt->groups;
  for (int k = 0; k < groups; k++) {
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
    price_groups(&ctx);
  }
  if (high) qw_parallel(ctx.jobs, &ctx, path_strip);

  events = command_memory(mem, &ctx);
  if (!events) goto done;
  qw_parallel(ctx.jobs, &ctx, write_tokens);
  size_t body[MAX_STRIPS];
  for (int i = 0; i < count; i++) body[i] = ctx.strips[i].bits;
  ok = emit(mem, &fmt, p, ctx.strips, count, ctx.jobs, NULL, size);
  if (ok && *size < limit && out) {
    for (int i = 0; i < count; i++) ctx.strips[i].bits = body[i];
    ok = emit(mem, &fmt, p, ctx.strips, count, ctx.jobs, out, size);
  }
done:
  qw_drop(mem, events);
  refine_free(mem, &ctx);
  return ok;
}

#endif
