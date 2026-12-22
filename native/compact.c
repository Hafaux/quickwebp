/* Copyright 2026 Anlatan Inc.
 * Parts derived from libwebp, Copyright (c) 2010, Google Inc. (see NOTICE).
 * Modified for QuickWebP on Apple Silicon.
 * SPDX-License-Identifier: Apache-2.0 AND BSD-3-Clause */

/* Compact VP8L. Choose predictors and channel decorrelation locally,
 * group tiles by residual cost, then price color cache hits per group. */
#define COMPACT 1
#include "encoder_shared.h"
/* Only the combined cost is used for clustering. One 8x8 tile
 * contributes at most 8 bits per channel, or 2,048 in all. */
static inline unsigned energy(const uint32_t* p, int n) {
  uint8x16_t leading = vdupq_n_u8(0);
  int x = 0;
  for (; x + 4 <= n; x += 4) {
    const uint8x16_t a =
        vreinterpretq_u8_s8(vabsq_s8(vreinterpretq_s8_u32(vld1q_u32(p + x))));
    leading = vaddq_u8(leading, vclzq_u8(a));
  }
  unsigned bits = 32 * x - vaddlvq_u8(leading);
  for (; x < n; ++x)
    for (unsigned j = 0; j < 4; ++j) {
      const unsigned mag = (unsigned)abs((int)(int8_t)(p[x] >> (j * 8)));
      if (mag) bits += 32 - __builtin_clz(mag);
    }
  return bits;
}

#define KMAX 5
#define KSTEP 49152
_Static_assert(2 * KMAX <= MAX_GROUPS, "one cluster set per alpha class");
static void cluster_labels(frame* f, int tiles_y, const strip* jobs,
                           int stripes) {
  uint32_t hist[2][129] = {{0}};
  size_t size[2] = {0};
  uint8_t map[2][129];
  for (int i = 0; i < stripes; i++)
    for (int a = 0; a < 2; a++)
      for (int z = 0; z <= 128; z++) hist[a][z] += jobs[i].weights[a][z];
  for (int a = 0; a < 2; a++)
    for (int z = 0; z <= 128; z++) size[a] += hist[a][z];
  int ng = 0;
  for (int a = 0; a < 2; ++a) {
    if (!size[a]) continue;
    int k = (int)(size[a] / KSTEP) + 1;
    if (k > KMAX) k = KMAX;
    int centers[KMAX] = {0};
    unsigned mass = 0;
    int b = 0;
    for (int j = 0; j < k; ++j) {
      size_t target = size[a] * (2 * j + 1) / (2 * k);
      while (b < 128 && mass + hist[a][b] <= target) mass += hist[a][b++];
      centers[j] = b;
    }
    for (int step = 0; step < 6; ++step) {
      uint32_t n[KMAX] = {0};
      uint64_t sum[KMAX] = {0};
      int idx = 0;
      for (int z = 0; z <= 128; ++z) {
        while (idx + 1 < k && z * 2 > centers[idx] + centers[idx + 1]) idx++;
        n[idx] += hist[a][z];
        sum[idx] += (uint64_t)z * hist[a][z];
      }
      int m = 0;
      for (int j = 0; j < k; ++j)
        if (n[j]) centers[m++] = (int)((sum[j] + n[j] / 2) / n[j]);
      k = m;
    }
    int idx = 0, last = -1;
    for (int z = 0; z <= 128; ++z) {
      if (!hist[a][z]) continue;
      while (idx + 1 < k && z * 2 > centers[idx] + centers[idx + 1]) idx++;
      if (last != idx) {
        f->alpha_zero[ng++] = !a;
        last = idx;
      }
      map[a][z] = (uint8_t)(ng - 1);
    }
  }
  for (int t = 0; t < tiles_y * f->tiles_x; ++t)
    f->labels[t] = map[f->labels[t]][f->energy[t]];
  f->num_groups = ng;
}

static inline uint8x16_t local_pred(unsigned mode, uint8x16_t t, uint8x16_t l,
                                    uint8x16_t ul, uint8x16_t tr) {
  switch (mode) {
    case 3:
      return tr;
    case 4:
      return ul;
    case 1:
      return l;
    case 2:
      return t;
    case 5:
      return vhaddq_u8(vhaddq_u8(l, tr), t);
    case 6:
      return vhaddq_u8(l, ul);
    case 8:
      return vhaddq_u8(ul, t);
    case 9:
      return vhaddq_u8(t, tr);
    case 10:
      return vhaddq_u8(vhaddq_u8(l, ul), vhaddq_u8(t, tr));
    case 7:
      return vhaddq_u8(l, t);
    case 12:
      return vqaddq_u8(vqsubq_u8(l, vqsubq_u8(ul, t)), vqsubq_u8(t, ul));
    case 13: {
      const uint8x16_t a = vhaddq_u8(l, t);
      return vqaddq_u8(vqsubq_u8(a, vshrq_n_u8(vqsubq_u8(ul, a), 1)),
                       vshrq_n_u8(vqsubq_u8(a, ul), 1));
    }
    default:
      return vbslq_u8(vreinterpretq_u8_u32(vcleq_u32(sad4(l, ul), sad4(t, ul))),
                      t, l);
  }
}

