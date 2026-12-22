/* Copyright 2026 Anlatan Inc.
 * Parts derived from libwebp, Copyright (c) 2010, Google Inc. (see NOTICE).
 * Modified for QuickWebP on Apple Silicon.
 * SPDX-License-Identifier: Apache-2.0 AND BSD-3-Clause */

/* WLL Fast compatible. Keep every search decision and bit identical
 * across worker counts. */
#define COMPACT 0
#include "encoder_shared.h"
/* A zero left and upper-left sentinel forces Select to choose the
 * upper pixel in column zero. Adjacent vectors carry both left edges. */
typedef struct {
  uint8x16_t top, current, opaque;
} select_edges;

static inline uint32x4_t convert_select_four(const uint8_t* src,
                                             const uint32_t* up, uint32_t* cur,
                                             uint32_t* out,
                                             select_edges* edges) {
  const uint8x16_t green = {1, 255, 1, 255, 5,  255, 5,  255,
                            9, 255, 9, 255, 13, 255, 13, 255};
  const uint8x16_t input = vld1q_u8(src);
  const uint8x16_t p = vsubq_u8(input, vqtbl1q_u8(input, green));
  const uint8x16_t t = vreinterpretq_u8_u32(vld1q_u32(up));
  const uint8x16_t l = vextq_u8(edges->current, p, 12);
  const uint8x16_t tl = vextq_u8(edges->top, t, 12);
  const uint8x16_t choice =
      vreinterpretq_u8_u32(vcleq_u32(sad4(l, tl), sad4(t, tl)));
  const uint32x4_t residual =
      vreinterpretq_u32_u8(vsubq_u8(p, vbslq_u8(choice, t, l)));
  vst1q_u32(cur, vreinterpretq_u32_u8(p));
  vst1q_u32(out, residual);
  edges->opaque = vandq_u8(edges->opaque, input);
  edges->current = p;
  edges->top = t;
  return residual;
}

static void converted_row(const uint8_t* src, const uint32_t* up, int w,
                          uint32_t* cur, uint32_t* out, uint32_t* alpha,
                          uint32_t* channels, uint8_t* labels) {
  select_edges edges = {vdupq_n_u8(0), vdupq_n_u8(0), vdupq_n_u8(255)};
  uint32x4_t all = vdupq_n_u32(0);
  int x = 0;
  for (; x + GROUP_TILE <= w; x += GROUP_TILE) {
    uint32x4_t any = vdupq_n_u32(0);
#pragma clang loop unroll(full)
    for (int lane = 0; lane < GROUP_TILE; lane += 4) {
      const int i = x + lane;
      any = vorrq_u32(any, convert_select_four(src + 4 * i, up + i, cur + i,
                                               out + i, &edges));
    }
    if (vmaxvq_u32(any) >> 24) labels[x >> GROUP_BITS] = 1;
    all = vorrq_u32(all, any);
  }
  /* Only the zero/nonzero property of the non-green lanes is needed. */
  *channels |= vmaxvq_u32(vandq_u32(all, vdupq_n_u32(0xffff00ff)));
  const int base = x;
#pragma clang loop unroll_count(4)
  for (; x + 4 <= w; x += 4)
    convert_select_four(src + 4 * x, up + x, cur + x, out + x, &edges);
  if (vminvq_u32(vreinterpretq_u32_u8(edges.opaque)) < 0xff000000u) *alpha = 0;
  if (x < w) {
    convert_row_c(src + x * 4, w - x, cur + x, alpha);
    if (!x) out[x++] = sub_pixels(cur[0], up[0]);
    select_row_c(cur, up, x, w, out);
  }
  if (base < w) {
    uint32_t any = 0;
    for (int j = base; j < w; ++j) any |= out[j];
    if (any >> 24) labels[base >> GROUP_BITS] = 1;
    *channels |= any;
  }
}

static void transform_strip(const frame* f, strip* job) {
  const int width = f->width;
  uint32_t *cur = job->rows, *prev = cur + width;
  uint32_t alpha = ~0u, channels = 0;
  if (job->y0 > 0)
    convert_neon(f->rgba + (size_t)(job->y0 - 1) * f->stride, width, prev,
                 &alpha);
  for (int y = job->y0; y < job->y1; ++y) {
    const size_t k = (size_t)y * width;
    uint32_t* out = f->res + k;
    uint8_t* row = f->labels + (size_t)(y >> GROUP_BITS) * f->tiles_x;
    if (!y) {
      convert_neon(f->rgba, width, cur, &alpha);
      residual_row(cur, NULL, width, out);
      for (int x = 0; x < width; x += GROUP_TILE) {
        const int end = x + GROUP_TILE < width ? x + GROUP_TILE : width;
        uint32_t any = 0;
        for (int q = x; q < end; ++q) any |= out[q];
        if (any >> 24) row[x >> GROUP_BITS] = 1;
        channels |= any;
      }
    } else {
      converted_row(f->rgba + (size_t)y * f->stride, prev, width, cur, out,
                    &alpha, &channels, row);
    }
    if (!y || y > job->y0)
      masks_neon(f->res, k, k + width, width, f->eql, f->equ);
    uint32_t* tmp = cur;
    cur = prev;
    prev = tmp;
  }
  job->channels = channels;
  job->alpha = alpha;
}

