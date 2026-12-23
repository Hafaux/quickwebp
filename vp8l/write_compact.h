/* SPDX-License-Identifier: Apache-2.0 */
/* Search presets. Both paths use the same VP8L syntax and output pass. */
#ifndef QUICKWEBP_WRITE_COMPACT_H
#define QUICKWEBP_WRITE_COMPACT_H

/* Use rows as symbols for the KMP prefix function. Subtract the longest
 * matching proper prefix and suffix length from the row count to get
 * the shortest period, allowing a partial last repetition. This period
 * can only grow, so stop as soon as it exceeds the copy window. */
static int repeated_rows(const uint8_t *rgba, int width, int height, size_t stride,
                         int pitch) {
  /* Require two full periods and at least two entropy pixels to copy
   * even when a byte holds eight palette indices. */
  int limit = qw_min(height / 2, MAX_COPY_DISTANCE / pitch);
  if (!limit || width * height < 32) return height;
  /* Most images have no candidate even at these three pixels. A failure
   * here avoids scanning long blank rows around the edges of artwork. */
  const uint8_t *mid = rgba + (height / 2) * stride + 4 * (width / 2);
  const uint8_t *last = rgba + (height - 1) * stride + 4 * (width - 1);
  const uint8_t *top = rgba + (height / 4) * stride + 4 * (width / 4);
  uint32_t a = read_pixel(mid), b = read_pixel(last), c = read_pixel(top);
  int k = 1;
  for (; k <= limit; k++) {
    size_t off = k * stride;
    if (a == read_pixel(mid - off) && b == read_pixel(last - off) &&
        c == read_pixel(top + off))
      break;
  }
  if (k > limit) return height;

  uint16_t prefix[WLL_MAX_DIMENSION];
  prefix[0] = 0;
  int matched = 0;
  size_t row = (size_t)width * 4, centre = (width / 2) * 4;
  for (int y = 1; y < height; y++) {
    const uint8_t *next = rgba + y * stride;
    uint32_t sample = read_pixel(next + centre);
    for (;;) {
      const uint8_t *candidate = rgba + matched * stride;
      if (sample == read_pixel(candidate + centre) && !memcmp(next, candidate, row)) {
        matched++;
        break;
      }
      if (!matched) break;
      matched = prefix[matched - 1];
    }
    if (y + 1 - matched > limit) return height;
    prefix[y] = (uint16_t)matched;
  }
  return height - matched;
}

/* Copy distances are measured in entropy-image pixels. A partial final
 * period and copies that overlap their own source are both legal. */
static void repeat_tail(Strip *last, int width, int height, int period) {
  unsigned distance = near_code(period, width);
  int left = width * height - last->end;
  while (left) {
    /* Keep length 1 reserved for colour cache events. */
    int count = left == 4097 ? 4095 : qw_min(4096, left);
    copy_pixels(last, last->hist, last->end, count, distance);
    last->end += count;
    left -= count;
  }
}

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

typedef struct {
  int count;
  int jobs;
  Strip *strips;
  int seed_rows;
  uint32_t *hist;
  Command *events;
  const Palette *pal;
  const uint8_t *rgba;
  size_t stride;
  uint32_t *p;
  int *dict;
  int bits;
  const Layout *fmt;
  uint8_t *map;
  int bands;
#ifdef QUICKWEBP_X86_DISPATCH
  WritePixels *filter;
#endif
} FixedWork;

/* The palette is sorted by brightness. An average of sampled indices
 * groups blocks that draw from similar parts of the palette. */
static void index_regions(const FixedWork *ctx, int first, int last) {
  const Layout *fmt = ctx->fmt;
  int block = 1 << fmt->tile_bits;
  for (int y = first; y < last; y += block) {
    for (int x = 0; x < fmt->pitch; x += block) {
      int sum = 0, count = 0;
      for (int j = y; j < qw_min(y + block, last); j += 2) {
        for (int i = x; i < qw_min(x + block, fmt->pitch); i += 2) {
          sum += ctx->p[j * fmt->pitch + i] >> 8;
          count++;
        }
      }
      int tile = (y >> fmt->tile_bits) * fmt->columns + (x >> fmt->tile_bits);
      ctx->map[tile] = (uint8_t)((sum * fmt->groups) / (count * fmt->entries));
    }
  }
}