static inline uint8x16_t load_sample(const uint8_t* p, uint8x16_t map) {
  const uint8x16_t v = vld1q_u8(p);
  return vsubq_u8(v, vqtbl1q_u8(v, map));
}
static inline uint8x16_t score_pixel(uint8x16_t sum, uint8x16_t px,
                                     uint8x16_t pred) {
  const uint8x16_t a =
      vreinterpretq_u8_s8(vabsq_s8(vreinterpretq_s8_u8(vsubq_u8(px, pred))));
  /* A residual of magnitude a costs bit_width(a) + (a != 0).
   * Maximizing the savings from 9 costs one fewer vector operation. */
  return vaddq_u8(sum, vsubq_u8(vclzq_u8(a), vceqzq_u8(a)));
}

static uint8_t choose_mode(const frame* f, int x0, int y0) {
  const uint8x16_t green = {1, 255, 1, 255, 5,  255, 5,  255,
                            9, 255, 9, 255, 13, 255, 13, 255};
  const uint8x16_t map = f->original ? vdupq_n_u8(255) : green;
  static const uint8_t modes[] = {1, 2, 7, 11, 12, 13, 3, 4, 5, 6, 8, 9, 10};
  enum { N = sizeof(modes) };
  const int left = x0 ? x0 : 1, top = y0 ? y0 : 1;
  int right = x0 + GROUP_TILE < f->width ? x0 + GROUP_TILE : f->width;
  int bottom = y0 + GROUP_TILE < f->height ? y0 + GROUP_TILE : f->height;
  if (right == f->width) --right;
  if (right - left < 4 || top >= bottom) return 11;
  /* Each lane sees at most 8 * 2 residuals costing at most 9 each. */
  _Static_assert(GROUP_TILE * (GROUP_TILE / 4) * 9 <= UINT8_MAX, "mode score");
  const uint8_t* first = f->rgba + (size_t)top * f->stride + 4 * left;
  const int span = right - left == 8 ? 32 : 16;
  /* Exact equality is the maximum score. Check Left and Top in
   * tie-breaking order before evaluating the other predictors. */
  for (int i = 0; i < 2; ++i) {
    const size_t step = i ? f->stride : 4;
    const uint8_t* row = first;
    for (int y = top; y < bottom; ++y) {
      if (memcmp(row, row - step, 16) ||
          (span == 32 && memcmp(row + 16, row - step + 16, 16)))
        break;
      if (y + 1 == bottom) return modes[i];
      row += f->stride;
    }
  }
  uint8x16_t score[N] = {0};
  if (right - left == GROUP_TILE) {
    const uint8_t* src = f->rgba + (size_t)(top - 1) * f->stride + 4 * left;
    uint8x16_t t = load_sample(src, map), u = load_sample(src + 16, map),
               ul = load_sample(src - 4, map);
    for (int y = top; y < bottom; ++y) {
      uint8x16_t tr = load_sample(src + 20, map);
      src += f->stride;
      uint8x16_t p = load_sample(src, map), q = load_sample(src + 16, map),
                 l = load_sample(src - 4, map);
      uint8x16_t ll = vextq_u8(p, q, 12), prev = vextq_u8(t, u, 12),
                 next = vextq_u8(t, u, 4);
#pragma clang loop unroll(full)
      for (int m = 0; m < N; ++m) {
        score[m] =
            score_pixel(score[m], p, local_pred(modes[m], t, l, ul, next));
        score[m] =
            score_pixel(score[m], q, local_pred(modes[m], u, ll, prev, tr));
      }
      t = p;
      u = q;
      ul = l;
    }
  } else {
    for (int x = left; x + 4 <= right; x += 4) {
      const uint8_t* src = f->rgba + (size_t)(top - 1) * f->stride + 4 * x;
      uint8x16_t t = load_sample(src, map), ul = load_sample(src - 4, map);
      for (int y = top; y < bottom; ++y) {
        uint8x16_t tr = load_sample(src + 4, map);
        src += f->stride;
        uint8x16_t px = load_sample(src, map), l = load_sample(src - 4, map);
#pragma clang loop unroll(full)
        for (int m = 0; m < N; ++m)
          score[m] =
              score_pixel(score[m], px, local_pred(modes[m], t, l, ul, tr));
        t = px;
        ul = l;
      }
    }
  }
  int best = 0;
  unsigned savings = 0;
#pragma clang loop unroll(full)
  for (int m = 0; m < N; ++m) {
    unsigned v = vaddlvq_u8(score[m]);
    if (v > savings) {
      savings = v;
      best = m;
    }
  }
  return modes[best];
}

