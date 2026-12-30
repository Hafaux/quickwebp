/* SPDX-License-Identifier: Apache-2.0 */
/* Serial parameters and parallel emission for a VP8L image. */
#ifndef QUICKWEBP_WRITE_STREAM_H
#define QUICKWEBP_WRITE_STREAM_H
#include "write_body.h"

static inline size_t map_capacity(int count) { return 4096 + (size_t)count * 8; }

#ifndef QUICKWEBP_NO_LOSSLESS
/* VP8L infers the table count from the largest group ID in the map.
 * A sampled cluster centre or the top palette band may be unoccupied. */
static void trim_groups(Layout *fmt) {
  if (fmt->groups <= 1) return;
  uint8x16_t maximum = vdupq_n_u8(0);
  int i = 0;
  for (; i + 16 <= fmt->blocks; i += 16)
    maximum = vmaxq_u8(maximum, vld1q_u8(fmt->regions + i));
  int id = vmaxvq_u8(maximum);
  for (; i < fmt->blocks; i++) id = qw_max(id, fmt->regions[i]);
  fmt->groups = id + 1;
}

static void constant_filter(Sink *s, int mode) {
  put(s, 1, 3); /* Prediction, largest available blocks. */
  put(s, 7, 3);
  put(s, 0, 1); /* No cache. */
  put(s, 1 | (mode > 1 ? 4 : 0), 3);
  put(s, mode, mode > 1 ? 8 : 1);
  put(s, 0x1111, 16); /* The other four alphabets only contain zero. */
}

/* Subimages have ordinary prefix tables, without transforms or entropy
 * maps of their own. A byte map supplies only the green channel. */

typedef struct {
  const uint8_t *bytes; /* One of these is NULL. */
  const uint32_t *colours;
  int width, count;
} Map;

/* A repeated full colour replaces up to four literals. For single
 * byte maps, require a longer match to pay for length and distance. */
WRITE_INLINE int map_match(const Map *map, int at, int back) {
  const int n = qw_min(map->count - at, 4096);
  if (at < back) return 0;
  if (map->colours) {
    const uint32_t *p = map->colours + at;
    if (n < 2 || memcmp(p, p - back, 8)) return 0;
    return repeat_length(p, p - back, n);
  }
  const uint8_t *p = map->bytes + at;
  if (n < 4 || memcmp(p, p - back, 4)) return 0;
  int i = 4;
  while (i + 8 <= n && !memcmp(p + i, p + i - back, 8)) i += 8;
  while (i < n && p[i] == p[i - back]) i++;
  return i;
}

/* A copy from the left or from above, if one is worth its codes. */
WRITE_INLINE int map_copy(const Map *map, int at, int *code) {
  const int left = map_match(map, at, 1), above = map_match(map, at, map->width);
  *code = above > left ? 1 : 2;
  return qw_max(left, above);
}

static void metadata(Sink *s, const Map *map) {
  uint32_t hist[CACHE] = {0};
  Code book[CACHE];
  /* Remember each copy while counting the symbols. Larger maps have
   * 4096 bytes for tables plus eight per pixel (see emit). A literal
   * takes at most 60 bits and a copy at most 40. Keeping two bytes per
   * event at the back lets the bit writer consume them from the front
   * without overwriting an unread event. Small maps include palettes. */
  uint8_t small[256 * 2];
  uint8_t *tokens = map->count <= 256 ? small : s->dst + map_capacity(map->count) - 2 * map->count;
  int events = 0;
  for (int i = 0, code; i < map->count;) {
    const int run = map_copy(map, i, &code);
    uint16_t token = (uint16_t)((run << 2) | code);
    memcpy(tokens + 2 * events++, &token, 2);
    if (run) {
      hist[LENGTH + prefix(run)]++;
      hist[DIST + prefix(code)]++;
    } else if (map->bytes) {
      hist[GREEN + map->bytes[i]]++;
    } else {
      count_pixel(hist, map->colours[i], 1, 1);
    }
    i += run ? run : 1;
  }
  put(s, 0, 1);
  tables(s, hist, 0, book);
  for (int i = 0, k = 0; i < map->count; ++k) {
    uint16_t token;
    memcpy(&token, tokens + 2 * k, 2);
    int run = token >> 2, code = token & 3;
    if (run) {
      number(s, book + LENGTH, run);
      number(s, book + DIST, code);
    } else if (map->bytes) {
      send(s, book[GREEN + map->bytes[i]]);
    } else {
      const uint32_t x = map->colours[i];
      send(s, book[GREEN + ((x >> 8) & 255)]);
      send(s, book[RED + (x & 255)]);
      send(s, book[BLUE + ((x >> 16) & 255)]);
      send(s, book[ALPHA + (x >> 24)]);
    }
    i += run ? run : 1;
  }
}