static void fixed_strips(void *opaque, size_t task) {
  const FixedWork *ctx = opaque;
  const Layout *fmt = ctx->fmt;
#ifdef QUICKWEBP_X86_DISPATCH
  WritePixels *filter_pixels = ctx->filter;
#endif
  for (int i = (int)task; i < ctx->count; i += ctx->jobs) {
    Strip *st = ctx->strips + i;
    int block = 1 << fmt->tile_bits;
    int first = i * ctx->bands / ctx->count * block;
    int last = qw_min(ctx->seed_rows, (i + 1) * ctx->bands / ctx->count * block);
    st->start = first * fmt->pitch;
    st->end = last * fmt->pitch;
    st->hist = ctx->hist + i * CACHE * fmt->groups;
    st->begin = st->cursor = ctx->events + st->start / 3;
    if (ctx->pal)
      pack(ctx->pal, ctx->rgba, fmt->width, ctx->stride, first, last, ctx->p + st->start);
    else
      st->mask = filter_pixels(ctx->rgba, fmt->width, ctx->stride, first, last, ctx->p, 1);
    if (ctx->pal && ctx->pal->dense) {
      predict_indices(ctx->pal, ctx->rgba, ctx->stride, ctx->p, fmt->width, first, last);
      tokenize(st, ctx->p, 0, 0);
    } else {
      if (ctx->map) index_regions(ctx, first, last);
      sparse(st, ctx->p, fmt->pitch, st->start, ctx->dict + (task << ctx->bits), ctx->bits,
             ctx->pal != NULL, ctx->map ? fmt : NULL);
      if (ctx->pal)
        for (int j = 0; j < fmt->groups; j++) st->hist[CACHE * j + ALPHA + 255] = 1;
    }
  }
}

/* A fixed transform suffices for indexed images and repeating textures.
 * For a period, materialize just its first copy and the seam pixel. */
static int fixed_image(wll_mem *mem, int workers, const uint8_t *rgba, int width, int height,
                       int seed_rows, size_t stride, const Palette *pal, uint8_t **out,
                       size_t *size) {
  int pitch = pal ? (width * pal->bits + 7) >> 3 : width;
  int dense = pal && pal->dense;
  Layout fmt = {.width = width, .height = height, .pitch = pitch, .groups = 1};
  if (pal) {
    fmt.predictor = dense ? 11 : -1;
    fmt.entries = pal->size;
    fmt.palette = pal->colours;
    for (int i = 0; i < pal->size; i++)
      fmt.transparency |= (pal->colours[i] >> 24) != 255;
  } else {
    fmt.predictor = 1;
    fmt.green = 2;
  }
  int pixels = pitch * seed_rows;
  int bands = seed_rows;
  uint8_t *map = NULL;
  if (seed_rows == height && !dense && fmt.entries > 64 && pixels >= 131072) {
    fmt.tile_bits = 3;
    bands = (seed_rows + 7) >> 3;
    fmt.columns = (pitch + 7) >> 3;
    fmt.blocks = bands * fmt.columns;
    fmt.groups = 16;
    map = wll_mem_alloc(mem, fmt.blocks);
    if (!map) return 0;
    fmt.regions = map;
  }
  int count =
      qw_min(bands, qw_min(MAX_STRIPS, qw_max(1, pixels / (dense ? 50000 : 32000))));
  int jobs = qw_workers(workers, count, 1);
  int bits = pixels < 8192 ? 10 : 14;
  Strip *strips = wll_mem_calloc(mem, count, sizeof(Strip));
  uint32_t *hist = wll_mem_calloc(mem, (size_t)count * CACHE * fmt.groups, sizeof(*hist));
  int *dict = dense ? NULL : wll_mem_alloc(mem, ((size_t)jobs * sizeof(*dict)) << bits);
  uint32_t *p = wll_mem_alloc(mem, (size_t)(pixels + !pal) * sizeof(*p));
  int tail = ((height - seed_rows) * pitch + 4095) / 4096;
  Command *events = wll_mem_alloc(mem, (size_t)(pixels / 3 + count + tail) * sizeof(*events));
  int ok = 0;
  if (!strips || !hist || !p || !events || (!dense && !dict)) goto done;
  FixedWork work = {.count = count,
                    .jobs = jobs,
                    .strips = strips,
                    .seed_rows = seed_rows,
                    .hist = hist,
                    .events = events,
                    .pal = pal,
                    .rgba = rgba,
                    .stride = stride,
                    .p = p,
                    .dict = dict,
                    .bits = bits,
                    .fmt = &fmt,
                    .map = map,
                    .bands = bands};
#ifdef QUICKWEBP_X86_DISPATCH
  if (!pal) work.filter = pixel_kernel();
#endif
  qw_parallel(jobs, &work, fixed_strips);
  if (tail) {
    Strip *last = strips + count - 1;
    if (!pal) {
      /* Mode 1 predicts a row's first pixel from above. At the first
       * repetition that neighbour replaces the top-left black sentinel.
       * Every later residual can be copied at the original distance. */
      uint32_t above = read_pixel(rgba + (seed_rows - 1) * stride);
      p[pixels] = decorrelate(minus_pixel(read_pixel(rgba), above));
      last->mask |= p[pixels];
      count_pixel(last->hist, p[pixels], 1, 1);
      last->end++;
    }
    repeat_tail(last, pitch, height, pixels);
  }
  trim_groups(&fmt);
  ok = emit(mem, &fmt, p, strips, count, jobs, out, size);
done:
  wll_mem_free(mem, map);
  wll_mem_free(mem, dict);
  wll_mem_free(mem, events);
  wll_mem_free(mem, p);
  wll_mem_free(mem, hist);
  wll_mem_free(mem, strips);
  return ok;
}