static inline __attribute__((always_inline)) void residual_span(
    unsigned mode, const uint32_t* cur, const uint32_t* up, int left, int right,
    uint32_t* out) {
  if (right - left < 4) {
    /* choose_mode selects mode 11 on narrow or partial edge tiles. */
    select_row_c(cur, up, left, right, out);
    return;
  }
  for (int x = left;; x += 4) {
    if (x + 4 > right) x = right - 4;
    uint8x16_t tr = vreinterpretq_u8_u32(vld1q_u32(up + x + 1));
    uint8x16_t t = vreinterpretq_u8_u32(vld1q_u32(up + x));
    uint8x16_t l = vreinterpretq_u8_u32(vld1q_u32(cur + x - 1));
    uint8x16_t ul = vreinterpretq_u8_u32(vld1q_u32(up + x - 1));
    uint8x16_t px = vreinterpretq_u8_u32(vld1q_u32(cur + x));
    vst1q_u8((uint8_t*)(out + x), vsubq_u8(px, local_pred(mode, t, l, ul, tr)));
    if (x + 4 == right) break;
  }
}
static void mixed_row(const frame* f, const uint8_t* modes, const uint32_t* cur,
                      const uint32_t* up, uint32_t* out) {
  out[0] = sub_pixels(cur[0], up[0]);
  for (int i = 0; i < f->tiles_x; ++i) {
    int start = i ? i * GROUP_TILE : 1;
    const unsigned mode = modes[i];
    int end = (i + 1) * GROUP_TILE;
    if (end > f->width) end = f->width;
#define MODE(n)                                 \
  case n:                                       \
    residual_span(n, cur, up, start, end, out); \
    break
    switch (mode) {
      MODE(3);
      MODE(4);
      MODE(1);
      MODE(2);
      MODE(7);
      MODE(5);
      MODE(6);
      MODE(8);
      MODE(9);
      MODE(10);
      MODE(11);
      MODE(12);
      MODE(13);
    }
#undef MODE
  }
}

#define CCBITS 4
#define CCSIDE (1 << CCBITS)
#define CCGAIN 4

static inline uint8x8_t channel_cost(int8x8_t v) {
  const uint8x8_t mag = vreinterpret_u8_s8(vabs_s8(v));
  return vsub_u8(vdup_n_u8(8), vclz_u8(mag));
}
static inline int8x8_t mult_delta(int8x8_t x, int k) {
  return vshrn_n_s16(vmull_s8(x, vdup_n_s8(k)), 5);
}

/* k is a compile-time constant. Negative multipliers need ceiling
 * division before negation, including the input -128. */
static inline int8x16_t scale16(int8x16_t x, int k) {
  switch (k) {
    case 0:
      return vdupq_n_s8(0);
    case 32:
      return x;
    case -32:
      return vnegq_s8(x);
    case 16:
      return vshrq_n_s8(x, 1);
    case -16:
      return vnegq_s8(vrshrq_n_s8(x, 1));
    case 8:
      return vshrq_n_s8(x, 2);
    default: /* -8 */
      return vnegq_s8(vrshrq_n_s8(vrshrq_n_s8(x, 1), 1));
  }
}
static inline uint8x16_t leading(int8x16_t x) {
  return vclzq_u8(vreinterpretq_u8_s8(vabsq_s8(x)));
}