/* Maps and entropy tables can be coded concurrently. Each map is
 * initially staged at the back of the header's workspace. Copy forward
 * when assembling the stream, leaving at least 4096 bytes of separation. */
typedef struct {
  uint8_t *start;
  Sink tail;
  Map map;
} ImageMap;

static inline Map mode_map(const Layout *fmt) {
  return (Map){.bytes = fmt->modes, .width = fmt->columns, .count = fmt->blocks};
}

static inline Map colour_map(const Layout *fmt) {
  return (Map){.colours = fmt->coefficients, .width = fmt->columns, .count = fmt->blocks};
}

static inline Map region_map(const Layout *fmt) {
  return (Map){.bytes = fmt->regions, .width = region_columns(fmt), .count = region_count(fmt)};
}

static void append(Sink *s, const uint8_t *start, Sink tail) {
  for (const uint8_t *p = start; p < tail.dst; p += 4) put(s, read_pixel(p), 32);
  put(s, tail.bits, tail.used);
}

static void parameters(Sink *s, const Layout *fmt, const ImageMap *maps) {
  if (fmt->entries) {
    uint32_t delta[256];
    delta[0] = fmt->palette[0];
    for (int i = 1; i < fmt->entries; i++)
      delta[i] = minus_pixel(fmt->palette[i], fmt->palette[i - 1]);
    put(s, 7, 3);
    put(s, fmt->entries - 1, 8);
    metadata(s, &(Map){.colours = delta, .width = fmt->entries, .count = fmt->entries});
  }
  if (fmt->green == 1) put(s, 5, 3);
  if (fmt->modes) {
    put(s, 1, 3);
    put(s, fmt->tile_bits - 2, 3);
    if (maps) {
      append(s, maps->start, maps->tail);
      maps++;
    } else {
      const Map map = mode_map(fmt);
      metadata(s, &map);
    }
  } else if (fmt->predictor >= 0) {
    constant_filter(s, fmt->predictor);
  }
  if (fmt->green == 2) put(s, 5, 3);
  if (fmt->cross) {
    uint32_t colour = 0xff000000u | (uint8_t)fmt->cross;
    put(s, 3, 3);
    put(s, 7, 3);
    metadata(s, &(Map){.colours = &colour, .width = 1, .count = 1});
  }
  if (fmt->coefficients) {
    put(s, 3, 3);
    put(s, fmt->tile_bits - 2, 3);
    if (maps) {
      append(s, maps->start, maps->tail);
      maps++;
    } else {
      const Map map = colour_map(fmt);
      metadata(s, &map);
    }
  }
  put(s, 0, 1);
  put(s, fmt->cache_bits != 0, 1);
  if (fmt->cache_bits) put(s, fmt->cache_bits, 4);
  put(s, fmt->groups > 1, 1);
  if (fmt->groups > 1) {
    put(s, region_bits(fmt) - 2, 3);
    if (maps) {
      append(s, maps->start, maps->tail);
      maps++;
    } else {
      const Map map = region_map(fmt);
      metadata(s, &map);
    }
  }
}

/* In Fast, opaque tiles often extend for entire scanlines. Treat a
 * contiguous run of the same table as one span for both passes. */
static inline int span_end(const Layout *fmt, const uint8_t *regions, int *x, int block) {
  if (!fmt->modes) {
    int b = *x >> region_bits(fmt);
    while (*x + block < fmt->pitch && regions[b] == regions[b + 1]) {
      *x += block;
      b++;
    }
  }
  return qw_min(*x + block, fmt->pitch);
}

