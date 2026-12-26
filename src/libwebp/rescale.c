/* SPDX-License-Identifier: Apache-2.0 */
#include <stdlib.h>
#include <string.h>

#include "compat.h"

int qwc_scaled_size(int width, int height, int *scaled_width, int *scaled_height) {
  int w = *scaled_width, h = *scaled_height;
  if (w < 0 || h < 0 || (!w && !h) || width < 1 || height < 1) return 0;
  /* The dimension left open is rounded up. */
  if (!w || !h) {
    const uint64_t open = !w ? ((uint64_t)width * h + height - 1) / height
                             : ((uint64_t)height * w + width - 1) / width;
    if (open > INT32_MAX) return 0;
    if (!w) w = (int)open;
    else h = (int)open;
  }
  if (w < 1 || h < 1 || h >= INT32_MAX / 2) return 0;
  /* Horizontal sums have 32 bits. libwebp lets those of wider images wrap around. */
  if (qwc_max(w, width) > (int)(UINT32_MAX / 255)) return 0;
  *scaled_width = w;
  *scaled_height = h;
  return 1;
}

/* Ratios use 32 fractional bits. The two axes round at different points:
 * the horizontal remainder rounds to a sample before the next span, while a
 * vertical remainder is truncated in units of horizontal sums. */
#define ONE (UINT64_C(1) << 32)

static inline uint32_t nearest(uint64_t fixed) {
  return (uint32_t)((fixed + (ONE >> 1)) >> 32);
}

int qwc_scaler_init(qwc_scaler *s, int channels, int sw, int sh, int dw, int dh) {
  if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0 || channels < 1 || channels > 4)
    return 0;
  const size_t count = (size_t)channels * dw;
  if (count > SIZE_MAX / 9) return 0;
  const unsigned span = (unsigned)(dw > sw ? dw - 1 : sw);
  *s = (qwc_scaler){.sw = sw, .sh = sh, .dw = dw, .dh = dh, .channels = channels};
  if (dh > sh) {
    /* libwebp 1.6 keeps 32 bits of this. That is zero for a span of one, and turns
     * such an image black. */
    s->scale = ONE / span;
  } else {
    s->scale = ONE * dh / ((uint64_t)span * sh);
  }
  s->storage = calloc(count, 2 * sizeof(*s->storage) + sizeof(uint8_t));
  if (!s->storage) return 0;
  /* One output row sums at most sh / dh + 2 rows. libwebp lets the sum wrap around. */
  if (dh <= sh && UINT64_C(255) * span * (sh / dh + 2) > UINT32_MAX &&
      !(s->wide = calloc(count, sizeof(*s->wide)))) {
    qwc_scaler_free(s);
    return 0;
  }
  return 1;
}

void qwc_scaler_free(qwc_scaler *s) {
  free(s->storage);
  free(s->wide);
  s->storage = NULL;
  s->wide = NULL;
}

static void horizontal(const qwc_scaler *s, const uint8_t *src, uint32_t *line) {
  const int channels = s->channels;
  if (s->dw == s->sw) {
    for (size_t i = 0; i < (size_t)s->sw * channels; ++i)
      line[i] = src[i] * (uint32_t)s->sw;
  } else if (s->dw > s->sw) {
    /* Place the first and last samples directly over the endpoints. */
    const uint32_t span = (uint32_t)s->dw - 1;
    uint32_t phase = 0;
    for (int x = 0; x < s->dw; ++x, line += channels) {
      const uint8_t *right = phase ? src + channels : src;
      for (int c = 0; c < channels; ++c)
        line[c] = src[c] * (span - phase) + right[c] * phase;
      phase += (uint32_t)s->sw - 1;
      if (phase >= span) {
        phase -= span;
        src += channels;
      }
    }
  } else {
    const uint64_t fraction = ONE / s->dw;
    uint32_t start[4] = {0};
    int covered = 0;
    for (int x = 0; x < s->dw; ++x, line += channels) {
      /* Samples contribute dw units each. A span closes after sw units. */
      while (covered < s->sw) {
        for (int c = 0; c < channels; ++c) start[c] += src[c];
        covered += s->dw;
        src += channels;
      }
      covered -= s->sw;
      for (int c = 0; c < channels; ++c) {
        const uint32_t left = (uint32_t)covered * src[c - channels];
        line[c] = start[c] * (uint32_t)s->dw - left;
        start[c] = nearest(left * fraction);
      }
    }
  }
}