/* A solid image has an arbitrary first residual and zero thereafter.
 * All full matches then have distance one. An upper match can never be
 * longer. Only the initial and at most three trailing literals are read. */
static void fill_solid(frame* f, size_t n, int* alpha_used) {
  uint32_t alpha = ~0u;
  convert_row_c(f->rgba, 1, f->res, &alpha);
  f->res[0] = sub_pixels(f->res[0], 0xff000000u);
  f->res[1] = 0;
  memset(f->res + n - 3, 0, 3 * sizeof(uint32_t));
  f->labels[0] = (f->res[0] >> 24) != 0;
  f->mono = (f->res[0] & 0xffff00ffu) == 0;
  *alpha_used = (alpha >> 24) != 255;
  memset(f->eql, 255, (n >> 6) * sizeof(uint64_t));
  f->eql[n >> 6] = (1ull << (n & 63)) - 1;
  f->eql[0] &= ~(f->res[0] ? 3ull : 1ull);
}
int wll_encode_fast(wll_bw* bw, const uint8_t* rgba, size_t stride, int width,
                    int height, wll_mem* mem, int* alpha_used, int workers,
                    int solid) {
  WLL_TIMER_START(timer);
  const size_t n = (size_t)width * height;
  const int tiles_x = wll_subsample_size(width, GROUP_BITS);
  const int tiles_y = wll_subsample_size(height, GROUP_BITS);
  const size_t tiles = (size_t)tiles_x * tiles_y;
  const size_t words = n / 64 + 2;
  int parts = (int)(n / 24576);
  if (solid) parts = 1;
  if (parts > workers) parts = workers;
  if (parts < 1) parts = 1;
  int stripes = parts < tiles_y ? parts : tiles_y;
  if (width < 64) stripes = 1;
  int ok = 0;
  strip storage[MAX_WORKERS] = {0};
  strip* jobs = storage;
  uint32_t* rows = wll_mem_alloc(mem, 2 * (size_t)width * stripes * 4);
  uint32_t* res = wll_mem_alloc(mem, n * 4);
  uint8_t* labels = wll_mem_calloc(mem, tiles, 1);
  copy* copies = wll_mem_alloc(mem, (n / MIN_COPY + 1) * sizeof(copy));
  uint64_t* masks = wll_mem_calloc(mem, 3 * words, sizeof(uint64_t));
  group* hist = NULL;
  uint32_t* rb = NULL;
  if (!rows || !res || !labels || !copies || !masks) goto done;
  frame pic = {.width = width,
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
  wll_bw_put(bw, 1, 1);
  wll_bw_put(bw, SUBTRACT_GREEN_TRANSFORM, 2);
  wll_bw_put(bw, 1, 1);
  wll_bw_put(bw, PREDICTOR_TRANSFORM, 2);
  wll_bw_put(bw, PRED_BITS - MIN_TRANSFORM_BITS, 3);
  put_constant_green_image(bw, WLL_PRED_SELECT);
  wll_bw_put(bw, 0, 1);

  for (int i = 0; i < stripes; ++i) {
    jobs[i].rows = rows + 2 * (size_t)i * width;
    jobs[i].y0 = (tiles_y * i / stripes) * GROUP_TILE;
    jobs[i].y1 =
        i + 1 < stripes ? (tiles_y * (i + 1) / stripes) * GROUP_TILE : height;
  }
  if (solid)
    fill_solid(f, n, alpha_used);
  else {
    run_jobs(stripes, workers, ^(size_t i) {
      transform_strip(f, jobs + i);
    });
    finish_masks(f, jobs, stripes, alpha_used);
  }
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
  if (!solid && !f->mono && n >= 131072u * parts) {
    rb = wll_mem_calloc(mem, ng * 65536, sizeof(uint32_t));
    if (!rb) goto done;
    for (int g = 0; g < ng; g++) f->tables[g].red_blue = rb + 65536 * g;
  }
  prepare_strips(f, jobs, parts, hist, copies, n);
  if (parts > 1) {
    for (int i = 0; i < parts; ++i)
      for (int g = 0; g < ng; ++g)
        for (int s = 0; s < GROUP_SYMBOLS; ++s)
          f->tables[g].counts[s] += jobs[i].hist[g].counts[s];
  }
  WLL_TIMER_LAP(timer, WLL_T_F_RLE);

  wll_bw_put(bw, 0, 1);
  write_group_ids(bw, f, tiles);
  for (int g = 0; g < ng; ++g) {
    group* table = f->tables + g;
    group_store(bw, table, 0);
    uint32_t literals = 0;
    for (int v = 0; v < 256; ++v) literals += table->counts[OFF_GREEN + v];
    if (table->red_blue && f->alpha_zero[g] && literals >= 65536) {
      rb_codes(table->packed, table->red_blue);
      table->rb_coded = 1;
    }
  }
  WLL_TIMER_LAP(timer, WLL_T_F_HISTO);
  ok = emit_strips(bw, f, jobs, parts);
  WLL_TIMER_LAP(timer, WLL_T_F_EMIT);
done:
  wll_mem_free(mem, rb);
  wll_mem_free(mem, hist);
  wll_mem_free(mem, masks);
  wll_mem_free(mem, copies);
  wll_mem_free(mem, labels);
  wll_mem_free(mem, res);
  wll_mem_free(mem, rows);
  return ok;
}