WRITE_INLINE void regional_body(const Layout *fmt, Strip *st, const uint32_t *p,
                                const Code *books, int size_one, int rgb, int alpha,
                                int packed) {
  int width = fmt->pitch, block = 1 << region_bits(fmt);
  int pos = st->start;
  Command *c = st->begin;
  Sink s = st->tail;
  for (int y = pos / width; y * width < st->end; y++) {
    const uint8_t *regions = fmt->regions + (y >> region_bits(fmt)) * region_columns(fmt);
    for (int x = 0; x < width; x += block) {
      if (pos >= y * width + x + block) continue;
      const Code *table = books + regions[x >> region_bits(fmt)] * size_one;
      int end = y * width + span_end(fmt, regions, &x, block);
      if (pos >= end) continue;
      int opaque = alpha && !fmt->modes && !fmt->refined && table == books;
      while (c < st->cursor && c->at < end) {
        if (opaque)
          literals(&s, p + pos, c->at - pos, table, 1, 0, 0, NULL);
        else
          literals(&s, p + pos, c->at - pos, table, rgb, alpha, packed,
                   packed && alpha ? fmt->alpha_symbols + pos : NULL);
        pos = send_command(&s, c++, table);
      }
      if (pos < end) {
        if (opaque)
          literals(&s, p + pos, end - pos, table, 1, 0, 0, NULL);
        else
          literals(&s, p + pos, end - pos, table, rgb, alpha, packed,
                   packed && alpha ? fmt->alpha_symbols + pos : NULL);
        pos = end;
      }
    }
  }
  st->tail = s;
}

static inline void write32(uint8_t *dst, uint32_t x) {
  memcpy(dst, &x, 4);
}

static void riff(uint8_t *out, size_t size, size_t content, int w, int h, int alpha) {
  memcpy(out, "RIFF", 4);
  write32(out + 4, (uint32_t)(size - 8));
  memcpy(out + 8, "WEBPVP8L", 8);
  write32(out + 16, (uint32_t)content);
  out[20] = 0x2f;
  write32(out + 21, (w - 1) | ((h - 1) << 14) | (alpha << 28));
}

#endif

/* Only the last partial word of each strip can straddle the beginning of
 * another. Finish in reverse order, so its final bits can be ORed into the
 * first byte of the next word. */
static void finish(Sink tail) {
  int bytes = tail.used >> 3;
  memcpy(tail.dst, &tail.bits, (size_t)bytes);
  if (tail.used & 7) tail.dst[bytes] |= (uint8_t)(tail.bits >> (8 * bytes));
}

typedef struct {
  uint8_t bytes[4096];
  Sink tail;
  size_t cost[MAX_STRIPS];
} Description;

#ifndef QUICKWEBP_NO_LOSSLESS
typedef struct {
  const Layout *fmt;
  int tasks;
  Description *desc;
  int n;
  uint32_t *global;
  int count;
  const Strip *strips;
  Code *table;
  int map_count;
  ImageMap *maps;
} TableWork;

static void build_group(void *opaque, size_t task) {
  const TableWork *ctx = opaque;
  for (int job = (int)task; job < ctx->map_count + ctx->fmt->groups; job += ctx->tasks) {
    if (job < ctx->map_count) {
      ImageMap *m = ctx->maps + job;
      m->tail = (Sink){m->start, 0, 0, NULL};
      metadata(&m->tail, &m->map);
      continue;
    }
    int group = job - ctx->map_count;
    Description *d = ctx->desc + group;
    int base = group * ctx->n;
    uint32_t *hist = ctx->global + base;
    memset(hist, 0, (size_t)ctx->n * sizeof(*hist));
    for (int i = 0; i < ctx->count; i++) {
      const uint32_t *h = ctx->strips[i].hist + base;
      for (int j = 0; j < ctx->n; j++) hist[j] += h[j];
    }
    d->tail = (Sink){d->bytes, 0, 0, NULL};
    tables(&d->tail, hist, slots(ctx->fmt), ctx->table + base);
    for (int i = 0; i < ctx->count; i++)
      d->cost[i] = bit_cost(ctx->strips[i].hist + base, ctx->table + base, ctx->n);
  }
}

