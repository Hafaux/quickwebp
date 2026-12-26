/* SPDX-License-Identifier: Apache-2.0 */
/* A predictor for each tile, and groups of prefix codes for similar tiles. */
#ifndef QUICKWEBP_WRITE_TILES_H
#define QUICKWEBP_WRITE_TILES_H
#include "write_count.h"
#include "write_modes.h"
#include "write_palette.h"
#include "write_refine.h"
#include "write_tune.h"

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
          int mode = pick_mode(ctx->rgba, ctx->stride, x, x1, y, y1, 1, ctx->green);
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
  uint32_t *dict;
  int hash_bits;
  uint32_t *symbols_out;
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
             ctx->layout, ctx->symbols_out);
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

/* An image after its transforms, ready to be coded. */
typedef struct {
  Layout fmt;
  int count, jobs, rows;
  Strip *strips;
  uint32_t *p;
  Feature *features; /* The next two are NULL without prediction. */
  uint8_t *modes, *regions;
  uint32_t *coeff;
  uint32_t seen; /* Bits that are set in any pixel. */
  Feature centres[MAX_GROUPS];
} Tiles;

static void tiles_free(qw_workspace *mem, Tiles *t) {
  qw_drop(mem, t->coeff);
  qw_drop(mem, t->modes);
  qw_drop(mem, t->features);
  qw_drop(mem, t->p);
  qw_drop(mem, t->strips);
}

/* With a palette, `rgba` has its indices as greens. Returns 0 if out of memory. */
static int transform_tiles(qw_workspace *mem, int workers, const Survey *options,
                           const Palette *pal, const uint8_t *rgba, int w, int h, size_t stride,
                           Tiles *t) {
  enum { BITS = 3, BLOCK = 1 << BITS };
  const int pixels = w * h, cols = (w + BLOCK - 1) >> BITS, rows = (h + BLOCK - 1) >> BITS;
  const int raw = options->raw, local = options->local && !raw;
  const int green = local || raw || options->decorrelate;
  const int cross = local || raw ? 0 : options->cross;
  const size_t n = (size_t)cols * rows;
  const int count = qw_min(rows, qw_min(MAX_STRIPS, qw_max(1, pixels / 32000)));
  *t = (Tiles){.count = count, .jobs = qw_workers(workers, count, 1), .rows = rows};
  t->strips = qw_scratch_zero(mem, count, sizeof(Strip));
  t->p = qw_scratch(mem, (size_t)pixels * sizeof(*t->p));
  if (!raw) t->features = qw_scratch(mem, n * sizeof(Feature));
  if (!raw) t->modes = qw_scratch(mem, n * 2);
  if (local) t->coeff = qw_scratch_zero(mem, n, sizeof(*t->coeff));
  if (!t->strips || !t->p || (!raw && (!t->features || !t->modes)) || (local && !t->coeff))
    return 0;
  if (!raw) t->regions = t->modes + n;
  Layout *fmt = &t->fmt;
  *fmt = (Layout){.width = w,
                  .height = h,
                  .pitch = w,
                  .green = raw ? green : 2 * green,
                  .predictor = raw ? -1 : 0,
                  .cross = cross,
                  .tile_bits = BITS,
                  .columns = cols,
                  .blocks = (int)n,
                  .groups = 1,
                  .modes = t->modes,
                  .regions = t->regions,
                  .coefficients = t->coeff};
  if (pal) set_palette(fmt, pal);
  FilterWork filter = {.count = count,
                       .jobs = t->jobs,
                       .strips = t->strips,
                       .rows = rows,
                       .cols = cols,
                       .block = BLOCK,
                       .w = w,
                       .h = h,
                       .rgba = rgba,
                       .stride = stride,
                       .high = options->full,
                       .green = green,
                       .cross = cross,
                       .local = local,
                       .features = t->features,
                       .modes = t->modes,
                       .p = t->p,
                       .coeff = t->coeff};
  if (raw) {
    qw_parallel(t->jobs, &filter, source_strips);
    for (int i = 0; i < count; i++) {
      fmt->transparency |= !!(t->strips[i].mask >> 24);
      t->strips[i].mask = 0xffffffffu;
    }
    t->seen = 0xffffffffu;
    return 1;
  }
  qw_parallel(t->jobs, &filter, filter_strips);
  const int target = qw_min(options->full ? 11 : 8, 1 + pixels / 24000);
  fmt->groups = cluster(t->features, (int)n, target, t->regions, t->centres);
  /* The more thorough passes choose predictors once more. */
  int turns = 0, tries = 0;
  if (!local && options->refine == 2) turns = 4, tries = 13;
  else if (!local && options->refine && options->smooth) turns = 2, tries = 9;
  if (turns && !cheaper_modes(mem, fmt, rgba, stride, green, turns, tries, t->strips, count,
                              t->jobs, t->p, t->modes))
    return 0;
  for (int i = 0; i < count; i++) t->seen |= t->strips[i].mask;
  return 1;
}

