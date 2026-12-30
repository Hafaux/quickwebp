/* Original ALPH chunk encode, decode, filtering and RGBA alpha merge for
 * QuickWebP per RFC 9649 Section 2.7.1.2. */
#include "vp8/opacity.h"

#include <stdlib.h>
#include <string.h>

#include "core/frame.h"
#include "core/parallel.h"
#include "vp8/opacity_filter.h"

static int qw_alpha_concentration(const unsigned *hist) {
  /* Fixed-point approximation of sum(n log2 n). */
  int cost = 0;
  for (int j = 0; j < 256; ++j) {
    unsigned v = hist[j];
    if (v > 0) {
      int k = 31 - __builtin_clz(v);
      cost += (int)(v * (unsigned)k + v - (1u << k));
    }
  }
  return cost;
}

static inline int qw_choose_alpha(const uint8_t *src, int w, size_t n,
                                  qw_mask_search *search, int *smooth) {
  if (n < 256) return QW_OPACITY_FILTER_NONE;
  const int m = n < 65536 ? 128 : 512;
  int edge = 0, middle = 0, semi = 0, small = 0;
  uint32_t seed = 0x44bc191u;
  unsigned tags[256] = {0};
  int recurring = 0, low = 255, high = 0, steep = 0;
  for (int j = 0; j < m; ++j) {
    seed = 1664525u * seed + 1013904223u;
    const size_t i = 1u + (size_t)(((uint64_t)(n - 4u) * seed) >> 32);
    low = qw_min(low, src[i]);
    high = qw_max(high, src[i]);
    steep += i >= (size_t)w && abs((int)src[i] - src[i - (size_t)w]) > 2;
    /* Look for a recurring edge, ignoring constant runs and isolated steps.
     * Sampling a few changed bytes catches repeated shapes
     * without allocating the larger match table for every sparse mask. */
    if (i + 8 <= n && src[i] != src[i + 1] && src[i + 1] != src[i + 2]) {
      uint32_t key;
      memcpy(&key, src + i, sizeof(key));
      unsigned slot = (key * 0x9e3779b9u) >> 24;
      unsigned prev = tags[slot];
      tags[slot] = (unsigned)i;
      recurring += prev && prev != i && !memcmp(src + prev, src + i, 8);
    }
    for (int k = 0; k < 4; ++k) {
      const uint8_t v = src[i + (size_t)k];
      const uint8_t u = src[i + (size_t)k - 1u];
      edge += v != u;
      middle += v != 0 && v != 255;
      const int diff = (int)v - (int)u;
      semi += v != u && v != 0 && v != 255 && u != 0 && u != 255;
      small += v != u && diff >= -2 && diff <= 2;
    }
  }
  /* Dither over a narrow alpha range repeats short strings by chance.
   * Keep its small literal alphabet and avoid costly distant offsets. */
  if (high - low <= 8 && edge > m / 8) {
    *search = QW_MASK_LOCAL;
    return QW_OPACITY_FILTER_NONE;
  }
  if (recurring >= 4 && middle) {
    *search = QW_MASK_DICT;
    *smooth = 1;
    return QW_OPACITY_FILTER_HORIZONTAL;
  }
  /* Thin antialiased edges between fully clear and opaque regions favor cheap
   * runs and vertical matches over distant copies. */
  const int local = edge < 2 * m && edge * 10 > middle * 9;
  *search = local ? QW_MASK_LOCAL : QW_MASK_DICT;
  /* Small steps along a soft edge favour horizontal residuals and a
   * wider search on earlier rows. Other gradients benefit from comparing
   * the two filters directly, using a narrower search for each. */
  if (n >= 4096 && w >= 4 && n >= 4u * (size_t)w && middle && edge &&
      ((!local && edge < 2 * m) ||
       (semi * 10 > edge * 7 && small * 8 >= edge))) {
    if (w >= 16 && edge < 2 * m && semi * 10 >= edge * 7 && small * 2 >= edge) {
      /* Frequent horizontal steps with little vertical agreement rarely
       * recover the cost of scanning seven earlier rows. */
      *search = steep * 2 > m && edge * 5 >= 3 * m ? QW_MASK_LOCAL : QW_MASK_NEAR;
      return QW_OPACITY_FILTER_HORIZONTAL;
    }
    *smooth = 1;
    *search = QW_MASK_LOCAL;
    return small * 3 >= edge ? QW_OPACITY_FILTER_HORIZONTAL
                             : QW_OPACITY_FILTER_NONE;
  }
  if (local || n < 4096 || middle < m || w < 2 || n <= (size_t)w)
    return QW_OPACITY_FILTER_NONE;

  unsigned hist[4][256] = {{0}};
  for (int j = 0; j < m; ++j) {
    seed = 1664525u * seed + 1013904223u;
    const size_t i =
        (size_t)w + (size_t)(((uint64_t)(n - (size_t)w) * seed) >> 32);
    const uint8_t v = src[i];
    const uint8_t left = src[i - 1u];
    const uint8_t up = src[i - (size_t)w];
    hist[0][v]++;
    hist[1][(uint8_t)(v - left)]++;
    hist[2][(uint8_t)(v - up)]++;
    int gp;
    if (i % (size_t)w == 0) {
      gp = (int)up;
    } else {
      gp = (int)left + (int)up - (int)src[i - (size_t)w - 1u];
      if (gp < 0)
        gp = 0;
      else if (gp > 255)
        gp = 255;
    }
    hist[3][(uint8_t)(v - (uint8_t)gp)]++;
  }
  const int r = qw_alpha_concentration(hist[0]);
  const int h = qw_alpha_concentration(hist[1]);
  const int v = qw_alpha_concentration(hist[2]);
  const int g = qw_alpha_concentration(hist[3]);
  if (g > r + m / 3 && g > h && g > v) return QW_OPACITY_FILTER_GRADIENT;
  if (h > r + m / 3 && h > v) return QW_OPACITY_FILTER_HORIZONTAL;
  if (v > r + m / 3) return QW_OPACITY_FILTER_VERTICAL;
  return QW_OPACITY_FILTER_NONE;
}