static void parallel_tables(const Layout *fmt, Strip *strips, int count, int jobs, Sink *head,
                            Description *desc, uint32_t *global, Code *table) {
  int n = CACHE + slots(fmt);
  ImageMap maps[3] = {0};
  int m = 0;
  if (fmt->modes) maps[m++] = (ImageMap){.map = mode_map(fmt)};
  if (fmt->coefficients) maps[m++] = (ImageMap){.map = colour_map(fmt)};
  if (fmt->groups > 1) maps[m++] = (ImageMap){.map = region_map(fmt)};
  size_t capacity = map_capacity(qw_max(fmt->blocks, region_count(fmt)));
  for (int i = 0; i < m; i++)
    maps[i].start = head->dst + (size_t)(fmt->groups + 2) * 4096 + (size_t)fmt->entries * 8 +
                    i * capacity;
  int tasks = qw_min(fmt->groups + m, jobs);
  TableWork work = {.fmt = fmt,
                    .tasks = tasks,
                    .desc = desc,
                    .n = n,
                    .global = global,
                    .count = count,
                    .strips = strips,
                    .table = table,
                    .map_count = m,
                    .maps = maps};
  qw_parallel(tasks, &work, build_group);
  parameters(head, fmt, maps);
  for (int j = 0; j < fmt->groups; j++) {
    Description *d = desc + j;
    append(head, d->bytes, d->tail);
    for (int i = 0; i < count; i++) strips[i].bits += d->cost[i];
  }
}

#endif

typedef struct {
  int count;
  int jobs;
  Strip *strips;
  uint8_t *data;
  size_t bits;
  const Layout *fmt;
  const uint32_t *p;
  const Code *book;
  int size_one;
  int rgb;
  int alpha;
} OutputWork;

static void write_strips(void *opaque, size_t task) {
  const OutputWork *ctx = opaque;
  for (int i = (int)task; i < ctx->count; i += ctx->jobs) {
    Strip *st = ctx->strips + i;
    st->tail = (Sink){
        ctx->data + (st->bits >> 3), 0, st->bits & 7,
        ctx->data + ((i + 1 == ctx->count ? ctx->bits : ctx->strips[i + 1].bits) >> 3)};
#ifndef QUICKWEBP_NO_LOSSY
    if (ctx->fmt->mask) {
      mask_body(st, ctx->fmt->mask, ctx->book);
      continue;
    }
#endif
#ifndef QUICKWEBP_NO_LOSSLESS
    if (ctx->fmt->packed) {
      if (ctx->alpha)
        regional_body(ctx->fmt, st, ctx->p, ctx->book, ctx->size_one, 1, 1, 1);
      else
        regional_body(ctx->fmt, st, ctx->p, ctx->book, ctx->size_one, 1, 0, 1);
    } else if (ctx->fmt->groups > 1) {
      if (ctx->alpha)
        regional_body(ctx->fmt, st, ctx->p, ctx->book, ctx->size_one, 1, 1, 0);
      else if (ctx->rgb)
        regional_body(ctx->fmt, st, ctx->p, ctx->book, ctx->size_one, 1, 0, 0);
      else
        regional_body(ctx->fmt, st, ctx->p, ctx->book, ctx->size_one, 0, 0, 0);
    } else if (ctx->alpha)
      body(st, ctx->p, ctx->book, 1, 1);
    else if (ctx->rgb)
      body(st, ctx->p, ctx->book, 1, 0);
    else
#endif
      body(st, ctx->p, ctx->book, 0, 0);
  }
}

