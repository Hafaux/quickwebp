/* SPDX-License-Identifier: Apache-2.0 */
/* Finds the transforms that suit an image: at once, or by trying several. */
#ifndef QUICKWEBP_WRITE_COMPACT_H
#define QUICKWEBP_WRITE_COMPACT_H
#include "write_fast.h"
#include "write_fixed.h"
#include "write_tiles.h"

typedef struct {
  qw_workspace *mem;
  int workers, width, height;
  const uint8_t *rgba;
  size_t stride;
  Palette pal;
} Source;

enum { SIMPLE = 1, INDEXED, INDEXED_DENSE, INDEXED_TILES };

/* Predicts the indices of a palette like colours, with a predictor for each tile. */
static int indexed_tiles(Source *src, Survey s, uint8_t **out, size_t *size) {
  const int w = src->width, h = src->height;
  uint32_t *indices = qw_scratch(src->mem, (size_t)w * h * sizeof(*indices));
  if (!indices) return 0;
  pack(&src->pal, src->rgba, w, src->stride, 0, h, indices);
  for (int i = 0; i < w * h; i++) indices[i] |= 0xff000000u;
  const int ok = adaptive(src->mem, src->workers, s, &src->pal, (const uint8_t *)indices, w, h,
                          (size_t)w * 4, out, size);
  qw_drop(src->mem, indices);
  return ok;
}

/* Encodes with the transforms of `s`, or only finds the size if `out` is NULL. */
static int attempt(Source *src, Survey s, uint8_t **out, size_t *size) {
  if (s.kind == SIMPLE)
    return fast_image(src->mem, src->workers, src->rgba, src->width, src->height, src->stride,
                      s.enough, out, size);
  if (!s.kind)
    return adaptive(src->mem, src->workers, s, NULL, src->rgba, src->width, src->height,
                    src->stride, out, size);
  if (s.kind == INDEXED_TILES) return indexed_tiles(src, s, out, size);
  src->pal.dense = s.kind == INDEXED_DENSE;
  if (s.refine)
    return fixed_refined(src->mem, src->workers, src->rgba, src->width, src->height, src->stride,
                         &src->pal, s.refine == 2, s.limit, out, size);
  return fixed_image(src->mem, src->workers, src->rgba, src->width, src->height, src->height,
                     src->stride, &src->pal, out, size);
}

/* Check sixteen candidate starts at a time. Most sampled colours in
 * photographs never appear in the rows above them. */
static int contains_sample(const uint8_t *row, int width, const uint8_t *sample) {
  const uint32_t first = read_pixel(sample);
  const int count = width - 8 + 1;
  for (int at = 0; at < count; at += 16) {
    const uint8_t *p = row + 4 * at;
    const int n = qw_min(16, count - at);
    if (n == 16) {
      uint32x4_t hits = vdupq_n_u32(0);
      WRITE_UNROLL
      for (int j = 0; j < 16; j += 4) {
        uint32x4_t pixels = vreinterpretq_u32_u8(vld1q_u8(p + 4 * j));
        hits = vorrq_u32(hits, vceqq_u32(pixels, vdupq_n_u32(first)));
      }
      if (!vmaxvq_u32(hits)) continue;
    }
    for (int i = 0; i < n; i++)
      if (read_pixel(p + 4 * i) == first && !memcmp(p + 4 * i, sample, 32)) return 1;
  }
  return 0;
}

/* Whether nearly all of a few samples appear once more in the rows above them, as in a wall
 * of bricks. With `offset`, any constant may be added, as in a gradient. Photos fail at
 * the first samples. */
