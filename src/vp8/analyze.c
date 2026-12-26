/* SPDX-License-Identifier: Apache-2.0 */

/* Reproduces the decisions of libwebp method 0 at its default settings, down to
 * its constants and rounding, so files look the same. tests/native/analyze.c
 * compares them with recorded answers of libwebp. The code is our own, but
 * was written with knowledge of libwebp. See docs/origins.md.
 *
 * Every macroblock gets a chroma activity from 0 (flat) to 255. Four groups are
 * formed by clustering these values. Busy groups are quantized more coarsely
 * and filtered more strongly, because errors are harder to see there. */
#include "vp8/analyze.h"

#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "core/parallel.h"
#include "vp8/analyze_chroma.h"
#include "vp8/tables.h"

enum {
  GROUPS = 4,
  SHAPING = 50, /* percent of the strongest quantizer variation */
  FILTER = 60,  /* percent of the strongest loop filter */
  ROWS = 4,     /* macroblock rows claimed by a worker at a time */
  UNIT = 512    /* macroblocks that repay another worker */
};

typedef struct {
  const uint8_t *y, *u, *v;
  int width, height, columns, rows;
  int flatness; /* 0 selects 4x4 prediction everywhere */
  qw_choice *blocks;
} picture;

typedef struct {
  uint64_t activity;
  uint32_t histogram[256];
} tally;

/* A copy of a cut-off tile, continued with its last column and row. */
static __attribute__((noinline)) void extend(const uint8_t *src, size_t pitch,
                                             int w, int h, int size,
                                             uint8_t *out) {
  for (int y = 0; y < h; ++y, out += size) {
    const uint8_t *row = src + (size_t)y * pitch;
    memcpy(out, row, w);
    if (w < size) memset(out + w, row[w - 1], size - w);
  }
  for (int y = h; y < size; ++y, out += size)
    memcpy(out, out - size, size);
}

/* Compare a multiple of the summed squares of the sixteen 4x4 sums with the
 * square of their total. At 16 the two are equal for a flat block and texture
 * raises the first. Products wrap at 32 bits as in the reference encoder. This
 * matters only at quality 100, where 17 times the squares of a nearly white
 * block overflow and select 16x16 prediction. */
static int textured(const uint8_t *src, size_t pitch, int flatness) {
  uint16x8_t half[4];
  for (int i = 0; i < 4; ++i) {
    half[i] = vpaddlq_u8(vld1q_u8(src));
    for (int j = 1; j < 4; ++j)
      half[i] = vpadalq_u8(half[i], vld1q_u8(src + j * pitch));
    src += 4 * pitch;
  }
  const uint16x8_t a = vpaddq_u16(half[0], half[1]);
  const uint16x8_t b = vpaddq_u16(half[2], half[3]);
  uint32x4_t squares = vmull_u16(vget_low_u16(a), vget_low_u16(a));
  squares = vmlal_u16(squares, vget_high_u16(a), vget_high_u16(a));
  squares = vmlal_u16(squares, vget_low_u16(b), vget_low_u16(b));
  squares = vmlal_u16(squares, vget_high_u16(b), vget_high_u16(b));
  const uint32_t sum = vaddlvq_u16(a) + vaddlvq_u16(b);
  return (uint32_t)flatness * vaddvq_u32(squares) >= sum * sum;
}

static inline void load_tile(const uint8_t *src, size_t pitch, qw_tile *tile) {
  for (int i = 0; i < 8; ++i) tile->row[i] = vld1_u8(src + i * pitch);
}