static uint32_t cross_tile(uint32_t* p, int w, int h, int stride) {
  static const int8_t options[] = {0, 32, -32, 16, -16, 8, -8};
  enum { NC = sizeof(options) };
  _Static_assert(CCSIDE == 16, "one vector per channel per row");
  if (w < 8) return 0;
  /* Compare leading zeros. Each lane contributes at most 16 * 8.
   * In partial tiles only the first eight samples affect the decision. */
  uint8x16_t red[NC] = {0}, blue[NC] = {0}, rblue[NC] = {0};
  for (int y = 0; y < h; ++y) {
    const int8_t* src = (const int8_t*)(p + y * stride);
    int8x16_t r, g, b;
    if (w == 16) {
      const int8x16x4_t px = vld4q_s8(src);
      b = px.val[0];
      g = px.val[1];
      r = px.val[2];
    } else {
      const int8x8x4_t px = vld4_s8(src);
      b = vcombine_s8(px.val[0], vdup_n_s8(0));
      g = vcombine_s8(px.val[1], vdup_n_s8(0));
      r = vcombine_s8(px.val[2], vdup_n_s8(0));
    }
#pragma clang loop unroll(full)
    for (int k = 0; k < NC; ++k) {
      const int8x16_t delta = scale16(g, options[k]);
      const int8x16_t rdelta = scale16(r, options[k]);
      red[k] = vaddq_u8(red[k], leading(vsubq_s8(r, delta)));
      blue[k] = vaddq_u8(blue[k], leading(vsubq_s8(b, delta)));
      rblue[k] = vaddq_u8(rblue[k], leading(vsubq_s8(b, rdelta)));
    }
  }
  int g2r = 0, g2b = 0, r2b = 0;
  int cr = (int)vaddlvq_u8(red[0]) + CCGAIN;
  int cb = (int)vaddlvq_u8(blue[0]) + CCGAIN;
#pragma clang loop unroll(full)
  for (int k = 1; k < NC; ++k) {
    int r = vaddlvq_u8(red[k]);
    int b = vaddlvq_u8(blue[k]);
    int a = vaddlvq_u8(rblue[k]);
    if (r > cr) {
      cr = r;
      g2r = options[k];
    }
    if (b > cb) {
      cb = b;
      g2b = options[k];
      r2b = 0;
    }
    if (a > cb) {
      cb = a;
      g2b = 0;
      r2b = options[k];
    }
  }
  if (!(g2r || g2b || r2b)) return 0;
  for (int y = 0; y < h; ++y) {
    int x = 0;
    for (; x + 8 <= w; x += 8) {
      int8x8x4_t px = vld4_s8((const int8_t*)(p + y * stride + x));
      const int8x8_t g = px.val[1], r = px.val[2];
      px.val[0] =
          vsub_s8(px.val[0], vadd_s8(mult_delta(g, g2b), mult_delta(r, r2b)));
      px.val[2] = vsub_s8(r, mult_delta(g, g2r));
      vst4_s8((int8_t*)(p + y * stride + x), px);
    }
    for (; x < w; ++x) {
      const uint32_t pix = p[y * stride + x];
      const int g = (int8_t)(pix >> 8), r = (int8_t)(pix >> 16);
      p[y * stride + x] = (pix & 0xff00ff00u) |
                          ((uint32_t)(uint8_t)(r - ((g * g2r) >> 5)) << 16) |
                          (uint8_t)(pix - ((g * g2b) >> 5) - ((r * r2b) >> 5));
    }
  }
  return (uint8_t)g2r | (uint32_t)(uint8_t)g2b << 8 |
         (uint32_t)(uint8_t)r2b << 16;
}
static void put_cross(wll_bw* bw, const uint32_t* v, size_t n) {
  group tmp;
  memset(tmp.counts, 0, sizeof(tmp.counts));
  for (size_t i = 0; i < n; ++i) {
    tmp.counts[(v[i] >> 8) & 255]++;
    tmp.counts[OFF_RED + ((v[i] >> 16) & 255)]++;
    tmp.counts[OFF_BLUE + (v[i] & 255)]++;
  }
  tmp.counts[OFF_ALPHA] = 1;
  wll_bw_put(bw, 0, 1);
  group_store(bw, &tmp, 0);
  for (size_t i = 0; i < n; ++i) {
    uint32_t g = tmp.packed[(v[i] >> 8) & 255];
    uint32_t r = tmp.packed[OFF_RED + ((v[i] >> 16) & 255)];
    uint32_t b = tmp.packed[OFF_BLUE + (v[i] & 255)];
    wll_bw_put(bw, g & 65535, g >> 16);
    wll_bw_put(bw, r & 65535, r >> 16);
    wll_bw_put(bw, b & 65535, b >> 16);
  }
}

static void convert_compact(const frame* f, int y, uint32_t* dst,
                            uint32_t* all) {
  const uint8_t* src = f->rgba + (size_t)y * f->stride;
  if (!f->original) {
    convert_neon(src, f->width, dst, all);
    return;
  }
  const uint8x16_t order = {2,  1, 0, 3,  6,  5,  4,  7,
                            10, 9, 8, 11, 14, 13, 12, 15};
  uint8x16_t alpha = vdupq_n_u8(255);
  int x = 0;
  for (; x + 4 <= f->width; x += 4) {
    const uint8x16_t px = vld1q_u8(src + x * 4);
    alpha = vandq_u8(alpha, px);
    vst1q_u32(dst + x, vreinterpretq_u32_u8(vqtbl1q_u8(px, order)));
  }
  if (vminvq_u32(vshrq_n_u32(vreinterpretq_u32_u8(alpha), 24)) != 255) *all = 0;
  for (; x < f->width; x++) {
    const uint8_t* p = src + x * 4;
    dst[x] = ((uint32_t)p[3] << 24) | ((uint32_t)p[0] << 16) |
             ((uint32_t)p[1] << 8) | p[2];
    *all &= dst[x] | 0x00ffffffu;
  }
}

/* Sum leading zeros over 16 vectors in a complete tile. Each lane
 * adds at most 16 * 8 so accumulation is exact in eight bits. */
/* An 8x8 tile has 2048 source bits. Accumulate leading-zero counts
 * for 16 vectors in byte lanes. Each sum is at most 16 * 8 = 128.
 * The rounded residual cost in quarter bits per pixel fits in a byte. */
