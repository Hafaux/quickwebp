/* SPDX-License-Identifier: Apache-2.0 */
/* ALPH payloads (RFC 9649, section 2.7.1.2) for all alpha settings. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "vp8/opacity.h"
#include "vp8/opacity_filter.h"

#include "compat.h"

/* Clear and opaque stay exact. The other levels are the means of ranges found by
 * k-means. Returns the squared error. */
static double reduce_levels(uint8_t *a, size_t count, int levels) {
  uint32_t histogram[256] = {0};
  for (size_t i = 0; i < count; ++i) ++histogram[a[i]];
  int used = 0, low = 0, high = 255;
  for (int i = 0; i < 256; ++i) used += histogram[i] > 0;
  if (used <= levels) return 0;
  while (!histogram[low]) ++low;
  while (!histogram[high]) --high;
  double center[256];
  uint8_t nearest[256];
  for (int i = 0; i < levels; ++i) center[i] = low + (double)(high - low) * i / (levels - 1);
  for (int round = 0; round < 8; ++round) {
    double sum[256] = {0}, n[256] = {0};
    for (int v = low, best = 0; v <= high; ++v) {
      while (best + 1 < levels && fabs(v - center[best + 1]) < fabs(v - center[best])) ++best;
      nearest[v] = (uint8_t)best;
      sum[best] += (double)histogram[v] * v;
      n[best] += histogram[v];
    }
    for (int i = 1; i + 1 < levels; ++i)
      if (n[i] > 0) center[i] = sum[i] / n[i];
  }
  double error = 0;
  uint8_t map[256] = {0};
  for (int v = low; v <= high; ++v) {
    map[v] = (uint8_t)(center[nearest[v]] + .5);
    error += (double)histogram[v] * (v - map[v]) * (v - map[v]);
  }
  for (size_t i = 0; i < count; ++i) a[i] = map[a[i]];
  return error;
}

/* The smallest result of one filter and all searches. */
static void try_filter(const uint8_t *a, int filter, int width, int height, int workers,
                       qw_opacity_best *best) {
  uint8_t *tmp = NULL;
  if (filter) {
    tmp = malloc((size_t)width * height);
    if (!tmp) return;
    qw_opacity_filter(filter, a, tmp, width, height, workers);
  }
  for (int search = QW_MASK_DICT; search <= QW_MASK_WHOLE; ++search)
    qw_opacity_consider(best, filter ? tmp : a, width, height, workers, filter,
                        (qw_mask_search)search);
  free(tmp);
}

/* The filter whose residuals have the lowest entropy, from up to 256 rows. */
static int likely_filter(const uint8_t *a, int width, int height, int workers) {
  const int rows = qwc_min(height, 256);
  const uint8_t *from = a + (size_t)((height - rows) / 2) * width;
  uint8_t *plane = malloc((size_t)width * rows);
  if (!plane) return 0;
  int best = 0;
  double least = 0;
  for (int filter = 0; filter <= QW_OPACITY_FILTER_GRADIENT; ++filter) {
    uint32_t histogram[256] = {0};
    double bits = 0;
    qw_opacity_filter(filter, from, plane, width, rows, workers);
    for (size_t i = 0; i < (size_t)width * rows; ++i) ++histogram[plane[i]];
    for (int i = 0; i < 256; ++i)
      if (histogram[i]) bits -= histogram[i] * log2((double)histogram[i] / width / rows);
    if (!filter || bits < least) least = bits, best = filter;
  }
  free(plane);
  return best;
}

uint8_t *qwc_alpha_write(const WebPConfig *config, const uint8_t *a, int stride, int width,
                         int height, int workers, uint32_t *size, double *squared_error) {
  const size_t count = (size_t)width * height;
  uint8_t *out = malloc(count + 1);
  if (!out) return NULL;
  /* A raw payload: a header byte of zero, and then the plane. */
  uint8_t *plane = out + 1;
  out[0] = 0;
  for (int y = 0; y < height; ++y)
    memcpy(plane + (size_t)y * width, a + (ptrdiff_t)y * stride, width);
  *squared_error = 0;
  *size = (uint32_t)(count + 1);
  if (config->alpha_quality < 100) {
    /* From 2 to 256 levels in equal ratios. */
    const int levels = (int)(2 * pow(128, config->alpha_quality / 100.) + .5);
    *squared_error = reduce_levels(plane, count, levels);
    if (*squared_error > 0) out[0] = 1 << 4; /* tells decoders about the reduction */
  }
  if (!config->alpha_compression) return out;
  const uint8_t reduced = out[0];
  qw_opacity_best best = {.size = *size};
  if (config->alpha_filtering == 1) {
    qw_opacity_search(&best, plane, width, height, workers);
    if (config->method >= 2) {
      const int filter = likely_filter(plane, width, height, workers);
      if (filter && (!best.data || (best.data[0] >> 2 & 3) != filter))
        try_filter(plane, filter, width, height, workers, &best);
    }
  } else {
    const int filters = config->alpha_filtering ? QW_OPACITY_FILTER_GRADIENT : 0;
    for (int filter = 0; filter <= filters; ++filter)
      try_filter(plane, filter, width, height, workers, &best);
  }
  if (!best.data) return out;
  free(out);
  best.data[0] |= reduced;
  *size = best.size;
  return best.data;
}