void qw_opacity_consider(qw_opacity_best *best, const uint8_t *plane, int width, int height,
                         int workers, int filter, qw_mask_search search) {
  uint32_t size = 0;
  uint8_t *data = qw_encode_mask(plane, width, height, workers, search, best->size, &size);
  if (!data || !size || size >= best->size) {
    free(data);
    return;
  }
  free(best->data);
  data[0] = (uint8_t)((data[0] & 0xF3u) | ((unsigned)filter << 2));
  *best = (qw_opacity_best){data, size};
}

void qw_opacity_search(qw_opacity_best *best, const uint8_t *alpha, int width, int height,
                       int workers) {
  const size_t n = (size_t)width * height;
  if (n <= 4) return;
  qw_mask_search search = QW_MASK_DICT;
  int smooth = 0;
  const int filter = qw_choose_alpha(alpha, width, n, &search, &smooth);
  uint8_t *tmp = filter || smooth ? malloc(n) : NULL;
  if (!filter || tmp) {
    if (filter) qw_opacity_filter(filter, alpha, tmp, width, height, workers);
    qw_opacity_consider(best, filter ? tmp : alpha, width, height, workers, filter, search);
  }
  if (smooth && tmp) {
    qw_opacity_filter(QW_OPACITY_FILTER_GRADIENT, alpha, tmp, width, height, workers);
    qw_opacity_consider(best, tmp, width, height, workers, QW_OPACITY_FILTER_GRADIENT, search);
  }
  free(tmp);
  /* A repeating pattern may cross the strip boundaries of the first search. */
  if (best->size > n / 32u + 64u)
    qw_opacity_consider(best, alpha, width, height, workers, QW_OPACITY_FILTER_NONE,
                        QW_MASK_WHOLE);
}