WRITE_INLINE void regional_counts(const Layout *fmt, Strip *st, const uint32_t *p, int rgb,
                                  int alpha, int fast) {
  /* Fast has two groups, selected solely by alpha activity. In dense
   * spans, alternate histograms keep consecutive identical residuals
   * from waiting on the same counter. */
  uint32_t alternate[2][CACHE];
  if (fast) memset(alternate, 0, sizeof(alternate));
  int w = fmt->pitch, block = 1 << fmt->tile_bits;
  int pos = st->start;
  int size_one = CACHE + slots(fmt);
  for (int y = pos / w; y * w < st->end; y++) {
    const uint8_t *region = fmt->regions + (y >> fmt->tile_bits) * fmt->columns;
    for (int x = 0; x < w; x += block) {
      if (pos >= y * w + x + block) continue;
      uint32_t *h = st->hist + region[x >> fmt->tile_bits] * size_one;
      int end = y * w + span_end(fmt, region, &x, block);
      if (pos >= end) continue;
      int active = alpha && (fmt->modes || h != st->hist);
      uint32_t *other = fast ? alternate[active] : h;
      while (pos + 8 <= end && p[pos] != p[pos + 1]) {
        WRITE_FOUR
        for (int j = 0; j < 8; j++) count_pixel(j & 1 ? other : h, p[pos + j], rgb, active);
        pos += 8;
      }
      while (pos < end) {
        if (pos > st->start && pos + 2 < st->end && same_four(p + pos - 1)) {
          int n = long_run(p + pos, qw_min(st->end - pos, 4096));
          copy_pixels(st, h, pos, n, 2);
          pos += n;
        } else {
          count_pixel(h, p[pos++], rgb, active);
        }
      }
    }
  }
  if (fast)
    for (int group = 0; group < 2; group++)
      for (int i = 0; i < CACHE; i++) st->hist[group * CACHE + i] += alternate[group][i];
}

/* Three symbol indices fit into the 32-bit residual buffer. Keep the
 * optional alpha symbol in a separate plane. On a cache hit every symbol
 * except the cache index points to a zero-length entry. This keeps the
 * emission loop branch-free irrespective of the cache hit rate. */