_Static_assert(GROUP_TILE == 8, "cost_tile assumes eight pixels per row");
static inline unsigned cost_tile(const uint32_t* p, int width, uint32_t* any) {
  uint8x16_t leading = vdupq_n_u8(0);
  uint32x4_t combined = vdupq_n_u32(0);
#pragma clang loop unroll_count(8)
  for (int y = 0; y < GROUP_TILE; y++) {
    const uint32x4_t a = vld1q_u32(p + y * width),
                     b = vld1q_u32(p + y * width + 4);
    const uint8x16_t av =
        vreinterpretq_u8_s8(vabsq_s8(vreinterpretq_s8_u32(a)));
    const uint8x16_t bv =
        vreinterpretq_u8_s8(vabsq_s8(vreinterpretq_s8_u32(b)));
    combined = vorrq_u32(combined, vorrq_u32(a, b));
    leading = vaddq_u8(leading, vaddq_u8(vclzq_u8(av), vclzq_u8(bv)));
  }
  /* Only the zero/nonzero tests for alpha and non-green channels
   * matter, so a single maximum suffices after masking green. */
  *any = vmaxvq_u32(vandq_u32(combined, vdupq_n_u32(0xffff00ffu)));
  return (2048 - vaddlvq_u8(leading) + 8) >> 4;
}

/* Strips start on tile boundaries. The last row or column may be
 * partial, so those tiles use the bounded per-row calculation. */
static void tile_costs(const frame* f, strip* job) {
  const int width = f->width;
  uint32_t channels = 0;
  for (int y = job->y0; y < job->y1; y += GROUP_TILE) {
    const int h = job->y1 - y < GROUP_TILE ? job->y1 - y : GROUP_TILE;
    for (int x = 0; x < width; x += GROUP_TILE) {
      const int w = width - x < GROUP_TILE ? width - x : GROUP_TILE;
      const uint32_t* p = f->res + (size_t)y * width + x;
      const int tile = (y >> GROUP_BITS) * f->tiles_x + (x >> GROUP_BITS);
      uint32_t any = 0;
      unsigned bin = 0;
      if (w == GROUP_TILE && h == GROUP_TILE)
        bin = cost_tile(p, width, &any);
      else {
        unsigned total = 0;
        for (int i = 0; i < h; i++) {
          for (int q = 0; q < w; q++) any |= p[q];
          total += energy(p, w);
          if (i + 1 < h) p += width;
        }
        bin = (total * 4 + w * h / 2) / (w * h);
      }
      f->labels[tile] = (any >> 24) != 0;
      f->energy[tile] = (uint8_t)bin;
      job->weights[f->labels[tile]][bin] += w * h;
      channels |= any;
    }
  }
  job->channels = channels;
}

static void transform_strip(const frame* f, strip* job) {
  const int width = f->width;
  uint32_t *cur = job->rows, *prev = cur + width + 1;
  uint32_t alpha = ~0u, channels = 0;
  if (job->y0 > 0) convert_compact(f, job->y0 - 1, prev, &alpha);
  for (int y = job->y0; y < job->y1; ++y) {
    const size_t k = (size_t)y * width;
    convert_compact(f, y, cur, &alpha);
    uint32_t* out = f->res + k;
    if (y) prev[width] = cur[0];
    if (f->modes && !(y & (GROUP_TILE - 1))) {
      for (int i = 0; i < f->tiles_x; ++i)
        f->modes[(y >> GROUP_BITS) * f->tiles_x + i] =
            choose_mode(f, i * GROUP_TILE, y);
    }
    if (f->distant)
      memcpy(out, cur, width * 4);
    else if (f->modes && y)
      mixed_row(f, f->modes + (y >> GROUP_BITS) * f->tiles_x, cur, prev, out);
    else
      residual_row(cur, y ? prev : NULL, width, out);
    uint32_t* tmp = cur;
    cur = prev;
    prev = tmp;
  }
  if (f->cross) {
    int tiles = (width + CCSIDE - 1) >> CCBITS;
    for (int y = job->y0; y < job->y1; y += CCSIDE) {
      int h = job->y1 - y;
      if (h > CCSIDE) h = CCSIDE;
      for (int x = 0; x < width; x += CCSIDE) {
        int w = width - x;
        if (w > CCSIDE) w = CCSIDE;
        f->cross[(y >> CCBITS) * tiles + (x >> CCBITS)] =
            cross_tile(f->res + (size_t)y * width + x, w, h, width);
      }
    }
  }
  for (int y = job->y0; y < job->y1; ++y) {
    const size_t k = (size_t)y * width;
    uint32_t* out = f->res + k;
    if (!y || y > job->y0)
      masks_neon(f->res, k, k + width, width, f->eql, f->equ);
    if (f->energy) continue;
    uint8_t* row = f->labels + (size_t)(y >> GROUP_BITS) * f->tiles_x;
    for (int x = 0; x < width; x += GROUP_TILE) {
      uint32_t any = 0;
      const int end = x + GROUP_TILE < width ? x + GROUP_TILE : width;
      for (int q = x; q < end; ++q) any |= out[q];
      if (any >> 24) row[x >> GROUP_BITS] = 1;
      channels |= any;
    }
  }
  if (f->energy)
    tile_costs(f, job);
  else
    job->channels = channels;
  job->alpha = alpha;
}