/* One pass over the pixels, with short copies and a colour cache if the survey likes them. */
static int code_tiles(qw_workspace *mem, const Survey *options, Tiles *t, uint8_t **out,
                      size_t *size) {
  Layout *fmt = &t->fmt;
  const int raw = options->raw, count = t->count, jobs = t->jobs;
  const size_t pixels = (size_t)fmt->width * fmt->height;
  const uint32_t seen = t->seen;
  const int search = raw || (options->sparse && !(seen >> 24) && (seen & 0x00ff00ffu));
  uint16_t *alpha_symbols = NULL;
  uint32_t *dict = NULL, *hist = NULL;
  Command *events = NULL;
  int ok = 0;
  if (options->cache && (seen & 0xffff00ffu)) {
    fmt->cache_bits = options->cache;
    fmt->packed = !raw;
    if (fmt->packed && (seen >> 24)) {
      fmt->alpha_symbols = alpha_symbols = qw_scratch(mem, pixels * sizeof(*alpha_symbols));
      if (!alpha_symbols) goto done;
    }
  }
  const int divisor = raw && fmt->cache_bits ? 1 : 3, hash_bits = 14;
  /* A search can read residuals in another strip, so its packed symbols
   * get their own space after the copy commands. Each copy covers at
   * least three pixels. A cache hit now fits in a literal symbol. */
  const size_t records = pixels / divisor + count;
  const size_t additional = fmt->packed && search ? pixels * sizeof(uint32_t) : 0;
  events = qw_scratch(mem, records * sizeof(*events) + additional);
  if (search) dict = qw_scratch(mem, ((size_t)jobs * sizeof(*dict)) << hash_bits);
  if (!events || (search && !dict)) goto done;
  const int symbols = (CACHE + slots(fmt)) * fmt->groups;
  hist = qw_scratch_zero(mem, (size_t)count * symbols, sizeof(*hist));
  if (!hist) goto done;
  uint32_t *symbols_out = additional ? (uint32_t *)(events + records) : NULL;
  CounterWork counts = {.count = count,
                        .jobs = jobs,
                        .strips = t->strips,
                        .hist = hist,
                        .symbols = symbols,
                        .events = events,
                        .divisor = divisor,
                        .search = search,
                        .p = t->p,
                        .w = fmt->width,
                        .dict = dict,
                        .hash_bits = hash_bits,
                        .symbols_out = symbols_out,
                        .layout = fmt,
                        .seen = seen,
                        .features = t->features,
                        .centres = t->centres,
                        .regions = t->regions,
                        .rows = t->rows};
  qw_parallel(jobs, &counts, count_strips);
  trim_groups(fmt);
  const uint32_t *p = symbols_out ? symbols_out : t->p;
  if (out && options->enough) {
    size_t body[MAX_STRIPS];
    for (int i = 0; i < count; i++) body[i] = t->strips[i].bits;
    ok = emit(mem, fmt, p, t->strips, count, jobs, NULL, size);
    if (!ok || *size < options->enough) goto done;
    for (int i = 0; i < count; i++) t->strips[i].bits = body[i];
  }
  ok = emit(mem, fmt, p, t->strips, count, jobs, out, size);
done:
  qw_drop(mem, dict);
  qw_drop(mem, hist);
  qw_drop(mem, alpha_symbols);
  qw_drop(mem, events);
  return ok;
}

static int adaptive(qw_workspace *mem, int workers, Survey options, const Palette *pal,
                    const uint8_t *rgba, int w, int h, size_t stride, uint8_t **out,
                    size_t *size) {
  Tiles tiles;
  int ok = transform_tiles(mem, workers, &options, pal, rgba, w, h, stride, &tiles);
  if (ok)
    ok = options.refine ? refine(mem, workers, tiles.fmt, tiles.p, tiles.seen, options.refine == 2,
                                 options.limit, out, size)
                        : code_tiles(mem, &options, &tiles, out, size);
  tiles_free(mem, &tiles);
  return ok;
}

#endif