static int repeats(const Source *src, int offset) {
  enum { SAMPLES = 12, MISSES = 2 };
  const int w = src->width, h = src->height, length = offset ? 16 : 8, rows = offset ? 8 : 64;
  if (w < 4 * length || h < 2 * rows) return 0;
  int misses = 0;
  for (int i = 0; i < SAMPLES && misses <= MISSES; i++) {
    const int x = (w - length) * (2 * i + 1) / (2 * SAMPLES);
    const int y = rows + (h - rows) * (2 * (i * 5 % SAMPLES) + 1) / (2 * SAMPLES);
    const uint8_t *sample = src->rgba + (size_t)y * src->stride + 4 * (size_t)x;
    const uint32_t first = read_pixel(sample);
    /* Areas of one colour say nothing about copies. */
    const int flat = !offset && !memcmp(sample, sample + 4, 4 * (size_t)length - 4);
    int hit = 0;
    for (int up = 1; up <= rows && !hit && !flat; up++) {
      const uint8_t *row = src->rgba + (size_t)(y - up) * src->stride;
      if (!offset) {
        hit = contains_sample(row, w, sample);
        continue;
      }
      for (int at = 0; at <= w - length && !hit; at++) {
        const uint32_t step = minus_pixel(read_pixel(row + 4 * at), first);
        int same = 1;
        while (same < length && minus_pixel(read_pixel(row + 4 * (at + same)),
                                            read_pixel(sample + 4 * same)) == step)
          same++;
        hit = same == length;
      }
    }
    misses += !hit;
  }
  return misses <= MISSES;
}

/* Effort 0 has one predictor and no dictionary, which suits photos. Drawings can be many times
 * smaller with copies, so they get the transforms of effort 1 without its last pass. Gradients
 * and textures that repeat need that pass: it finds the same steps, and copies from any
 * distance. */
static Survey quick(const Source *src, Survey s, int palette) {
  s.refine = 0;
  s.limit = SIZE_MAX;
  if (palette) {
    s.kind = src->pal.dense ? INDEXED_DENSE : INDEXED;
  } else if (s.smooth) {
    const int regular = repeats(src, 1);
    s = (Survey){.decorrelate = 1, .cache = 11, .sparse = 1, .refine = regular, .limit = SIZE_MAX};
  } else if (!s.flat) {
    if (repeats(src, 0)) s = (Survey){.raw = 1, .cache = 11, .refine = 1, .limit = SIZE_MAX};
    else if (!s.raw) s.kind = SIMPLE;
  }
  return s;
}

typedef struct {
  Survey list[8];
  size_t costs[8];
  int count;
} Trials;

/* The last pass makes its own choice of predictors, cache and copies, so there is no use in
 * two that differ only in those. */
static void add_trial(Trials *t, Survey s) {
  for (int i = 0; i < t->count; i++) {
    const Survey *u = t->list + i;
    if (u->kind != s.kind || u->raw != s.raw) continue;
    if (s.kind || s.raw) return;
    if (u->local != s.local) continue;
    if (s.local || (u->decorrelate == s.decorrelate && u->cross == s.cross)) return;
  }
  s.refine = 0;
  s.limit = SIZE_MAX;
  t->list[t->count++] = s;
}

/* Finds the quick size of each, but for the first if that is `known`. Without prediction the
 * last pass finds more to save. */
static int rank_trials(Source *src, Trials *t, size_t known) {
  t->costs[0] = known;
  for (int i = 0; i < t->count; i++) {
    if (!(known && !i) && !attempt(src, t->list[i], NULL, t->costs + i)) return 0;
    if (t->list[i].raw && !t->list[i].kind) t->costs[i] = t->costs[i] / 7 * 6;
  }
  return 1;
}

/* Index of the smallest that is left, or -1. */
static int next_trial(const Trials *t) {
  int best = -1;
  for (int i = 0; i < t->count; i++)
    if (t->costs[i] != SIZE_MAX && (best < 0 || t->costs[i] < t->costs[best])) best = i;
  return best;
}