/* Compare a group with and without the hits. Both options leave exactly
 * the same cache for subsequent groups, because every reconstructed pixel
 * updates the cache independently of its representation. */
/* A header consists of five prefix trees. At most GROUP_SYMBOLS raw
 * code lengths (7 bits each), plus up to five 19-entry code-length
 * trees, fit here. Repeated lengths cost at most 14 bits per run of
 * three or more. */
enum { MAX_HEADER = 4096 };
/* 96 bits allow the code-length alphabet and count for each tree. */
_Static_assert(MAX_HEADER * 8 >= GROUP_SYMBOLS * 7 + 5 * 96 + 64,
               "header guard word");
typedef struct {
  uint8_t bytes[MAX_HEADER];
  size_t bits;
} header;

static size_t code_size(group* g, header* h, int cache) {
  wll_bw bw = {.buf = h->bytes, .cap = sizeof(h->bytes)};
  group_store(&bw, g, cache);
  size_t bits = h->bits = wll_bw_bits(&bw);
  wll_bw_flush(&bw);
  for (unsigned k = 0; k < GROUP_SYMBOLS; ++k)
    bits += (size_t)(g->packed[k] >> 16) * g->counts[k];
  return bits;
}

static void append_header(wll_bw* bw, const header* h) {
  size_t i = 0;
  for (; i + 32 <= h->bits; i += 32) {
    uint32_t v;
    memcpy(&v, h->bytes + (i >> 3), 4);
    wll_bw_put(bw, v, 32);
  }
  for (; i < h->bits; i += 8)
    wll_bw_put(bw, h->bytes[i >> 3], h->bits - i < 8 ? (int)(h->bits - i) : 8);
}

static void add_saved(group* table) {
  for (int s = 0; s < 256; ++s) {
    table->counts[s] += table->saved[s];
    table->counts[OFF_RED + s] += table->saved[256 + s];
    table->counts[OFF_BLUE + s] += table->saved[512 + s];
    table->counts[OFF_ALPHA + s] += table->saved[768 + s];
  }
  memset(table->counts + OFF_CACHE, 0, CACHE_SIZE * 4);
}

static void choose_cache(frame* f, strip* jobs, int parts, int g, header* out) {
  group* table = f->tables + g;
  if (parts > 1)
    for (int i = 0; i < parts; ++i) {
      for (int s = 0; s < GROUP_SYMBOLS; ++s)
        table->counts[s] += jobs[i].hist[g].counts[s];
      for (int s = 0; s < 1024; ++s)
        table->saved[s] += jobs[i].hist[g].saved[s];
    }
  /* When the only varying residual is green, a cache hit would merely
   * replace a single Huffman symbol with another one. */
  if (f->mono) {
    code_size(table, out, 0);
    return;
  }
  /* Known-zero alpha only needs one count. The literal and saved
   * green histograms already contain the two required totals. */
  if (f->alpha_zero[g]) {
    uint32_t all = 0, cached = 0;
    for (int s = 0; s < 256; ++s) {
      all += table->counts[s];
      cached += table->saved[s];
    }
    table->counts[OFF_ALPHA] = all;
    table->saved[768] = cached;
  }
  uint32_t hits = 0;
  for (int s = 0; s < CACHE_SIZE; ++s) hits += table->counts[OFF_CACHE + s];
  if (hits) {
    group plain;
    header other;
    memcpy(plain.counts, table->counts, sizeof(plain.counts));
    memcpy(plain.saved, table->saved, sizeof(plain.saved));
    add_saved(&plain);
    if (code_size(table, out, 1) < code_size(&plain, &other, 1)) {
      table->cached = 1;
    } else {
      add_saved(table);
      if (parts > 1)
        for (int i = 0; i < parts; ++i) add_saved(jobs[i].hist + g);
      memcpy(table->packed, plain.packed, sizeof(plain.packed));
      out->bits = other.bits;
      memcpy(out->bytes, other.bytes, (other.bits + 7) >> 3);
    }
  } else
    code_size(table, out, 1);
}

/* Look for recurring two-pixel patterns with distinct endpoints and sharp
 * steps. On tiled art, varying predictors can break long exact matches.
 * This only selects the parser. Hashes never authorize an actual copy. */
