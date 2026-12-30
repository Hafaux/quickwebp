/* SPDX-License-Identifier: Apache-2.0 */
/* One predictor for the whole image and no dictionary. This suits photos and noise. */
#ifndef QUICKWEBP_WRITE_FAST_H
#define QUICKWEBP_WRITE_FAST_H
#include "write_adaptive.h"
#include "write_count.h"

/* Estimate code lengths on evenly spaced rows. The number of leading zeros
 * in each signed residual magnitude estimates bits saved over a flat code. */
static int fast_mode(const uint8_t *rgba, int width, int height, size_t stride) {
  if (width < 17 || height < 4 || width * height < 512) return 11;
  int rows = qw_min(height - 1, 16);
  int span = qw_min(width - 1, 32);
  uint16x8_t benefit[5] = {0};
  for (int j = 0; j < rows; ++j) {
    int y = 1 + (height - 1) * (2 * j + 1) / (2 * rows);
    int off = 1 + ((j * 13 + 5) & 15) * (width - 1 - span) / 15;
    const uint8_t *p = rgba + y * stride + off * 4;
    for (int x = 0; x + 4 <= span; x += 4, p += 16) {
      uint8x16_t c = vld1q_u8(p);
      uint8x16_t l = vld1q_u8(p - 4);
      uint8x16_t u = vld1q_u8(p - stride);
      uint8x16_t d = vld1q_u8(p - stride - 4);
      uint8x16_t guess = choose(subtract_green(l), subtract_green(u), subtract_green(d));
      uint8x16_t errors[] = {vsubq_u8(subtract_green(c), guess),
                             subtract_green(vsubq_u8(c, choose(l, u, d))),
                             subtract_green(vsubq_u8(c, l)), subtract_green(vsubq_u8(c, u)),
                             subtract_green(vsubq_u8(c, vhaddq_u8(l, u)))};
      WRITE_UNROLL
      for (int i = 0; i < 5; i++) benefit[i] = tally(benefit[i], precision(errors[i]));
    }
  }
  static const int modes[] = {11, SELECT_RGB, 1, 2, 7};
  unsigned best = 0;
  int mode = 11;
  for (int i = 0; i < 5; i++) {
    unsigned score = vaddlvq_u16(benefit[i]);
    if (score > best) {
      best = score;
      mode = modes[i];
    }
  }
  return mode;
}

/* A one-bit code for zero would otherwise be paid at every opaque pixel.
 * Give tiles containing alpha residuals their own set of five codes. */
static void alpha_regions(const Layout *fmt, const uint32_t *p, int first, int last,
                          uint8_t *regions) {
  int w = fmt->pitch, block = 1 << fmt->tile_bits;
  for (int y = first; y < last; y += block) {
    for (int x = 0; x < w; x += block) {
      int end = qw_min(x + block, w);
      uint32x4_t seen = vdupq_n_u32(0);
      unsigned tail = 0;
      for (int j = y; j < qw_min(y + block, last); j++) {
        const uint32_t *row = p + j * w;
        if (end - x == 16) {
          const uint32_t *tile = row + x;
          uint32x4_t a = vorrq_u32(vld1q_u32(tile), vld1q_u32(tile + 4));
          uint32x4_t b = vorrq_u32(vld1q_u32(tile + 8), vld1q_u32(tile + 12));
          seen = vorrq_u32(seen, vorrq_u32(a, b));
        } else {
          for (int i = x; i < end; i++) tail |= row[i];
        }
      }
      regions[(y >> fmt->tile_bits) * fmt->columns + (x >> fmt->tile_bits)] =
          !!((tail | vmaxvq_u32(seen)) >> 24);
    }
  }
}

typedef struct {
  int count;
  int jobs;
  Strip *strips;
  int rows;
  int block;
  int height;
  int width;
  uint32_t *hist;
  int symbols;
  Command *events;
  const uint8_t *rgba;
  size_t stride;
  uint32_t *p;
  int split;
  const Layout *layout;
  uint8_t *regions;
  int mode;
} FastWork;