uint8_t *qw_opacity_pack(const uint8_t *a, int width, int height, int workers,
                         uint32_t *bytes) {
  if (bytes) *bytes = 0;
  if (!a || !bytes || width <= 0 || height <= 0 || width > QW_MAX_DIMENSION ||
      height > QW_MAX_DIMENSION) {
    return NULL;
  }
  workers = qw_max(1, qw_min(workers, QW_MAX_WORKERS));
  const size_t n = (size_t)width * (size_t)height;

  qw_opacity_best best = {.size = (uint32_t)n + 1u};
  qw_opacity_search(&best, a, width, height, workers);
  if (best.data) {
    *bytes = best.size;
    return best.data;
  }

  uint8_t *raw = (uint8_t *)malloc(n + 1u);
  if (!raw) return NULL;
  raw[0] = 0;
  memcpy(raw + 1, a, n);
  *bytes = (uint32_t)(n + 1u);
  return raw;
}

#ifndef QUICKWEBP_NO_DECODE
qw_status qw_opacity_read(qw_workspace *mem, int workers, const uint8_t *data,
                           size_t bytes, uint8_t *alpha, int width,
                           int height) {
  if (!alpha || width <= 0 || height <= 0 || width > QW_MAX_DIMENSION ||
      height > QW_MAX_DIMENSION) {
    return QW_ERR_INVALID_ARG;
  }
  if (!data || bytes == 0) return QW_ERR_INVALID_DATA;

  workers = qw_max(1, qw_min(workers, QW_MAX_WORKERS));
  const uint8_t flags = data[0];
  const unsigned compression = flags & 3u;
  const unsigned filter = (flags >> 2) & 3u;
  const unsigned preproc = (flags >> 4) & 3u;
  /* RFC 9649 Section 2.7.1.2:
   * - Reserved bits (6..7): Readers MUST ignore this field.
   * - Preprocessing bits (4..5): 0 = none, 1 = level reduction (no decoder
   *   transformation required); values 2..3 are undefined.
   * - Compression bits (0..1): 0 = raw, 1 = VP8L; values 2..3 are invalid. */
  if (compression > 1u || preproc > 1u) return QW_ERR_INVALID_DATA;

  const uint8_t *payload = data + 1;
  const size_t payload_bytes = bytes - 1u;
  const size_t total = (size_t)width * (size_t)height;

  if (compression == 0u) {
    if (payload_bytes < total) return QW_ERR_INVALID_DATA;
    qw_opacity_unfilter((int)filter, payload, alpha, width, height, workers);
    return QW_OK;
  }

  if (payload_bytes == 0) return QW_ERR_INVALID_DATA;
  qw_status st =
      qw_vp8l_mask(mem, workers, payload, payload_bytes, alpha, width, height);
  if (st != QW_OK) return st;
  if (filter != QW_OPACITY_FILTER_NONE)
    qw_opacity_unfilter((int)filter, alpha, alpha, width, height, workers);
  return QW_OK;
}

/* Scatter packed alpha bytes into byte 3 of each RGBA pixel without modifying
 * R, G, or B channels. Avoids 4-way deinterleave/reinterleave for strong
 * performance on both ARM64 NEON and x86-64 SIMDe. */