/* What could suit a drawing or gradient, or anything at high effort, after the guess `base`. */
static void list_trials(Trials *trials, Survey base, const Palette *pal, int high) {
  add_trial(trials, base);
  if (pal && high && pal->bits == 8) {
    add_trial(trials, (Survey){.kind = pal->dense ? INDEXED : INDEXED_DENSE});
    add_trial(trials, (Survey){.kind = INDEXED_TILES, .full = 1, .cache = 11, .sparse = 1});
  }
  if (!pal) add_trial(trials, (Survey){.raw = 1, .cache = 11});
  add_trial(trials, (Survey){.full = high, .decorrelate = 1, .cache = 11, .sparse = 1});
  if (high) {
    add_trial(trials, (Survey){.full = 1, .local = 1});
    if (base.cross)
      add_trial(trials, (Survey){.full = 1, .decorrelate = 1, .cross = base.cross, .cache = 11});
    add_trial(trials, (Survey){.full = 1, .cache = 11});
  }
  if (high || base.smooth) add_trial(trials, (Survey){.kind = SIMPLE});
}

/* Refine the smallest candidates and write the winning stream. */
static int best_trial(Source *src, Trials *trials, int high, uint8_t **out, size_t *size) {
  const int first = next_trial(trials);
  const size_t quickest = trials->costs[first];
  Survey selected = trials->list[first];
  /* The quick result can stay the best one. */
  size_t least = selected.raw ? SIZE_MAX : quickest;
  /* Normal effort refines at most two candidates. Price the runner-up
   * first so the favorite can write the final file during its search,
   * without a second parse or an extra output reservation. */
  if (!high) {
    trials->costs[first] = SIZE_MAX;
    int second = next_trial(trials);
    if (second >= 0 && (trials->costs[second] / 3 * 2 > quickest ||
                        trials->list[second].kind == SIMPLE))
      second = -1;
    int final = first;
    if (selected.kind == SIMPLE) {
      final = second;
    } else if (second >= 0) {
      Survey other = trials->list[second];
      other.refine = 1;
      size_t cost;
      if (!attempt(src, other, NULL, &cost)) return 0;
      if (cost < least) selected = other, least = cost;
    }
    if (final >= 0) {
      Survey trial = trials->list[final];
      trial.refine = 1;
      /* Keep the original order on ties: quick, first, then second.
       * The size limit is exclusive. */
      trial.limit = least + (selected.refine != 0);
      *out = NULL;
      if (!attempt(src, trial, out, size)) return 0;
      if (*out) return 1;
    }
    return attempt(src, selected, out, size);
  }

  /* High effort tries three candidates, then runs the most thorough
   * search only on the best refined one. */
  Survey last = selected;
  size_t refined = SIZE_MAX;
  for (int turn = 0; turn < 3; turn++) {
    const int next = next_trial(trials);
    /* One that is much larger does not catch up. */
    if (next < 0 || trials->costs[next] / 3 * 2 > quickest) break;
    Survey trial = trials->list[next];
    size_t cost;
    trials->costs[next] = SIZE_MAX;
    if (trial.kind == SIMPLE) continue;
    trial.refine = 1;
    if (!attempt(src, trial, NULL, &cost)) return 0;
    if (cost < refined) last = trial, refined = cost;
    if (cost < least) selected = trial, least = cost;
  }
  /* The quick indexed parse can spend more on region tables than on
   * long runs of indices. Keep the normal-effort result in contention
   * even when those tables pushed it out of the three cheapest trials. */
  Survey indexed = trials->list[0];
  if (trials->costs[0] != SIZE_MAX &&
      (indexed.kind == INDEXED || indexed.kind == INDEXED_DENSE)) {
    size_t cost;
    indexed.refine = 1;
    if (!attempt(src, indexed, NULL, &cost)) return 0;
    if (cost < least) selected = indexed, least = cost;
  }
  if (last.refine) {
    last.refine = 2;
    last.limit = least;
    *out = NULL;
    if (!attempt(src, last, out, size)) return 0;
    if (*out) return 1;
  }
  return attempt(src, selected, out, size);
}