static int repeated_edges(const uint8_t* src, size_t stride, int width,
                          int height) {
  if (width < 8 || (size_t)width * height < 32768) return 0;
  const size_t span = width - 3, n = span * height;
  uint64_t recent[4096] = {0};
  uint32_t rnd = 0x5E3779B9u;
  unsigned active = 0, large = 0, hits = 0;
  for (unsigned k = 0; k < 1024; ++k) {
    rnd = 1664525u * rnd + 1013904223u;
    size_t start = n * k / 1024;
    size_t pos = start + ((rnd * (n * (k + 1) / 1024 - start)) >> 32);
    const uint8_t* p = src + (pos / span) * stride + 4 * (pos % span);
    uint64_t pair;
    memcpy(&pair, p, 8);
    const uint32_t lo = (uint32_t)pair, hi = (uint32_t)(pair >> 32);
    if (lo != hi) {
      unsigned key = ((lo * 0x9e3779b1u + hi) * 0x1e35a7bdu) >> 20;
      hits += recent[key] == pair;
      recent[key] = pair;
      const uint8x8_t pixels = vreinterpret_u8_u64(vcreate_u64(pair));
      large += vmaxv_u8(vabd_u8(pixels, vext_u8(pixels, pixels, 4))) >= 4;
      ++active;
    }
    if (k == 127 && active >= 32 && (!hits || large * 2 < active)) return 0;
  }
  return active <= 512 && hits >= 6 && hits * 6 >= active &&
         large * 3 >= active * 2;
}