static inline void packed_one(uint32_t *p, uint32_t *h, uint64_t *cache, int bits,
                              uint16_t *alpha_symbols) {
  uint32_t x = *p;
  unsigned index = cache_slot(x, bits);
  int hit = cache[index] == x;
  cache[index] = x;
  unsigned g = hit ? CACHE + index : GREEN + ((x >> 8) & 255);
  unsigned r = hit ? 256 : x & 255;
  unsigned b = hit ? 256 : (x >> 16) & 255;
  if (alpha_symbols) {
    unsigned code = hit ? RED + 256 : ALPHA + (x >> 24);
    *alpha_symbols = (uint16_t)code;
    h[code]++;
  }
  h[g]++;
  h[RED + r]++;
  h[BLUE + b]++;
  *p = g | (r << 12) | (b << 21);
}

WRITE_INLINE void packed_counts(const Layout *fmt, Strip *st, uint32_t *p, int alpha) {
  uint64_t cache[2048];
  /* The high word marks entries absent from the current strip. All
   * 32-bit pixel values, including 0xffffffff, are valid residuals. */
  memset(cache, 255, sizeof(cache));
  int w = fmt->pitch, block = 1 << fmt->tile_bits;
  int pos = st->start;
  int size_one = CACHE + slots(fmt);
  for (int y = pos / w; y * w < st->end; y++) {
    const uint8_t *region = fmt->regions + (y >> fmt->tile_bits) * fmt->columns;
    for (int x = 0; x < w; x += block) {
      int end = y * w + qw_min(x + block, w);
      if (pos >= end) continue;
      uint32_t *h = st->hist + region[x >> fmt->tile_bits] * size_one;
      if (end - pos == 8 && p[pos] != p[pos + 1]) {
        WRITE_UNROLL
        for (int j = 0; j < 8; j++)
          packed_one(p + pos + j, h, cache, fmt->cache_bits,
                     alpha ? fmt->alpha_symbols + pos + j : NULL);
        pos = end;
        continue;
      }
      while (pos < end) {
        if (pos + 3 < st->end && same_four(p + pos) && pos + 1 < end) {
          int n = repeat_length(p + pos + 1, p + pos, qw_min(st->end - pos - 1, 4096));
          packed_one(p + pos, h, cache, fmt->cache_bits,
                     alpha ? fmt->alpha_symbols + pos : NULL);
          pos++;
          copy_pixels(st, h, pos, n, 2);
          pos += n;
        } else {
          packed_one(p + pos, h, cache, fmt->cache_bits,
                     alpha ? fmt->alpha_symbols + pos : NULL);
          pos++;
        }
      }
    }
  }
}

typedef struct {
  int count;
  int jobs;
  Strip *strips;
  int rows;
  int cols;
  int block;
  int w;
  int h;
  const uint8_t *rgba;
  size_t stride;
  int high;
  int green;
  int cross;
  int step;
  int local;
  Feature *features;
  uint8_t *modes;
  uint32_t *p;
  uint32_t *coeff;
} FilterWork;