/* Analyze one row. The activity is parked in `seg` until groups exist. */
static void analyze_row(const picture *p, int row, tally *total) {
  const size_t pitch = p->width, half = (p->width + 1) / 2;
  const int chroma_height = (p->height + 1) / 2;
  const uint8_t *y = p->y + 16 * row * pitch;
  const uint8_t *plane[2] = {p->u + 8 * row * half, p->v + 8 * row * half};
  const int tall = p->height - 16 * row >= 16;
  qw_choice *out = p->blocks + (size_t)row * p->columns;
  uint8x8_t left[2] = {vdup_n_u8(129), vdup_n_u8(129)};
  int corner[2] = {row ? 129 : 127, row ? 129 : 127};

  for (int x = 0; x < p->columns; ++x) {
    const int whole = tall && p->width - 16 * x >= 16;
    uint8x16_t dc[8], tm[8];
    int used = 0;
    for (int c = 0; c < 2; ++c) {
      const uint8_t *src = plane[c] + 8 * x;
      size_t step = half;
      uint8x8_t above = vdup_n_u8(127);
      uint8_t edge[64];
      qw_tile tile;
      if (whole) {
        if (row) above = vld1_u8(src - half);
      } else {
        const int w = qw_min(8, (int)half - 8 * x);
        const int h = qw_min(8, chroma_height - 8 * row);
        if (row) {
          memcpy(edge, src - half, w);
          memset(edge + w, edge[w - 1], 8 - w);
          above = vld1_u8(edge);
        }
        extend(src, half, w, h, 8, edge);
        src = edge;
        step = 8;
      }
      load_tile(src, step, &tile);
      /* A match leaves both the shared corner and left column unchanged. */
      if (qw_matches(&tile, above, left[c], corner[c])) continue;
      qw_residuals(&tile, above, left[c], corner[c], row > 0, x > 0, dc + used,
                   tm + used);
      used += 4;
      corner[c] = vget_lane_u8(above, 7);
      left[c] = qw_last_column(&tile);
    }
    /* Only the counts matter, so either plane can occupy the first half.
     * A skipped plane contributes 64 zeros to both histograms. */
    if (used == 4) {
      memset(dc + 4, 0, 4 * sizeof(*dc));
      memset(tm + 4, 0, 4 * sizeof(*tm));
    }
    const int s = used ? qw_spread(dc) : 0;
    const int t = used ? qw_spread(tm) : 0;
    /* The worse prediction measures activity. The better one is used. */
    const int spread = qw_max(s, t);
    const int level = 255 - qw_min(255, (spread + 2) >> 2);
    int small = 1;
    if (p->flatness) {
      const uint8_t *src = y + 16 * x;
      uint8_t edge[256];
      if (whole) {
        small = textured(src, pitch, p->flatness);
      } else {
        extend(src, pitch, qw_min(16, p->width - 16 * x),
               qw_min(16, p->height - 16 * row), 16, edge);
        small = textured(edge, 16, p->flatness);
      }
    }
    out[x] = (qw_choice){(uint8_t)level, (uint8_t)small, t < s};
    total->activity += spread;
    ++total->histogram[level];
  }
}

typedef struct {
  const picture *image;
  tally *parts;
  atomic_int next;
} crew;

static void work(void *context, size_t job) {
  crew *c = context;
  const int rows = c->image->rows;
  int row;
  while ((row = atomic_fetch_add_explicit(&c->next, ROWS,
                                          memory_order_relaxed)) < rows)
    for (int end = qw_min(row + ROWS, rows); row < end; ++row)
      analyze_row(c->image, row, &c->parts[job]);
}

/* One-dimensional k-means. `group` maps a level to its cluster. Unused
 * clusters keep their starting centre. Returns the mean of the centres
 * weighted by population. */
static int cluster(const uint32_t histogram[256], int centre[GROUPS],
                   uint8_t group[256]) {
  int low = 0, high = 255, mean = 0;
  while (low < 255 && !histogram[low]) ++low;
  while (high > low && !histogram[high]) --high;
  for (int i = 0; i < GROUPS; ++i)
    centre[i] = low + (2 * i + 1) * (high - low) / (2 * GROUPS);
  for (int pass = 0; pass < 6; ++pass) {
    uint64_t sum[GROUPS] = {0}, count[GROUPS] = {0}, all = 0, blocks = 0;
    for (int v = low, best = 0; v <= high; ++v) {
      /* Step only to a strictly closer centre. When few levels are in use,
       * some centres coincide and this decides which of them stay empty. */
      while (best + 1 < GROUPS &&
             abs(v - centre[best + 1]) < abs(v - centre[best]))
        ++best;
      if (!histogram[v]) continue;
      group[v] = (uint8_t)best;
      sum[best] += (uint64_t)v * histogram[v];
      count[best] += histogram[v];
    }
    int moved = 0;
    for (int i = 0; i < GROUPS; ++i) {
      if (!count[i]) continue;
      const int next = (int)((sum[i] + count[i] / 2) / count[i]);
      moved += abs(next - centre[i]);
      centre[i] = next;
      all += next * count[i];
      blocks += count[i];
    }
    mean = (int)((all + blocks / 2) / blocks);
    if (moved < 5) break;
  }
  return mean;
}

static int clamp(int v, int low, int high) {
  return qw_max(low, qw_min(v, high));
}

/* Quantizer index and filter level of one group. `bias` in [-127, 127] is
 * negative for busy groups, `calm` in [0, 255] is zero for the busiest. */
