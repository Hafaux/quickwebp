/* SPDX-License-Identifier: Apache-2.0 */
/* Palette indices, and rows that repeat: images with the same transform everywhere. */
#ifndef QUICKWEBP_WRITE_FIXED_H
#define QUICKWEBP_WRITE_FIXED_H
#include "write_count.h"
#include "write_palette.h"
#include "write_refine.h"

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

  uint16_t prefix[QW_MAX_DIMENSION];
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
  unsigned distance = qw_near_code(period, width);
  int left = width * height - last->end;
  while (left) {
    /* Keep length 1 reserved for colour cache events. */
    int count = left == 4097 ? 4095 : qw_min(4096, left);
    copy_pixels(last, last->hist, last->end, count, distance);
    last->end += count;
    left -= count;
  }
}

/* `pal` may be NULL. Then colours are predicted from the left. */
static Layout fixed_layout(int width, int height, const Palette *pal) {
  Layout fmt = {.width = width, .height = height, .pitch = width, .groups = 1};
  if (pal) {
    fmt.pitch = (width * pal->bits + 7) >> 3;
    fmt.predictor = pal->dense ? 11 : -1;
    set_palette(&fmt, pal);
  } else {
    fmt.predictor = 1;
    fmt.green = 2;
  }
  return fmt;
}

typedef struct {
  const Layout *fmt;
  const Palette *pal;
  const uint8_t *rgba;
  size_t stride;
  int rows; /* Those below repeat them. */
  uint32_t *p;
} FixedPixels;

/* Transforms some rows. Returns the bits that are set in any of the results. */
static uint32_t fixed_rows(const FixedPixels *px, int first, int last) {
  const Layout *fmt = px->fmt;
  if (!px->pal) return pixel_kernel()(px->rgba, fmt->width, px->stride, first, last, px->p, 1);
  pack(px->pal, px->rgba, fmt->width, px->stride, first, last, px->p + first * fmt->pitch);
  if (px->pal->dense)
    predict_indices(px->pal, px->rgba, px->stride, px->p, fmt->width, first, last);
  return 0;
}

typedef struct {
  FixedPixels pixels;
  int count, jobs, bands;
  Strip *strips;
  uint32_t *hist;
  Command *events;
  uint32_t *dict;
  int bits;
  uint8_t *map;
} FixedWork;

/* The palette is sorted by brightness. An average of sampled indices
 * groups blocks that draw from similar parts of the palette. */