int wll_encode_compact(wll_bw* bw, const uint8_t* rgba, size_t stride,
                       int width, int height, wll_mem* mem, int* alpha_used,
                       int workers) {
  WLL_TIMER_START(timer);
  const size_t n = (size_t)width * height;
  const int tiles_x = wll_subsample_size(width, GROUP_BITS);
  const int tiles_y = wll_subsample_size(height, GROUP_BITS);
  const size_t tiles = (size_t)tiles_x * tiles_y;
  const size_t words = n / 64 + 2;
  const int distant = repeated_edges(rgba, stride, width, height);
  const int adaptive = !distant && n >= 16384;
  int parts = (int)(n / (distant ? 65536 : 32768));
  if (parts > MAX_WORKERS) parts = MAX_WORKERS;
  if (parts < 1) parts = 1;
  int ccy = (height + CCSIDE - 1) >> CCBITS;
  int ccx = (width + CCSIDE - 1) >> CCBITS;
  int stripes = parts < ccy ? parts : ccy;
  if (width < 64) stripes = 1;
  int ok = 0;
  strip storage[MAX_WORKERS] = {0};
  strip* jobs = storage;
  uint32_t* rows = wll_mem_alloc(mem, 2 * (size_t)(width + 1) * stripes * 4);
  uint32_t* res = wll_mem_alloc(mem, n * 4);
  uint8_t* labels = wll_mem_calloc(mem, tiles, 1);
  uint16_t* hits = wll_mem_alloc(mem, n * sizeof(uint16_t));
  uint8_t* modes = adaptive ? wll_mem_alloc(mem, tiles) : NULL;
  uint32_t* cc = NULL;
  int need_cross = 0, original = 0;
  if (adaptive) {
    /* Estimate the bit cost of red and blue residuals separately. If
     * green carries most of the detail, a separate per-tile color map
     * rarely recovers its own overhead. */
    int saved = 0;
    unsigned count = 0, red_cost = 0, blue_cost = 0, green_cost = 0;
    for (int y = 0; y < height; y += 13) {
      const uint8_t* p = rgba + y * stride;
      for (int x = 1; x + 8 <= width; x += 61) {
        const uint8x8x4_t a = vld4_u8(p + x * 4);
        const uint8x8x4_t b = vld4_u8(p + x * 4 - 4);
        const uint8x8_t g = vsub_u8(a.val[1], b.val[1]);
        const uint8x8_t r = vsub_u8(vsub_u8(a.val[0], b.val[0]), g);
        const uint8x8_t z = vsub_u8(vsub_u8(a.val[2], b.val[2]), g);
        red_cost += vaddlv_u8(channel_cost(vreinterpret_s8_u8(r)));
        blue_cost += vaddlv_u8(channel_cost(vreinterpret_s8_u8(z)));
        green_cost += vaddlv_u8(channel_cost(vreinterpret_s8_u8(g)));
        /* Count the additional zero deltas obtained from subtracting
         * green. Equal adjacent pixels cancel out of both totals. */
        const uint8x8_t raw_zeros =
            vadd_u8(vceq_u8(a.val[0], b.val[0]), vceq_u8(a.val[2], b.val[2]));
        const uint8x8_t sg_zeros = vadd_u8(vceqz_u8(r), vceqz_u8(z));
        saved += vaddlv_s8(vreinterpret_s8_u8(vsub_u8(raw_zeros, sg_zeros)));
        const uint8x8_t change = vorr_u8(vorr_u8(r, z), g);
        count += vaddlv_u8(vmin_u8(change, vdup_n_u8(1)));
      }
    }
    const unsigned both = red_cost + blue_cost;
    need_cross = count && both >= 2 * count &&
                 (both * 10 >= green_cost * 11 || red_cost * 2 >= 3 * count ||
                  blue_cost * 2 >= 3 * count);
    /* Subtracting green should increase the number of zero deltas.
     * When it does little, let the per-tile color transforms decide. */
    original = need_cross && count >= 32 && saved * 8 <= (int)count;
    if (need_cross) cc = wll_mem_alloc(mem, ccx * ccy * 4);
  }
  uint8_t* features = adaptive ? wll_mem_alloc(mem, tiles) : NULL;
  copy* copies = wll_mem_alloc(mem, (n / MIN_COPY + 1) * sizeof(copy));
  uint64_t* masks = wll_mem_calloc(mem, 3 * words, sizeof(uint64_t));
  group* hist = NULL;
  if (!rows || !res || !labels || !copies || !masks) goto done;
  if (!hits || (need_cross && !cc) || (adaptive && (!features || !modes)))
    goto done;
  frame pic = {.original = original,
               .cross = cc,
               .distant = distant,
               .hits = hits,
               .modes = modes,
               .energy = features,
               .width = width,
               .height = height,
               .workers = workers,
               .tiles_x = tiles_x,
               .rgba = rgba,
               .stride = stride,
               .res = res,
               .labels = labels,
               .eql = masks,
               .equ = masks + words,
               .cand = masks + 2 * words};
  frame* f = &pic;
  if (!original) {
    wll_bw_put(bw, 1, 1);
    wll_bw_put(bw, SUBTRACT_GREEN_TRANSFORM, 2);
  }
  if (!distant) {
    wll_bw_put(bw, 1, 1);
    wll_bw_put(bw, PREDICTOR_TRANSFORM, 2);
  }
  for (int i = 0; i < stripes; ++i) {
    jobs[i].rows = rows + 2 * (size_t)i * (width + 1);
    jobs[i].y0 = (ccy * i / stripes) * CCSIDE;
    jobs[i].y1 = i + 1 < stripes ? (ccy * (i + 1) / stripes) * CCSIDE : height;
  }
  run_jobs(stripes, workers, ^(size_t i) {
    transform_strip(f, jobs + i);
  });
  finish_masks(f, jobs, stripes, alpha_used);
  if (modes) {
    group scratch;
    wll_bw_put(bw, GROUP_BITS - MIN_TRANSFORM_BITS, 3);
    put_group_image(bw, &scratch, modes, tiles, f->tiles_x);
  } else if (!distant) {
    wll_bw_put(bw, PRED_BITS - MIN_TRANSFORM_BITS, 3);
    put_constant_green_image(bw, WLL_PRED_SELECT);
  }
  if (cc) {
    int any = 0;
    for (int i = 0; i < ccx * ccy; ++i) any |= cc[i];
    if (any) {
      wll_bw_put(bw, 1, 1);
      wll_bw_put(bw, 1, 2);
      wll_bw_put(bw, CCBITS - MIN_TRANSFORM_BITS, 3);
      put_cross(bw, cc, ccx * ccy);
    }
  }
  wll_bw_put(bw, 0, 1);
  if (f->energy)
    cluster_labels(f, tiles_y, jobs, stripes);
  else
    alpha_groups(f, tiles);
  WLL_TIMER_LAP(timer, WLL_T_F_RESIDUAL);

  for (int d = 0; d < 2; ++d)
    wll_prefix_encode(wll_distance_to_plane_code(width, d ? width : 1),
                      f->dist_sym + d, f->dist_nbits + d, f->dist_extra + d);
  copy_candidates(f->eql, f->equ, n / 64 + 1, f->cand);
  WLL_TIMER_LAP(timer, WLL_T_F_MASKS);
  const int ng = f->num_groups;
  hist = wll_mem_calloc(mem, (parts + (parts > 1)) * ng, sizeof(group));
  if (!hist) goto done;
  f->tables = parts == 1 ? hist : hist + parts * ng;
  prepare_strips(f, jobs, parts, hist, copies, n);
  WLL_TIMER_LAP(timer, WLL_T_F_RLE);
  header cache_headers[MAX_GROUPS];
  header* headers = cache_headers;
  run_jobs(ng, workers, ^(size_t g) {
    choose_cache(f, jobs, parts, (int)g, headers + g);
  });
  int cache_used = 0;
  for (int g = 0; g < ng; ++g) cache_used |= f->tables[g].cached;
  wll_bw_put(bw, cache_used, 1);
  if (cache_used) wll_bw_put(bw, CACHE_BITS, 4);
  write_group_ids(bw, f, tiles);
  for (int g = 0; g < ng; ++g) {
    group* table = f->tables + g;
    if (cache_used || f->mono)
      append_header(bw, headers + g);
    else
      group_store(bw, table, 0);
  }
  WLL_TIMER_LAP(timer, WLL_T_F_HISTO);
  ok = emit_strips(bw, f, jobs, parts);
  WLL_TIMER_LAP(timer, WLL_T_F_EMIT);
done:
  wll_mem_free(mem, hist);
  wll_mem_free(mem, masks);
  wll_mem_free(mem, copies);
  wll_mem_free(mem, modes);
  wll_mem_free(mem, cc);
  wll_mem_free(mem, features);
  wll_mem_free(mem, hits);
  wll_mem_free(mem, labels);
  wll_mem_free(mem, res);
  wll_mem_free(mem, rows);
  return ok;
}