static void filter_strips(void *opaque, size_t task) {
  const FilterWork *ctx = opaque;
  for (int i = (int)task; i < ctx->count; i += ctx->jobs) {
    int first = i * ctx->rows / ctx->count, last = (i + 1) * ctx->rows / ctx->count;
    Strip *st = ctx->strips + i;
    st->start = first * ctx->block * ctx->w;
    st->end = qw_min(ctx->h, last * ctx->block) * ctx->w;
    uint32_t seen = 0;
    for (int by = first; by < last; by++) {
      int y = by * ctx->block, y1 = qw_min(y + ctx->block, ctx->h);
      for (int bx = 0; bx < ctx->cols; bx++) {
        int x = bx * ctx->block, x1 = qw_min(x + ctx->block, ctx->w);
        int k = by * ctx->cols + bx;
        if (x && y && x + 8 == x1 && x1 < ctx->w && y + 8 == y1) {
          const uint8_t *src = ctx->rgba + y * ctx->stride + 4 * x;
          int row = 0;
          while (row < 8 &&
                 !memcmp(src + row * ctx->stride, src + row * ctx->stride - ctx->stride, 32))
            row++;
          if (row == 8) {
            for (int j = 0; j < 8; j++) memset(ctx->p + (y + j) * ctx->w + x, 0, 32);
            ctx->modes[k] = 2;
            ctx->features[k] = (Feature){0};
            continue;
          }
          int mode = ctx->high
                         ? interior_mode(src, ctx->stride, ctx->green, ctx->features + k, 1)
                         : interior_mode(src, ctx->stride, ctx->green, ctx->features + k, 0);
          ctx->modes[k] = (uint8_t)mode;
          seen |= interior(src, ctx->stride, ctx->p + y * ctx->w + x, ctx->w, mode,
                           ctx->green, ctx->cross);
        } else {
          int mode = pick_mode(ctx->rgba, ctx->stride, x, x1, y, y1, ctx->step, ctx->green);
          ctx->modes[k] = (uint8_t)mode;
          seen |= filter_tile(ctx->rgba, ctx->stride, ctx->w, x, x1, y, y1, ctx->p, mode,
                              ctx->green, ctx->cross, ctx->features + k);
        }
        if (ctx->features[k].alpha) ctx->features[k].alpha = 64 + ctx->features[k].alpha / 2;
        if (ctx->local && x + 8 == x1 && y + 8 == y1) {
          ctx->coeff[k] = colour_tile(ctx->p + y * ctx->w + x, ctx->w);
          if (ctx->coeff[k]) seen |= 0x00ff00ffu;
        }
      }
    }
    st->mask = seen;
  }
}

typedef struct {
  int count;
  int jobs;
  Strip *strips;
  uint32_t *hist;
  int symbols;
  Command *events;
  int divisor;
  int search;
  uint32_t *p;
  int w;
  int *dict;
  int hash_bits;
  const Layout *layout;
  uint32_t seen;
  const Feature *features;
  const Feature *centres;
  uint8_t *regions;
  int rows;
} CounterWork;

static void count_strips(void *opaque, size_t task) {
  const CounterWork *ctx = opaque;
  for (int i = (int)task; i < ctx->count; i += ctx->jobs) {
    Strip *st = ctx->strips + i;
    if (ctx->regions) {
      int first = i * ctx->rows / ctx->count * ctx->layout->columns;
      int end = (i + 1) * ctx->rows / ctx->count * ctx->layout->columns;
      assign_regions(ctx->features, ctx->centres, ctx->layout->groups, ctx->regions, first,
                     end);
    }
    st->hist = ctx->hist + i * ctx->symbols;
    st->begin = st->cursor = ctx->events + st->start / ctx->divisor;
    if (ctx->search)
      sparse(st, ctx->p, ctx->w, 0, ctx->dict + (task << ctx->hash_bits), ctx->hash_bits, 0,
             ctx->layout);
    else if (ctx->layout->packed) {
      if (ctx->seen >> 24)
        packed_counts(ctx->layout, st, ctx->p, 1);
      else
        packed_counts(ctx->layout, st, ctx->p, 0);
    } else if (ctx->seen >> 24)
      regional_counts(ctx->layout, st, ctx->p, 1, 1, 0);
    else if (ctx->seen & 0x00ff00ffu)
      regional_counts(ctx->layout, st, ctx->p, 1, 0, 0);
    else
      regional_counts(ctx->layout, st, ctx->p, 0, 0, 0);
  }
}

/* The source-space parse keeps exact pixel repeats intact. It needs no
 * mode, colour or region maps. Its first pass also collects the alpha hint. */
static void source_strips(void *opaque, size_t task) {
  const FilterWork *s = opaque;
  for (int i = (int)task; i < s->count; i += s->jobs) {
    int first = i * s->h / s->count, last = (i + 1) * s->h / s->count;
    Strip *st = s->strips + i;
    st->start = first * s->w;
    st->end = last * s->w;
    uint32_t alpha = 0;
    for (int y = first; y < last; y++) {
      const uint8_t *q = s->rgba + y * s->stride;
      uint32_t *r = s->p + y * s->w;
      for (int x = 0; x < s->w; x++) {
        uint32_t v = read_pixel(q + x * 4);
        alpha |= ~v;
        r[x] = s->green ? decorrelate(v) : v;
      }
    }
    st->mask = alpha;
  }
}

