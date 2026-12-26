/* SPDX-License-Identifier: Apache-2.0 */
/* Lossy encoding of YUV planes with the settings of a WebPConfig. Transforms,
 * mode decisions and entropy coding are those of src/vp8/write.c. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "compat.h"
#include "vp8/tables.h"
#include "vp8/write_planes.h"

typedef struct {
  qwc_stage_fn *stage;
  void *context;
} Job;

static int proceed(const Job *job, int percent) {
  return !job->stage || job->stage(job->context, percent);
}

static int predicted(void *context) { return proceed(context, 75); }

static WebPEncodingError failure(qw_status status) {
  switch (status) {
    case QW_OK: return VP8_ENC_OK;
    case QW_ERR_OUT_OF_MEMORY: return VP8_ENC_ERROR_OUT_OF_MEMORY;
    case QW_ERR_PARTITION: return VP8_ENC_ERROR_PARTITION_OVERFLOW;
    case QW_ERR_LIMIT: return VP8_ENC_ERROR_FILE_TOO_BIG;
    case QW_ERR_DIMENSIONS: return VP8_ENC_ERROR_BAD_DIMENSION;
    default: return VP8_ENC_ERROR_INVALID_CONFIGURATION;
  }
}

/* ---- Settings ---- */

static int base_quantizer(int quality) {
  const double rate = quality < 75 ? quality / 150. : (2 * quality - 100) / 100.;
  return qwc_max(0, qwc_min(127, (int)(127 * (1 - pow(rate, 1. / 3.)))));
}

/* Drops segments until `limit` are left, always the pair with the closest
 * quantizers. Then moves all of them toward the base by `spread`/50. */
static void limit_segments(qw_settings *s, qw_choice *blocks, int count, int limit, int spread,
                           int base) {
  uint8_t target[4] = {0, 1, 2, 3};
  while (s->groups > limit) {
    int a = 0, b = 1, least = 256;
    for (int i = 0; i < s->groups; ++i)
      for (int j = i + 1; j < s->groups; ++j)
        if (abs(s->q[i] - s->q[j]) < least) least = abs(s->q[i] - s->q[j]), a = i, b = j;
    s->q[a] = (s->q[a] + s->q[b] + 1) / 2;
    s->filter[a] = (s->filter[a] + s->filter[b] + 1) / 2;
    --s->groups;
    for (int i = b; i < s->groups; ++i) {
      s->q[i] = s->q[i + 1];
      s->filter[i] = s->filter[i + 1];
    }
    for (int i = 0; i < 4; ++i) target[i] = target[i] == b ? a : target[i] - (target[i] > b);
  }
  for (int i = 0; i < count; ++i) blocks[i].seg = target[blocks[i].seg];
  for (int i = 0; i < s->groups; ++i)
    s->q[i] = qwc_max(0, qwc_min(127, base + (s->q[i] - base) * spread / 50));
  s->uvac = s->uvac * spread / 50;
  s->uvdc = s->uvdc * spread / 50;
  for (int i = s->groups; i < 4; ++i) {
    s->q[i] = s->q[s->groups - 1];
    s->filter[i] = s->filter[s->groups - 1];
  }
}

/* A block that differs from most of its neighbours takes their segment. */
static int smooth_segments(qw_choice *blocks, int cols, int rows) {
  uint8_t *old = malloc((size_t)cols * rows);
  if (!old) return 0;
  for (int i = 0; i < cols * rows; ++i) old[i] = blocks[i].seg;
  for (int y = 1; y + 1 < rows; ++y)
    for (int x = 1; x + 1 < cols; ++x) {
      int votes[4] = {0};
      for (int dy = -1; dy <= 1; ++dy)
        for (int dx = -1; dx <= 1; ++dx) ++votes[old[(y + dy) * cols + x + dx]];
      for (int i = 0; i < 4; ++i)
        if (votes[i] >= 5) blocks[y * cols + x].seg = (uint8_t)i;
    }
  free(old);
  return 1;
}