static void tune(int quality, int bias, int calm, int *q, int *filter) {
  /* The step index falls with the cube root of `linear`, whose slope triples
   * above quality 75. Shaping bends the exponent. No quality and bias come
   * within 1e-5 of a rounding step, so any math library gives the same q. */
  const double linear =
      quality < 75 ? quality / 150. : (2 * quality - 100) / 100.;
  const double power = (1 - .009 * SHAPING * bias / 128) / 3;
  *q = clamp((int)(127 * (1 - pow(linear, power))), 0, 127);
  const int level =
      5 * FILTER * qw_min(qw_qac[*q] >> 2, 63) / (256 + calm);
  *filter = level < 2 ? 0 : qw_min(level, 63);
}

/* The probability of a zero in the segment tree of RFC 6386 section 9.3. */
static uint64_t branch(uint64_t zeros, uint64_t ones) {
  const uint64_t all = zeros + ones;
  return all ? (255 * zeros + all / 2) / all : 255;
}

/* Choose the frame's settings and rewrite `group` to skip repeated groups. */
static void configure(const tally *total, uint64_t blocks, int quality,
                      qw_settings *s, uint8_t group[256]) {
  int centre[GROUPS], alias[GROUPS], q[GROUPS], filter[GROUPS];
  const int mean = cluster(total->histogram, centre, group);
  int low = centre[0], high = centre[0];
  for (int i = 1; i < GROUPS; ++i) {
    low = qw_min(low, centre[i]);
    high = qw_max(high, centre[i]);
  }
  const int range = qw_max(1, high - low);
  memset(s, 0, sizeof *s);
  for (int i = 0; i < GROUPS; ++i) {
    tune(quality, clamp(255 * (centre[i] - mean) / range, -127, 127),
         255 * (centre[i] - low) / range, &q[i], &filter[i]);
    int j = 0;
    while (j < s->groups && (s->q[j] != q[i] || s->filter[j] != filter[i])) ++j;
    if (j == s->groups) {
      s->q[j] = q[i];
      s->filter[j] = filter[i];
      ++s->groups;
    }
    alias[i] = j;
  }
  for (int i = s->groups; i < GROUPS; ++i) {
    s->q[i] = s->q[s->groups - 1];
    s->filter[i] = s->filter[s->groups - 1];
  }
  uint64_t n[GROUPS] = {0};
  for (int i = 0; i < 256; ++i) {
    if (!total->histogram[i]) continue;
    group[i] = (uint8_t)alias[group[i]];
    n[group[i]] += total->histogram[i];
  }
  /* A stray block in a large frame cannot move any probability from its
   * default. The map is then left out, which puts every block in group 0. */
  if (branch(n[0] + n[1], n[2] + n[3]) == 255 && branch(n[0], n[1]) == 255 &&
      branch(n[2], n[3]) == 255)
    memset(group, 0, 256);
  /* Chroma AC follows the mean activity in steps of seven around 64. */
  const int activity = (int)(total->activity / blocks);
  s->uvac = clamp((activity - 64) / 7 * SHAPING / 100, -4, 6);
  s->uvdc = -4 * SHAPING / 100;
}

qw_status qw_analyze(qw_workspace *mem, int workers, const uint8_t *y,
                      const uint8_t *u, const uint8_t *v, int width, int height,
                      int quality, qw_settings *settings, qw_choice *blocks) {
  if (!y || !u || !v || !settings || !blocks || width < 1 || height < 1 ||
      width > QW_LOSSY_MAX_DIMENSION || height > QW_LOSSY_MAX_DIMENSION ||
      quality < 0 || quality > 100)
    return QW_ERR_INVALID_ARG;
  const int columns = (width + 15) / 16, rows = (height + 15) / 16;
  const picture p = {y, u, v, width, height, columns, rows,
                     quality < 89 || quality > 99 ? 8 + 9 * quality / 100 : 0,
                     blocks};
  const int count = columns * rows;
  int jobs = qw_min(qw_workers(workers, count, UNIT), QW_MAX_WORKERS);
  jobs = qw_min(jobs, (rows + ROWS - 1) / ROWS);

  tally *parts = qw_scratch_zero(mem, jobs, sizeof *parts);
  if (!parts) return QW_ERR_OUT_OF_MEMORY;
  crew c = {&p, parts, 0};
  qw_parallel(jobs, &c, work);
  for (int i = 1; i < jobs; ++i) {
    parts->activity += parts[i].activity;
    for (int j = 0; j < 256; ++j) parts->histogram[j] += parts[i].histogram[j];
  }
  uint8_t group[256] = {0};
  configure(parts, count, quality, settings, group);
  qw_drop(mem, parts);
  for (int i = 0; i < count; ++i) blocks[i].seg = group[blocks[i].seg];
  return QW_OK;
}