static inline void qw_opacity_merge_span(const uint8_t *alpha, uint8_t *rgba,
                                         size_t count) {
  const uint8x16_t zero = vdupq_n_u8(0);
  const uint16x8_t zero16 = vdupq_n_u16(0);
  const uint8x16_t mask = vreinterpretq_u8_u32(vdupq_n_u32(0xFF000000u));
  size_t i = 0;
  for (; i + 16u <= count; i += 16u) {
    const uint8x16_t a = vld1q_u8(alpha + i);
    const uint16x8_t lo = vreinterpretq_u16_u8(vzip1q_u8(zero, a));
    const uint16x8_t hi = vreinterpretq_u16_u8(vzip2q_u8(zero, a));
    const uint8x16_t a0 = vreinterpretq_u8_u16(vzip1q_u16(zero16, lo));
    const uint8x16_t a1 = vreinterpretq_u8_u16(vzip2q_u16(zero16, lo));
    const uint8x16_t a2 = vreinterpretq_u8_u16(vzip1q_u16(zero16, hi));
    const uint8x16_t a3 = vreinterpretq_u8_u16(vzip2q_u16(zero16, hi));
    uint8_t *p = rgba + i * 4u;
    vst1q_u8(p + 0, vbslq_u8(mask, a0, vld1q_u8(p + 0)));
    vst1q_u8(p + 16, vbslq_u8(mask, a1, vld1q_u8(p + 16)));
    vst1q_u8(p + 32, vbslq_u8(mask, a2, vld1q_u8(p + 32)));
    vst1q_u8(p + 48, vbslq_u8(mask, a3, vld1q_u8(p + 48)));
  }
  for (; i < count; ++i) rgba[i * 4u + 3u] = alpha[i];
}

typedef struct {
  const uint8_t *alpha;
  uint8_t *rgba;
  size_t blocks;
  size_t total;
  int jobs;
} qw_opacity_merge_tight_ctx;

static void qw_opacity_merge_tight_job(void *ctx, size_t t) {
  const qw_opacity_merge_tight_ctx *c = (const qw_opacity_merge_tight_ctx *)ctx;
  const size_t begin = ((c->blocks * t) / (size_t)c->jobs) * 16u;
  const size_t end = (t + 1u == (size_t)c->jobs)
                         ? c->total
                         : ((c->blocks * (t + 1u)) / (size_t)c->jobs) * 16u;
  qw_opacity_merge_span(c->alpha + begin, c->rgba + begin * 4u, end - begin);
}

typedef struct {
  const uint8_t *alpha;
  uint8_t *rgba;
  size_t stride;
  int width, height, jobs;
} qw_opacity_merge_rows_ctx;

static void qw_opacity_merge_rows_job(void *ctx, size_t t) {
  const qw_opacity_merge_rows_ctx *c = (const qw_opacity_merge_rows_ctx *)ctx;
  const int y0 = (int)((size_t)c->height * t / (size_t)c->jobs);
  const int y1 = (int)((size_t)c->height * (t + 1u) / (size_t)c->jobs);
  for (int y = y0; y < y1; ++y) {
    qw_opacity_merge_span(c->alpha + (size_t)y * (size_t)c->width,
                          c->rgba + (size_t)y * c->stride, (size_t)c->width);
  }
}

void qw_opacity_merge(int workers, const uint8_t *alpha, int width, int height,
                      uint8_t *rgba, size_t stride) {
  if (!alpha || !rgba || width <= 0 || height <= 0) return;
  const size_t row_bytes = (size_t)width * 4u;
  if (stride < row_bytes) return;
  workers = qw_max(1, qw_min(workers, QW_MAX_WORKERS));
  const size_t total = (size_t)width * (size_t)height;

  if (stride == row_bytes) {
    const size_t blocks = total / 16u;
    const int jobs =
        blocks >= 32768u ? qw_opacity_jobs(workers, total, 262144u, 16) : 1;
    if (jobs <= 1) {
      qw_opacity_merge_span(alpha, rgba, total);
      return;
    }
    qw_opacity_merge_tight_ctx ctx = {alpha, rgba, blocks, total, jobs};
    qw_parallel(jobs, &ctx, qw_opacity_merge_tight_job);
    return;
  }

  const int jobs = qw_opacity_jobs(workers, total, 262144u, height);
  qw_opacity_merge_rows_ctx ctx = {alpha, rgba, stride, width, height, jobs};
  qw_parallel(jobs, &ctx, qw_opacity_merge_rows_job);
}
#endif /* QUICKWEBP_NO_DECODE */
