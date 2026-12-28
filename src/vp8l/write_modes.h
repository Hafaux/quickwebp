/* SPDX-License-Identifier: Apache-2.0 */
/* A second choice of predictors. The first one takes what leaves the smallest errors in each
 * tile. This one counts how often every error then occurs and takes, tile by tile, what costs
 * the fewest bits at those rates. Tiles agree more, and so do their errors. */
#ifndef QUICKWEBP_WRITE_MODES_H
#define QUICKWEBP_WRITE_MODES_H
#include "write_refine.h"

enum { PREDICTORS = 14 };

typedef struct {
  const uint8_t *rgba;
  size_t stride;
  const Layout *fmt;
  uint32_t *p;
  uint8_t *modes;
  int green, tries, count, jobs;
  Strip *strips;
  uint32_t (*counts)[CACHE]; /* For every strip. */
  uint32_t (*uses)[PREDICTORS];
  uint32_t literal[4][256], mode[PREDICTORS]; /* 1/4096 bits. */
} ModeWork;

/* Zero if only one symbol is in use, and more than any other for those that are not. */
static void exact_price(const uint32_t *hist, int n, uint32_t *out) {
  uint32_t total = 0;
  for (int i = 0; i < n; i++) total += hist[i];
  const uint32_t all = log2_fixed(total + !total);
  for (int i = 0; i < n; i++) out[i] = hist[i] ? all - log2_fixed(hist[i]) : all + (3 << 12);
}

static inline uint64_t residual_price(const ModeWork *ctx, const uint32_t *p, int width, int w,
                                      int h) {
  uint64_t sum = 0;
  for (int y = 0; y < h; y++, p += width)
    for (int x = 0; x < w; x++)
      sum += (uint64_t)ctx->literal[0][p[x] & 255] + ctx->literal[1][(p[x] >> 8) & 255] +
             ctx->literal[2][(p[x] >> 16) & 255] + ctx->literal[3][p[x] >> 24];
  return sum;
}

static void count_residuals(void *opaque, size_t task) {
  const ModeWork *ctx = opaque;
  const Layout *fmt = ctx->fmt;
  for (int s = (int)task; s < ctx->count; s += ctx->jobs) {
    const Strip *st = ctx->strips + s;
    memset(ctx->counts[s], 0, sizeof(ctx->counts[s]));
    memset(ctx->uses[s], 0, sizeof(ctx->uses[s]));
    for (int i = st->start; i < st->end; i++) count_pixel(ctx->counts[s], ctx->p[i], 1, 1);
    const int block = 1 << fmt->tile_bits;
    const int first = st->start / fmt->pitch >> fmt->tile_bits;
    const int last = (st->end / fmt->pitch + block - 1) >> fmt->tile_bits;
    for (int k = first * fmt->columns; k < last * fmt->columns; k++)
      ctx->uses[s][ctx->modes[k]]++;
  }
}

static void choose_modes(void *opaque, size_t task) {
  const ModeWork *ctx = opaque;
  const Layout *fmt = ctx->fmt;
  const int w = fmt->pitch, block = 1 << fmt->tile_bits;
  static const int order[] = {11, 1, 2, 7, 12, 13, 3, 4, 5, 6, 8, 9, 10};
  for (int s = (int)task; s < ctx->count; s += ctx->jobs) {
    Strip *st = ctx->strips + s;
    uint32_t seen = 0;
    for (int y = st->start / w; y * w < st->end; y += block) {
      const int y1 = qw_min(y + block, fmt->height);
      uint8_t *modes = ctx->modes + (y >> fmt->tile_bits) * fmt->columns;
      for (int bx = 0; bx < fmt->columns; bx++) {
        const int x = bx * block, x1 = qw_min(x + block, w);
        const int inside = x && y && x1 < w && y + block == y1;
        const uint8_t *src = ctx->rgba + y * ctx->stride + 4 * x;
        uint32_t tile[64], best_tile[64] = {0};
        uint32_t *here = ctx->p + y * w + x;
        Feature unused;
        uint64_t least = UINT64_MAX;
        int best = modes[bx];
        for (int k = 0; k < ctx->tries; k++) {
          const int mode = order[k];
          uint64_t cost = ctx->mode[mode] + (bx && modes[bx - 1] != mode ? 4096u : 0);
          if (inside) {
            interior(src, ctx->stride, tile, 8, mode, ctx->green, fmt->cross);
            cost += residual_price(ctx, tile, 8, 8, 8);
          } else {
            filter_tile(ctx->rgba, ctx->stride, w, x, x1, y, y1, ctx->p, mode, ctx->green,
                        fmt->cross, &unused);
            cost += residual_price(ctx, here, w, x1 - x, y1 - y);
          }
          if (cost >= least) continue;
          least = cost;
          best = mode;
          if (inside) memcpy(best_tile, tile, sizeof(tile));
        }
        modes[bx] = (uint8_t)best;
        if (inside)
          for (int j = 0; j < 8; j++) memcpy(here + j * w, best_tile + 8 * j, 32);
        else if (order[ctx->tries - 1] != best)
          filter_tile(ctx->rgba, ctx->stride, w, x, x1, y, y1, ctx->p, best, ctx->green,
                      fmt->cross, &unused);
        for (int j = y; j < y1; j++)
          for (int i = x; i < x1; i++) seen |= ctx->p[j * w + i];
      }
    }
    st->mask = seen;
  }
}

/* Returns 0 if out of memory. */
static int cheaper_modes(qw_workspace *mem, const Layout *fmt, const uint8_t *rgba,
                         size_t stride, int green, int turns, int tries, Strip *strips, int count,
                         int jobs, uint32_t *p, uint8_t *modes) {
  ModeWork work = {.rgba = rgba, .stride = stride, .fmt = fmt, .p = p, .modes = modes,
                   .green = green, .tries = tries, .count = count, .jobs = jobs,
                   .strips = strips};
  work.counts = qw_scratch(mem, (size_t)count * sizeof(*work.counts));
  work.uses = qw_scratch(mem, (size_t)count * sizeof(*work.uses));
  const int ok = work.counts && work.uses;
  for (int turn = 0; ok && turn < turns; turn++) {
    qw_parallel(jobs, &work, count_residuals);
    for (int s = 1; s < count; s++) {
      for (int i = 0; i < CACHE; i++) work.counts[0][i] += work.counts[s][i];
      for (int i = 0; i < PREDICTORS; i++) work.uses[0][i] += work.uses[s][i];
    }
    exact_price(work.counts[0] + RED, 256, work.literal[0]);
    exact_price(work.counts[0] + GREEN, 256, work.literal[1]);
    exact_price(work.counts[0] + BLUE, 256, work.literal[2]);
    exact_price(work.counts[0] + ALPHA, 256, work.literal[3]);
    exact_price(work.uses[0], PREDICTORS, work.mode);
    qw_parallel(jobs, &work, choose_modes);
  }
  qw_drop(mem, work.uses);
  qw_drop(mem, work.counts);
  return ok;
}

#endif