static int adaptive(wll_mem *mem, int workers, Survey options, const uint8_t *rgba, int w,
                    int h, size_t stride, uint8_t **out, size_t *size) {
  int pixels = w * h;
  uint16_t *alpha_symbols = NULL;
  int high = options.full;
  int raw = options.raw;
  int local = options.local && !raw;
  int green = local || raw || options.decorrelate;
  int cross = local || raw ? 0 : options.cross;
  int bits = 3;
  int block = 1 << bits;
  int cols = (w + block - 1) >> bits, rows = (h + block - 1) >> bits;
  int n = cols * rows;
  int count = qw_min(rows, qw_min(MAX_STRIPS, qw_max(1, pixels / 32000)));
  int jobs = qw_workers(workers, count, 1);
  int step = 1;
  int target = qw_min(high ? 11 : 8, 1 + pixels / 24000);
  Strip *strips = wll_mem_calloc(mem, count, sizeof(Strip));
  uint32_t *p = wll_mem_alloc(mem, (size_t)pixels * sizeof(*p));
  Command *events = NULL;
  int *dict = NULL;
  Feature *features = raw ? NULL : wll_mem_alloc(mem, (size_t)n * sizeof(Feature));
  uint8_t *modes = raw ? NULL : wll_mem_alloc(mem, (size_t)n * 2);
  uint32_t *coeff = local ? wll_mem_calloc(mem, n, sizeof(*coeff)) : NULL;
  uint32_t *hist = NULL;
  int ok = 0;
  if (!strips || !p || (!raw && (!features || !modes)) || (local && !coeff)) goto done;
  uint8_t *regions = raw ? NULL : modes + n;
  Layout fmt = {.width = w,
                .height = h,
                .pitch = w,
                .green = 2 * green,
                .cross = cross,
                .tile_bits = bits,
                .columns = cols,
                .blocks = n,
                .modes = modes,
                .regions = regions,
                .coefficients = coeff};
  FilterWork filter = {.count = count,
                       .jobs = jobs,
                       .strips = strips,
                       .rows = rows,
                       .cols = cols,
                       .block = block,
                       .w = w,
                       .h = h,
                       .rgba = rgba,
                       .stride = stride,
                       .high = high,
                       .green = green,
                       .cross = cross,
                       .step = step,
                       .local = local,
                       .features = features,
                       .modes = modes,
                       .p = p,
                       .coeff = coeff};
  Feature centres[MAX_GROUPS];
  if (raw) {
    qw_parallel(jobs, &filter, source_strips);
    fmt.groups = 1;
    fmt.green = green;
    fmt.predictor = -1;
    for (int i = 0; i < count; i++) {
      fmt.transparency |= !!(strips[i].mask >> 24);
      strips[i].mask = 0xffffffffu;
    }
  } else {
    qw_parallel(jobs, &filter, filter_strips);
    fmt.groups = cluster(features, n, target, regions, centres);
  }
  uint32_t seen = 0;
  for (int i = 0; i < count; i++) seen |= strips[i].mask;
  int search = raw || (options.sparse && !(seen >> 24) && (seen & 0x00ff00ffu));
  if (options.cache && (seen & 0xffff00ffu)) {
    fmt.cache_bits = options.cache;
    fmt.packed = !search;
    if (fmt.packed && (seen >> 24)) {
      fmt.alpha_symbols = alpha_symbols =
          wll_mem_alloc(mem, (size_t)pixels * sizeof(*alpha_symbols));
      if (!alpha_symbols) goto done;
    }
  }
  int divisor = search && fmt.cache_bits ? 1 : 3;
  int hash_bits = 14;
  events = wll_mem_alloc(mem, (size_t)(pixels / divisor + count) * sizeof(*events));
  if (search) dict = wll_mem_alloc(mem, ((size_t)jobs * sizeof(*dict)) << hash_bits);
  if (!events || (search && !dict)) goto done;
  int symbols = (CACHE + slots(&fmt)) * fmt.groups;
  hist = wll_mem_calloc(mem, (size_t)count * symbols, sizeof(*hist));
  if (!hist) goto done;
  CounterWork counts = {.count = count,
                        .jobs = jobs,
                        .strips = strips,
                        .hist = hist,
                        .symbols = symbols,
                        .events = events,
                        .divisor = divisor,
                        .search = search,
                        .p = p,
                        .w = w,
                        .dict = dict,
                        .hash_bits = hash_bits,
                        .layout = &fmt,
                        .seen = seen,
                        .features = features,
                        .centres = centres,
                        .regions = regions,
                        .rows = rows};
  qw_parallel(jobs, &counts, count_strips);
  trim_groups(&fmt);
  ok = emit(mem, &fmt, p, strips, count, jobs, out, size);
done:
  wll_mem_free(mem, dict);
  wll_mem_free(mem, hist);
  wll_mem_free(mem, alpha_symbols);
  wll_mem_free(mem, coeff);
  wll_mem_free(mem, modes);
  wll_mem_free(mem, features);
  wll_mem_free(mem, events);
  wll_mem_free(mem, p);
  wll_mem_free(mem, strips);
  return ok;
}

