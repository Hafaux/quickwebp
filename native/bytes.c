/* SPDX-License-Identifier: Apache-2.0 */
/* Compact mode for high entropy images. Eight-bit canonical trees
 * encode a channel as its bit-reversed bytes. The sample below can
 * affect the file size, but no channel is omitted on its evidence. */
#include <arm_neon.h>
#include <dispatch/dispatch.h>
#include <stdlib.h>
#include <string.h>

#include "fast.h"

static inline int spread(const uint16_t* bins) {
  unsigned sum = 0;
  for (int i = 0; i < 32; ++i) {
    int diff = bins[i] - 32;
    sum += diff * diff;
  }
  return sum < 2304;
}

/* Look for a near-uniform distribution of both values and differences.
 * Check horizontal, vertical and inter-channel correlations independently.
 * Refuse a short palette of random colors even if its marginals are flat. */
static int byte_candidate(const uint8_t* src, size_t stride, int w, int h) {
  if ((size_t)w * h < 32768 || w < 2 || h < 2) return 0;
  uint32_t state = 191743;
  const size_t n = (size_t)(w - 1) * (h - 1);
  unsigned small = 0;
  for (int j = 0; j < 24; j++) {
    state = 1664525u * state + 1013904223u;
    size_t pos = (state * n) >> 32;
    const uint8_t* p =
        src + (1 + pos / (w - 1)) * stride + 4 * (1 + pos % (w - 1));
    small += abs(p[1] - p[-3]) < 24;
    if (small >= 12) return 0;
  }
  uint16_t counts[14][32] = {{0}};
  uint32_t prev[1024] = {0};
  int chroma = 0, alpha = 0;
  unsigned hits = 0;
  for (int j = 0; j < 1024; j++) {
    state = 1664525u * state + 1013904223u;
    const size_t first = n * j / 1024;
    const size_t pos = first + ((state * (n * (j + 1) / 1024 - first)) >> 32);
    const uint8_t* p =
        src + (1 + pos / (w - 1)) * stride + 4 * (1 + pos % (w - 1));
    for (int k = 0; k < 4; k++) {
      counts[3 * k][p[k] >> 3]++;
      counts[3 * k + 1][(uint8_t)(p[k] - (p - 4)[k]) >> 3]++;
      counts[3 * k + 2][(uint8_t)(p[k] - (p - stride)[k]) >> 3]++;
    }
    counts[12][(uint8_t)(p[0] - p[1]) >> 3]++;
    counts[13][(uint8_t)(p[2] - p[1]) >> 3]++;
    chroma |= (p[0] ^ p[1]) | (p[2] ^ p[1]);
    alpha |= p[3] ^ src[3];
    uint32_t v;
    memcpy(&v, p, 4);
    unsigned slot = (v * 0x1e35a7bdu) >> 22;
    hits += prev[slot] == v;
    prev[slot] = v;
  }
  if (chroma && hits >= 8) return 0;
  if (!chroma && alpha) return 0;
  for (int i = 0; i < 14; i++) {
    if (!chroma && (i < 3 || i >= 6)) continue;
    if (!alpha && i >= 9 && i < 12) continue;
    if (!spread(counts[i])) return 0;
  }
  return !chroma ? 1 : !alpha ? 3 : 4;
}

/* A single code-length symbol (8) repeated 256 times. Stop the green
 * alphabet at symbol 255 so it contains no length or cache codes. The
 * optional extra code-length entries are zeros and align the pixel data. */
static void byte_tree(wll_bw* bw, int green, int extra) {
  wll_bw_put(bw, 0, 1);
  wll_bw_put(bw, 8 + extra, 4);
  wll_bw_put(bw, 0, 30);
  wll_bw_put(bw, 8, 6 + 3 * extra);
  if (green)
    wll_bw_put(bw, 1 | (3 << 1) | (254 << 4), 12);
  else
    wll_bw_put(bw, 0, 1);
}

