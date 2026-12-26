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
static void try_filter(uint8_t *a, int filter, int width, int height, int workers,
                       uint8_t **best, uint32_t *best_size) {
  const size_t count = (size_t)width * height;
  for (int search = QW_MASK_DICT; search <= QW_MASK_WHOLE; ++search) {
    uint8_t *plane = malloc(count);
    if (!plane) return;
    qw_opacity_filter(filter, a, plane, width, height, workers);
    uint32_t size = 0;
    uint8_t *data = qw_encode_mask(plane, width, height, workers, (qw_mask_search)search, &size);
    free(plane);
    if (data && size && size < *best_size) {
      data[0] = (uint8_t)((data[0] & 0xf3) | filter << 2);
      free(*best);
      *best = data;
      *best_size = size;
    } else {
      free(data);
    }
  }
}

/* The filter whose residuals have the lowest entropy, from up to 256 rows. */
static int likely_filter(const uint8_t *a, int width, int height, int workers) {
  const int rows = qwc_min(height, 256);
  const uint8_t *from = a + (size_t)((height - rows) / 2) * width;
  uint8_t *copy = malloc(2 * (size_t)width * rows);
  if (!copy) return 0;
  uint8_t *plane = copy + (size_t)width * rows;
  int best = 0;
  double least = 0;
  for (int filter = 0; filter <= QW_OPACITY_FILTER_GRADIENT; ++filter) {
    uint32_t histogram[256] = {0};
    double bits = 0;
    memcpy(copy, from, (size_t)width * rows);
    qw_opacity_filter(filter, copy, plane, width, rows, workers);
    for (size_t i = 0; i < (size_t)width * rows; ++i) ++histogram[plane[i]];
    for (int i = 0; i < 256; ++i)
      if (histogram[i]) bits -= histogram[i] * log2((double)histogram[i] / width / rows);
    if (!filter || bits < least) least = bits, best = filter;
  }
  free(copy);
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
  uint8_t *best = NULL;
  uint32_t best_size = *size;
  if (config->alpha_filtering == 1) {
    uint8_t *copy = malloc(count);
    if (copy) {
      memcpy(copy, plane, count);
      uint32_t packed = 0;
      best = qw_opacity_pack(copy, width, height, workers, &packed);
      if (best) best_size = packed;
      free(copy);
    }
    if (config->method >= 2) {
      const int filter = likely_filter(plane, width, height, workers);
      if (filter && (!best || (best[0] >> 2 & 3) != filter))
        try_filter(plane, filter, width, height, workers, &best, &best_size);
    }
  } else {
    const int filters = config->alpha_filtering ? QW_OPACITY_FILTER_GRADIENT : 0;
    for (int filter = 0; filter <= filters; ++filter)
      try_filter(plane, filter, width, height, workers, &best, &best_size);
  }
  if (!best || best_size > *size) {
    free(best);
    return out;
  }
  free(out);
  best[0] |= reduced;
  *size = best_size;
  return best;
}