static void fast_strips(void *opaque, size_t task) {
  const FastWork *ctx = opaque;
  for (int i = (int)task; i < ctx->count; i += ctx->jobs) {
    Strip *st = ctx->strips + i;
    int first = i * ctx->rows / ctx->count * ctx->block;
    int last = qw_min(ctx->height, (i + 1) * ctx->rows / ctx->count * ctx->block);
    st->start = first * ctx->width;
    st->end = last * ctx->width;
    st->hist = ctx->hist + i * ctx->symbols;
    st->begin = st->cursor = ctx->events + st->start / 3;
    st->mask = filter_pixels(ctx->rgba, ctx->width, ctx->stride, first, last, ctx->p, ctx->mode);
    if ((st->mask >> 24) && ctx->split) {
      alpha_regions(ctx->layout, ctx->p, first, last, ctx->regions);
      regional_counts(ctx->layout, st, ctx->p, 1, 1, 1);
    } else if (st->mask >> 24)
      tokenize(st, ctx->p, 1, 1);
    else if (st->mask & 0x00ff00ffu)
      tokenize(st, ctx->p, 1, 0);
    else
      tokenize(st, ctx->p, 0, 0);
  }
}

/* One predictor for the whole image and no dictionary. Returns 0 if out of memory. */
static int fast_image(qw_workspace *mem, int workers, const uint8_t *rgba, int width, int height,
                      size_t stride, size_t enough, uint8_t **out, size_t *out_size) {
  int pixels = width * height;
  int bits = 4;
  int block = 1 << bits;
  int rows = (height + block - 1) >> bits, cols = (width + block - 1) >> bits;
  int count = qw_min(rows, qw_min(MAX_STRIPS, qw_max(1, pixels / 40000)));
  int split = pixels >= 32768;
  uint8_t *regions = split ? qw_scratch_zero(mem, (size_t)rows * cols, 1) : NULL;
  int symbols = split ? CACHE * 2 : CACHE;
  int mode = fast_mode(rgba, width, height, stride);
  Layout fmt = {.width = width,
                .height = height,
                .enough = enough,
                .pitch = width,
                .green = mode == 11 ? 1 : 2,
                .predictor = mode == SELECT_RGB ? 11 : mode,
                .groups = 1,
                .tile_bits = bits,
                .columns = cols,
                .blocks = rows * cols,
                .regions = regions};
  int jobs = qw_workers(workers, count, 1);
  Strip *strips = qw_scratch_zero(mem, count, sizeof(Strip));
  uint32_t *hist = qw_scratch_zero(mem, (size_t)count * symbols, sizeof(*hist));
  uint32_t *p = qw_scratch(mem, (size_t)pixels * sizeof(*p));
  Command *events = qw_scratch(mem, (size_t)(pixels / 3 + count) * sizeof(*events));
  int ok = 0;
  if (!strips || !hist || !p || !events || (split && !regions)) goto done;
  FastWork work = {.count = count,
                   .jobs = jobs,
                   .strips = strips,
                   .rows = rows,
                   .block = block,
                   .height = height,
                   .width = width,
                   .hist = hist,
                   .symbols = symbols,
                   .events = events,
                   .rgba = rgba,
                   .stride = stride,
                   .p = p,
                   .split = split,
                   .layout = &fmt,
                   .regions = regions,
                   .mode = mode};
  qw_parallel(jobs, &work, fast_strips);
  if (split) {
    for (int i = 0; i < count; i++)
      if (strips[i].mask >> 24) fmt.groups = 2;
  }
  ok = emit(mem, &fmt, p, strips, count, jobs, out, out_size);
done:
  qw_drop(mem, regions);
  qw_drop(mem, events);
  qw_drop(mem, p);
  qw_drop(mem, hist);
  qw_drop(mem, strips);
  return ok;
}

#endif