/* The last pass takes most of the time, and saves little where pixels cost many bits. Writes
 * the image without it if that takes about a bit per pixel or more. Else *out stays NULL, and
 * *size is what it would take. Images below SMALL pixels take a few milliseconds anyway, and
 * those without prediction depend on good copies. */
enum { SMALL = 1 << 18 };
static int skip_last_pass(Source *src, Survey s, uint8_t **out, size_t *size) {
  const size_t pixels = (size_t)src->width * src->height;
  s.refine = 0;
  s.enough = s.smooth ? pixels / 8 : pixels / 32 * 5;
  *out = NULL;
  return attempt(src, s, out, size);
}

/* An image whose first `rows` rows repeat down to the end. */
static int periodic(const Source *src, int rows, int palette, uint8_t **out, size_t *size) {
  const Palette *pal = palette ? &src->pal : NULL;
  /* A large palette can cost more than the rows themselves. */
  if (pal && pal->size > 64) {
    size_t with, without;
    if (!fixed_image(src->mem, src->workers, src->rgba, src->width, src->height, rows, src->stride,
                     pal, NULL, &with) ||
        !fixed_image(src->mem, src->workers, src->rgba, src->width, src->height, rows, src->stride,
                     NULL, NULL, &without))
      return 0;
    if (with > without) pal = NULL;
  }
  return fixed_image(src->mem, src->workers, src->rgba, src->width, src->height, rows, src->stride,
                     pal, out, size);
}

/* The survey guesses what suits an image. For drawings and gradients, which can differ by
 * factors, compare quick sizes as well. High effort does the last pass for the best three.
 * Only the final parse writes pixels, so its output can go straight into a caller's buffer of
 * exactly the requested size. */
static int compact(qw_workspace *mem, int workers, int level, const uint8_t *rgba, int width,
                   int height, size_t stride, uint8_t **out, size_t *size) {
  Source src = {.mem = mem, .workers = workers, .width = width, .height = height, .rgba = rgba,
                .stride = stride};
  Palette *pal = &src.pal;
  int rows = repeated_rows(rgba, width, height, stride, width);
  const int palette = enumerate(pal, rgba, width, rows, stride);
  /* Packing can bring a longer period inside the distance window. */
  if (rows == height && palette && pal->bits < 8 && width * (height / 2) > MAX_COPY_DISTANCE)
    rows = repeated_rows(rgba, width, height, stride, (width * pal->bits + 7) >> 3);
  if (rows != height) {
    pal->dense = 0;
    return periodic(&src, rows, palette, out, size);
  }

  Survey base = survey(rgba, width, height, stride);
  if (!level) return attempt(&src, quick(&src, base, palette), out, size);
  const int high = level == 2, drawing = palette || base.flat || base.raw;
  base.refine = drawing;
  base.limit = SIZE_MAX;
  if (palette) base.kind = pal->dense ? INDEXED_DENSE : INDEXED;
  else if (base.noisy) base.kind = SIMPLE;
  /* Photos have little to copy. Other predictors help indices only where they form gradients. */
  const int guess = palette ? pal->bits < 8 || !base.smooth : !drawing && !base.smooth;
  size_t known = 0;
  if (!high && !palette) {
    const int regular = repeats(&src, base.smooth);
    if (regular && guess) base = (Survey){.raw = 1, .cache = 11, .refine = 1, .limit = SIZE_MAX};
    if (!regular && !guess && !base.raw && width * height >= SMALL) {
      if (!skip_last_pass(&src, base, out, &known)) return 0;
      *size = known;
      if (*out) return 1;
    }
  }
  if (!high && guess) return attempt(&src, base, out, size);

  Trials trials = {.count = 0};
  list_trials(&trials, base, palette ? pal : NULL, high);
  if (!rank_trials(&src, &trials, known)) return 0;
  if (high || base.smooth) return best_trial(&src, &trials, high, out, size);
  Survey selected = trials.list[next_trial(&trials)];
  selected.refine = selected.kind != SIMPLE;
  return attempt(&src, selected, out, size);
}

#endif