static inline uint8_t sample(uint32_t sum, uint64_t scale) {
  const uint32_t value = nearest(sum * scale);
  return value > 255 ? 255 : (uint8_t)value;
}

/* Averages many rows with exact division. */
static void reduce_wide(qwc_scaler *s, const uint32_t *line, uint8_t *result, size_t n,
                        qwc_scaled_fn *emit, void *context) {
  for (size_t i = 0; i < n; ++i) s->wide[i] += line[i];
  s->covered += (uint32_t)s->dh;
  if (s->covered < (uint32_t)s->sh) return;
  s->covered -= (uint32_t)s->sh;
  const uint64_t area = (uint64_t)(s->dw > s->sw ? s->dw - 1 : s->sw) * s->sh;
  for (size_t i = 0; i < n; ++i) {
    const uint64_t keep = (uint64_t)line[i] * s->covered / s->dh;
    const uint64_t value = ((s->wide[i] - keep) * s->dh + area / 2) / area;
    result[i] = value > 255 ? 255 : (uint8_t)value;
    s->wide[i] = keep;
  }
  emit(context, s->out++, result);
}

void qwc_scaler_push(qwc_scaler *s, const uint8_t *row, qwc_scaled_fn *emit,
                     void *context) {
  const size_t n = (size_t)s->dw * s->channels;
  uint8_t *result = (uint8_t *)(s->storage + 2 * n);
  const int odd = s->dh > s->sh && (s->in & 1);
  uint32_t *line = s->storage + (odd ? n : 0);
  uint32_t *other = s->storage + (odd ? 0 : n);
  horizontal(s, row, line);
  const uint64_t scale = s->scale;
  if (s->dh > s->sh) {
    const uint64_t step = (uint32_t)s->sh - 1, span = (uint32_t)s->dh - 1;
    const uint64_t limit = span * s->in;
    while (s->out < s->dh && step * s->out <= limit) {
      const uint64_t prev = ((limit - step * s->out) << 32) / span;
      for (size_t i = 0; i < n; ++i) {
        const uint32_t v = nearest(other[i] * prev + line[i] * (ONE - prev));
        result[i] = sample(v, scale);
      }
      emit(context, s->out++, result);
    }
  } else if (s->wide) {
    reduce_wide(s, line, result, n, emit, context);
  } else {
    s->covered += (uint32_t)s->dh;
    if (s->covered < (uint32_t)s->sh) {
      for (size_t i = 0; i < n; ++i) other[i] += line[i];
    } else {
      s->covered -= (uint32_t)s->sh;
      const uint64_t rest = (ONE / s->dh) * s->covered;
#if defined(__aarch64__)
      /* The arm64 vector path uses a signed fraction in groups of eight
       * samples. Paired luma and alpha represent two separate planes. */
      const size_t lanes = s->channels == 2 ? 16u : 8u;
      const size_t packed = n - n % lanes;
#endif
      for (size_t i = 0; i < n; ++i) {
        uint64_t factor = scale;
#if defined(__aarch64__)
        if (i < packed) factor &= ~UINT64_C(1);
#endif
        const uint32_t keep = (uint32_t)((line[i] * rest) >> 32);
        result[i] = sample(other[i] + line[i] - keep, factor);
        other[i] = keep;
      }
      emit(context, s->out++, result);
    }
  }
  ++s->in;
}