static int stream(qw_workspace *mem, const Layout *fmt, const uint32_t *p, Strip *strips,
                  int count, int jobs, uint8_t *header, uint32_t *global, Code *table,
                  Description *desc, uint8_t **out, size_t *out_size) {
  const int w = fmt->width, h = fmt->height, mask = fmt->mask != NULL;
  int size_one = CACHE + slots(fmt);
  int size_all = size_one * fmt->groups;
  uint32_t seen = 0;
  for (int j = 0; j < count; j++) seen |= strips[j].mask;
  Sink head = {header, 0, 0, NULL};
#ifndef QUICKWEBP_NO_LOSSY
  if (mask && fmt->pitch != w) {
    /* RFC 9649, section 3.5.4. The two green deltas are 0 and 255. */
    put(&head, 7, 3);
    put(&head, 1, 8);
    put(&head, 0, 1);      /* No colour cache in this subimage. */
    put(&head, 3, 3);      /* Simple code with two green symbols. */
    put(&head, 0, 1);
    put(&head, 255, 8);
    put(&head, 0x1111, 16); /* The other alphabets contain only zero. */
    put(&head, 2, 2);      /* Palette entries in index order. */
  }
#endif
#ifdef QUICKWEBP_NO_LOSSLESS
  (void)desc;
  put(&head, 0, 3);
#else
  if (!desc) parameters(&head, fmt, NULL);
  if (desc) {
    parallel_tables(fmt, strips, count, jobs, &head, desc, global, table);
  } else
#endif
  {
    memset(global, 0, (size_t)size_all * sizeof(*global));
    for (int j = 0; j < count; j++)
      for (int i = 0; i < size_all; i++) global[i] += strips[j].hist[i];
    for (int group = 0; group < fmt->groups; group++) {
      int pos = group * size_one;
      tables(&head, global + pos, slots(fmt), table + pos);
    }
    for (int i = 0; i < count; i++)
      strips[i].bits += bit_cost(strips[i].hist, table, size_all);
  }
  size_t bits = bit_position(&head, header);
  for (int i = 0; i < count; i++) {
    size_t body_bits = strips[i].bits;
    strips[i].bits = bits;
    bits += body_bits;
  }
  size_t content = 5 + (bits + 7) / 8;
  size_t size = mask ? content - 4 : 20 + content + (content & 1);
  if (mask && size >= 1 + (size_t)w * h) return 0;
  /* The exact size is now known. Keep the tables and offsets for a winning
   * trial, without reserving any output for a losing one. */
  if (!out || size < fmt->enough || (fmt->limit && size >= fmt->limit)) {
    *out_size = size;
    return 1;
  }
  uint8_t *file = mask ? malloc(size) : qw_output(mem, size);
  if (!file) return 0;
  if (mask) {
    file[0] = 1;
  } else {
#ifndef QUICKWEBP_NO_LOSSLESS
    riff(file, size, content, w, h,
         fmt->entries || (fmt->predictor < 0 && !fmt->modes) ? fmt->transparency
                                                             : !!(seen >> 24));
    if (content & 1) file[size - 1] = 0;
#endif
  }
  uint8_t *data = file + (mask ? 1 : 25);
  if (bits & 7) data[bits >> 3] = 0;
  memcpy(data, header, (size_t)(head.dst - header));
  head.dst = data + (head.dst - header);
  const Code *book = table;
  int rgb = !!(seen & 0x00ff00ffu), alpha = !!(seen >> 24);
  OutputWork work = {.count = count,
                     .jobs = jobs,
                     .strips = strips,
                     .data = data,
                     .bits = bits,
                     .fmt = fmt,
                     .p = p,
                     .book = book,
                     .size_one = size_one,
                     .rgb = rgb,
                     .alpha = alpha};
  qw_parallel(jobs, &work, write_strips);
  for (int i = count - 1; i >= 0; i--) finish(strips[i].tail);
  finish(head);
  *out = file;
  *out_size = size;
  return 1;
}

static int emit(qw_workspace *mem, const Layout *fmt, const uint32_t *p, Strip *strips, int count,
                int jobs, uint8_t **out, size_t *out_size) {
  int maps = !!fmt->modes + !!fmt->coefficients + (fmt->groups > 1);
  if (!maps && !fmt->entries && !fmt->cache_bits) {
    uint8_t head[4096];
    uint32_t hist[CACHE];
    Code book[CACHE];
    return stream(mem, fmt, p, strips, count, jobs, head, hist, book, NULL, out, out_size);
  }
  /* Each symbol takes at most seven bits in a table description. A
   * repetition costs at most fourteen bits for three or more symbols.
   * Each map pixel takes at most 4 * 15 literal bits. */
  int words = (CACHE + slots(fmt)) * fmt->groups;
  size_t head_size = (size_t)(fmt->groups + 2) * 4096 +
                     map_capacity(qw_max(fmt->blocks, region_count(fmt))) * maps +
                     (size_t)fmt->entries * 8;
  size_t extra =
      jobs > 1 && (fmt->groups > 1 || maps) ? (size_t)fmt->groups * sizeof(Description) : 0;
  uint32_t *work = qw_scratch(mem, head_size + (size_t)words * 8 + extra);
  if (!work) return 0;
  uint8_t *head = (uint8_t *)(work + 2 * words);
  Description *desc = extra ? (Description *)(head + head_size) : NULL;
  int ok =
      stream(mem, fmt, p, strips, count, jobs, head, work, work + words, desc, out, out_size);
  qw_drop(mem, work);
  return ok;
}

#endif