/* Returns 0 if out of memory. */
static int choose_settings(const WebPConfig *config, int workers, const qw_vp8_planes *p,
                           int filter_percent, qw_settings *s) {
  const int quality = p->quality, dense = p->dense, base = base_quantizer(quality);
  const int count = ((p->width + 15) / 16) * ((p->height + 15) / 16);
  qw_choice *const blocks = p->blocks;
  const int strength = quality >= 65 ? 24 : 22;
  /* One quantizer is best for most images at usual qualities. Segments pay off
   * near the top, for the fast modes, and if the caller asks for more shaping. */
  const int shaped = config->segments > 1 && config->sns_strength > 0 &&
                     (!dense || quality >= 85 || config->sns_strength > 50);
  if (dense && !shaped) {
    *s = (qw_settings){.groups = 1, .uvdc = -2};
    for (int i = 0; i < 4; ++i) {
      s->q[i] = base;
      s->filter[i] = (strength * (qw_qac[base] / 4) + 8) / 16;
    }
    if (p->coverage && config->segments > 1) {
      /* Blocks that are mostly transparent need less detail. */
      s->groups = 2;
      s->q[1] = qwc_min(127, base + qwc_max(10, (qw_qac[base] + 1) / 3));
      s->filter[1] = (strength * (qw_qac[s->q[1]] / 4) + 8) / 16;
      for (int i = 0; i < count; ++i) blocks[i].seg = p->coverage[i] < 212;
    }
  } else {
    if (qw_analyze(NULL, workers, p->y, p->u, p->v, p->width, p->height, quality, s, blocks))
      return 0;
    limit_segments(s, blocks, count, shaped ? config->segments : 1,
                   shaped ? config->sns_strength : 0, base);
    if (config->preprocessing & 1 &&
        !smooth_segments(blocks, (p->width + 15) / 16, (p->height + 15) / 16)) return 0;
    if (dense)
      for (int i = 0; i < 4; ++i) s->filter[i] = (14 * (qw_qac[s->q[i]] / 4) + 8) / (10 + 3 * i);
  }
  for (int i = 0; i < 4; ++i) {
    const int level = s->filter[i] * config->filter_strength / 60 * filter_percent / 100;
    s->filter[i] = level < 2 ? 0 : qwc_min(level, 63);
  }
  s->simple = config->filter_type == 0;
  s->sharpness = config->filter_sharpness;
  return 1;
}

static void copy_rows(uint8_t *to, const uint8_t *from, int stride, int width, int height) {
  for (int y = 0; y < height; ++y)
    memcpy(to + (size_t)y * width, from + (ptrdiff_t)y * stride, width);
}

WebPEncodingError qwc_vp8_encode(const WebPConfig *config, const qwc_source *src,
                                 const qwc_alpha *alpha, int quality, int filter_percent,
                                 int workers, qwc_stage_fn *stage, void *context,
                                 qwc_encoded *out) {
  memset(out, 0, sizeof(*out));
  const int width = src->width, height = src->height, half = (width + 1) / 2;
  const int cols = (width + 15) / 16, rows = (height + 15) / 16, dense = config->method >= 2;
  const size_t pixels = (size_t)width * height, chroma = (size_t)half * ((height + 1) / 2);
  Job job = {stage, context};
  uint8_t *y = malloc(2 * (pixels + chroma) + (size_t)cols * rows);
  qw_choice *blocks = calloc((size_t)cols * rows, sizeof(*blocks));
  WebPEncodingError error = VP8_ENC_ERROR_OUT_OF_MEMORY;
  if (!y || !blocks) goto done;
  uint8_t *u = y + pixels, *v = u + chroma, *a = v + chroma, *coverage = a + pixels;
  copy_rows(y, src->y, src->y_stride, width, height);
  copy_rows(u, src->u, src->uv_stride, half, (height + 1) / 2);
  copy_rows(v, src->v, src->uv_stride, half, (height + 1) / 2);
  qw_settings settings;
  qw_vp8_planes p = {.y = y, .u = u, .v = v, .width = width, .height = height,
                     .dense = dense, .quality = quality, .settings = &settings,
                     .blocks = blocks, .parts = 1 << config->partitions,
                     .one_mode = config->partition_limit == 100,
                     .stage = predicted, .context = &job};
  if (alpha) {
    p.alpha_chunk = alpha->data;
    p.alpha_chunk_size = alpha->size;
  }
  if (src->a && !config->exact) {
    /* The colors behind zero alpha are free to choose. */
    copy_rows(a, src->a, src->a_stride, width, height);
    qw_vp8_hide(y, u, v, a, width, height, workers, dense ? coverage : NULL);
    if (dense) {
      p.coverage = coverage;
      p.alpha = a;
    }
  }
  if (!proceed(&job, 10)) {
    error = VP8_ENC_ERROR_USER_ABORT;
    goto done;
  }
  if (!choose_settings(config, workers, &p, filter_percent, &settings)) goto done;
  if (!proceed(&job, 20)) {
    error = VP8_ENC_ERROR_USER_ABORT;
    goto done;
  }
  qw_status status;
  switch (qw_vp8_write_planes(workers, &p, &out->file, &out->size, &status)) {
    case QW_PLANES_STOPPED: error = VP8_ENC_ERROR_USER_ABORT; break;
    case QW_PLANES_MODES_OVERFLOW: error = VP8_ENC_ERROR_PARTITION0_OVERFLOW; break;
    default: error = failure(status);
  }
  out->segments = settings.groups;
  memcpy(out->quantizer, settings.q, sizeof(out->quantizer));
  memcpy(out->filter, settings.filter, sizeof(out->filter));
done:
  free(blocks);
  free(y);
  return error;
}