static void index_regions(const FixedWork *ctx, int first, int last) {
  const Layout *fmt = ctx->pixels.fmt;
  const uint32_t *p = ctx->pixels.p;
  int block = 1 << fmt->tile_bits;
  for (int y = first; y < last; y += block) {
    for (int x = 0; x < fmt->pitch; x += block) {
      int sum = 0, count = 0;
      for (int j = y; j < qw_min(y + block, last); j += 2) {
        for (int i = x; i < qw_min(x + block, fmt->pitch); i += 2) {
          sum += p[j * fmt->pitch + i] >> 8;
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
  const Layout *fmt = ctx->pixels.fmt;
  const Palette *pal = ctx->pixels.pal;
  const uint32_t *p = ctx->pixels.p;
  for (int i = (int)task; i < ctx->count; i += ctx->jobs) {
    Strip *st = ctx->strips + i;
    int block = 1 << fmt->tile_bits;
    int first = i * ctx->bands / ctx->count * block;
    int last = qw_min(ctx->pixels.rows, (i + 1) * ctx->bands / ctx->count * block);
    st->start = first * fmt->pitch;
    st->end = last * fmt->pitch;
    st->hist = ctx->hist + i * CACHE * fmt->groups;
    st->begin = st->cursor = ctx->events + st->start / 3;
    st->mask = fixed_rows(&ctx->pixels, first, last);
    if (pal && pal->dense) {
      tokenize(st, p, 0, 0);
      continue;
    }
    if (ctx->map) index_regions(ctx, first, last);
    sparse(st, p, fmt->pitch, st->start, ctx->dict + (task << ctx->bits), ctx->bits, pal != NULL,
           ctx->map ? fmt : NULL, NULL);
    if (pal)
      for (int j = 0; j < fmt->groups; j++) st->hist[CACHE * j + ALPHA + 255] = 1;
  }
}

/* The rows below the first period are copies of it. */
static void repeat_period(Strip *last, const Layout *fmt, const FixedPixels *px) {
  const int pixels = px->rows * fmt->pitch;
  if (!px->pal) {
    /* Mode 1 predicts a row's first pixel from above. At the first
     * repetition that neighbour replaces the top-left black sentinel.
     * Every later residual can be copied at the original distance. */
    uint32_t above = read_pixel(px->rgba + (size_t)(px->rows - 1) * px->stride);
    px->p[pixels] = decorrelate(minus_pixel(read_pixel(px->rgba), above));
    last->mask |= px->p[pixels];
    count_pixel(last->hist, px->p[pixels], 1, 1);
    last->end++;
  }
  repeat_tail(last, fmt->pitch, fmt->height, pixels);
}

/* A fixed transform suffices for indexed images and repeating textures.
 * For a period, materialize just its first copy and the seam pixel. */
static int fixed_image(qw_workspace *mem, int workers, const uint8_t *rgba, int width, int height,
                       int rows, size_t stride, const Palette *pal, uint8_t **out, size_t *size) {
  Layout fmt = fixed_layout(width, height, pal);
  const int dense = pal && pal->dense, pixels = fmt.pitch * rows;
  int bands = rows;
  uint8_t *map = NULL;
  if (rows == height && !dense && fmt.entries > 64 && pixels >= 131072) {
    fmt.tile_bits = 3;
    bands = (rows + 7) >> 3;
    fmt.columns = (fmt.pitch + 7) >> 3;
    fmt.blocks = bands * fmt.columns;
    fmt.groups = 16;
    map = qw_scratch(mem, fmt.blocks);
    if (!map) return 0;
    fmt.regions = map;
  }
  int count = qw_min(bands, qw_min(MAX_STRIPS, qw_max(1, pixels / (dense ? 50000 : 32000))));
  int jobs = qw_workers(workers, count, 1);
  int bits = pixels < 8192 ? 10 : 14;
  int tail = ((height - rows) * fmt.pitch + 4095) / 4096;
  Strip *strips = qw_scratch_zero(mem, count, sizeof(Strip));
  uint32_t *hist = qw_scratch_zero(mem, (size_t)count * CACHE * fmt.groups, sizeof(*hist));
  uint32_t *dict = dense ? NULL : qw_scratch(mem, ((size_t)jobs * sizeof(*dict)) << bits);
  uint32_t *p = qw_scratch(mem, (size_t)(pixels + !pal) * sizeof(*p));
  Command *events = qw_scratch(mem, (size_t)(pixels / 3 + count + tail) * sizeof(*events));
  int ok = 0;
  if (!strips || !hist || !p || !events || (!dense && !dict)) goto done;
  FixedWork work = {.pixels = {&fmt, pal, rgba, stride, rows, p},
                    .count = count,
                    .jobs = jobs,
                    .bands = bands,
                    .strips = strips,
                    .hist = hist,
                    .events = events,
                    .dict = dict,
                    .bits = bits,
                    .map = map};
  qw_parallel(jobs, &work, fixed_strips);
  if (tail) repeat_period(strips + count - 1, &fmt, &work.pixels);
  trim_groups(&fmt);
  ok = emit(mem, &fmt, p, strips, count, jobs, out, size);
done:
  qw_drop(mem, map);
  qw_drop(mem, dict);
  qw_drop(mem, events);
  qw_drop(mem, p);
  qw_drop(mem, hist);
  qw_drop(mem, strips);
  return ok;
}

typedef struct {
  FixedPixels pixels;
  int jobs;
} IndexWork;

static void index_rows(void *opaque, size_t task) {
  const IndexWork *ctx = opaque;
  const FixedPixels *px = &ctx->pixels;
  const int first = (int)task * px->rows / ctx->jobs, last = ((int)task + 1) * px->rows / ctx->jobs;
  fixed_rows(px, first, last);
  /* The colour cache holds whole pixels, and those of indices are opaque. */
  if (!px->pal->dense)
    for (int i = first * px->fmt->pitch; i < last * px->fmt->pitch; i++) px->p[i] |= 0xff000000u;
}

/* Palette indices with the slower last pass. */
static int fixed_refined(qw_workspace *mem, int workers, const uint8_t *rgba, int width,
                         int height, size_t stride, const Palette *pal, int high, size_t limit,
                         uint8_t **out, size_t *size) {
  const Layout fmt = fixed_layout(width, height, pal);
  const int pixels = fmt.pitch * height;
  uint32_t *p = qw_scratch(mem, (size_t)pixels * sizeof(*p));
  if (!p) return 0;
  IndexWork work = {{&fmt, pal, rgba, stride, height, p},
                    qw_workers(workers, qw_min(height, 1 + pixels / 32000), 1)};
  qw_parallel(work.jobs, &work, index_rows);
  const int ok = refine(mem, workers, fmt, p, 0xff00, high, limit, out, size);
  qw_drop(mem, p);
  return ok;
}

#endif