static inline __attribute__((always_inline)) int write_bytes(
    const uint8_t* src, size_t stride, int w, int y0, int y1, uint8_t* out,
    int channels) {
  uint8x16_t diff = vdupq_n_u8(0);
  uint8_t tail = 0;
  for (int y = y0; y < y1; ++y) {
    const uint8_t* p = src + (size_t)y * stride;
    uint8_t* q = out + (size_t)y * w * channels;
    int x = 0;
    for (; x + 16 <= w; x += 16, p += 64, q += 16 * channels) {
      const uint8x16x4_t px = vld4q_u8(p);
      const uint8x16_t g = vrbitq_u8(px.val[1]);
      if (channels < 4)
        diff = vorrq_u8(diff, veorq_u8(px.val[3], vdupq_n_u8(src[3])));
      if (channels == 1) {
        diff = vorrq_u8(diff, vorrq_u8(veorq_u8(px.val[0], px.val[1]),
                                       veorq_u8(px.val[2], px.val[1])));
        vst1q_u8(q, g);
      } else {
        const uint8x16_t r = vrbitq_u8(px.val[0]), b = vrbitq_u8(px.val[2]);
        if (channels == 3)
          vst3q_u8(q, ((uint8x16x3_t){{g, r, b}}));
        else
          vst4q_u8(q, ((uint8x16x4_t){{g, r, b, vrbitq_u8(px.val[3])}}));
      }
    }
    for (; x < w; ++x, p += 4, q += channels) {
      q[0] = __builtin_bitreverse8(p[1]);
      if (channels < 4) tail |= p[3] ^ src[3];
      if (channels == 1)
        tail |= (p[0] ^ p[1]) | (p[2] ^ p[1]);
      else {
        q[1] = __builtin_bitreverse8(p[0]);
        q[2] = __builtin_bitreverse8(p[2]);
        if (channels == 4) q[3] = __builtin_bitreverse8(p[3]);
      }
    }
  }
  return !tail && !vmaxvq_u8(diff);
}

int wll_try_bytes(wll_bw* bw, const uint8_t* rgba, size_t stride, int w, int h,
                  int* alpha_used, int workers) {
  const int channels = byte_candidate(rgba, stride, w, h);
  if (!channels) return 0;
  const size_t saved = bw->pos;
  const int alpha = rgba[3];
  if (channels == 1) wll_bw_put(bw, 1 | (2 << 1), 3); /* subtract green */
  wll_bw_put(bw, 0, 3); /* end transforms, no cache, no meta prefix */
  const int rb_bits = channels == 1 ? 8 : 84;
  const int a_bits = channels == 4 ? 42 : (alpha < 2 ? 4 : 11);
  const int header = bw->nbits + 53 + rb_bits + a_bits + 4;
  byte_tree(bw, 1, (-3 * header) & 7);
  if (channels == 1)
    wll_bw_put(bw, 0x11, 8);
  else {
    byte_tree(bw, 0, 0);
    byte_tree(bw, 0, 0);
  }
  if (channels == 4)
    byte_tree(bw, 0, 0);
  else
    wll_bw_put(bw, (alpha < 2 ? 1 : 5) | (alpha << 3), a_bits);
  wll_bw_put(bw, 1, 4);
  if (bw->error || bw->nbits) return -1;
  const size_t size = bw->pos + (size_t)w * h * channels;
  uint8_t* packet = malloc(20 + size + (size & 1));
  if (!packet) return -1;
  memcpy(packet + 20, bw->buf, bw->pos);
  uint8_t* out = packet + 20 + bw->pos;
  int tasks = w * h / 131072;
  if (tasks > workers) tasks = workers;
  if (tasks > h) tasks = h;
  if (tasks < 1) tasks = 1;
  int results[16], *ok = results;
  void (^write)(size_t) = ^(size_t i) {
    const int y0 = h * i / tasks, y1 = h * (i + 1) / tasks;
    ok[i] = channels == 1   ? write_bytes(rgba, stride, w, y0, y1, out, 1)
            : channels == 3 ? write_bytes(rgba, stride, w, y0, y1, out, 3)
                            : write_bytes(rgba, stride, w, y0, y1, out, 4);
  };
  if (tasks == 1)
    write(0);
  else
    dispatch_apply(
        tasks, dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), write);
  for (int i = 0; i < tasks; i++)
    if (!ok[i]) {
      free(packet);
      /* Only the five byte-aligned VP8L header bytes were present on entry. */
      bw->pos = saved;
      bw->nbits = 0;
      bw->acc = 0;
      return 0;
    }
  *alpha_used = channels == 4 || alpha != 255;
  bw->packet = packet;
  bw->packet_size = size;
  return 1;
}