/* High effort compares actual bit counts, including every map and prefix
 * table. Only the final parse writes pixels. Its output can therefore go
 * straight into a caller-owned buffer of exactly the requested size. */
static int compact(wll_mem *mem, int workers, int high, const uint8_t *rgba, int width,
                   int height, size_t stride, uint8_t **out, size_t *size) {
  int rows = repeated_rows(rgba, width, height, stride, width);
  Palette pal;
  int palette = enumerate(&pal, rgba, width, rows, stride);
  /* Packing can bring a longer period inside the distance window. */
  if (rows == height && palette && pal.bits < 8 && width * (height / 2) > MAX_COPY_DISTANCE)
    rows = repeated_rows(rgba, width, height, stride, (width * pal.bits + 7) >> 3);
  if (rows != height) {
    pal.dense = 0;
    return fixed_image(mem, workers, rgba, width, height, rows, stride, palette ? &pal : NULL,
                       out, size);
  }
  if (!high && palette)
    return fixed_image(mem, workers, rgba, width, height, rows, stride, &pal, out, size);
  Survey base = survey(rgba, width, height, stride);
  if (!high) return adaptive(mem, workers, base, rgba, width, height, stride, out, size);

  size_t best = SIZE_MAX;
  Survey selected = base;
  int use_palette = 0;
  if (palette) {
    int dense = pal.dense;
    int variants = pal.bits == 8 ? 2 : 1;
    for (int i = 0; i < variants; i++) {
      size_t cost;
      pal.dense = dense ^ i;
      if (!fixed_image(mem, workers, rgba, width, height, rows, stride, &pal, NULL, &cost))
        return 0;
      if (cost < best) {
        best = cost;
        use_palette = i + 1;
      }
    }
    pal.dense = dense ^ (use_palette - 1);
  }
  Survey trials[6];
  int n = 0;
  if (!palette) trials[n++] = base;
  if (!base.raw) {
    Survey full = base;
    full.full = 1;
    trials[n++] = full;
  }
  trials[n++] = (Survey){.full = 1, .local = 1};
  trials[n++] =
      (Survey){.full = 1, .decorrelate = base.decorrelate, .cross = base.cross, .cache = 11};
  trials[n++] = (Survey){.full = 1, .decorrelate = 1, .cache = 11, .sparse = 1};
  if (!base.raw && !palette) trials[n++] = (Survey){.raw = 1, .cache = 11};
  for (int i = 0; i < n; i++) {
    size_t cost;
    if (!adaptive(mem, workers, trials[i], rgba, width, height, stride, NULL, &cost))
      return 0;
    if (cost < best) {
      selected = trials[i];
      use_palette = 0;
      best = cost;
    }
  }
  if (use_palette)
    return fixed_image(mem, workers, rgba, width, height, rows, stride, &pal, out, size);
  return adaptive(mem, workers, selected, rgba, width, height, stride, out, size);
}

#endif
