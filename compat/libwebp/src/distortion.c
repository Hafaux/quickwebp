/* SPDX-License-Identifier: Apache-2.0 */
/* PSNR, SSIM and LSIM in decibels. The windows and constants give the values of
 * libwebp, so existing thresholds keep their meaning. */
#include <math.h>
#include <stdlib.h>

#include "compat.h"

enum { PSNR, SSIM, LSIM };

typedef struct {
  const uint8_t *data;
  int stride, step, width, height;
} Plane;

static inline int at(const Plane *p, int x, int y) {
  return p->data[(ptrdiff_t)y * p->stride + (ptrdiff_t)x * p->step];
}

static double squared_error(const Plane *a, const Plane *b) {
  double sum = 0;
  for (int y = 0; y < a->height; ++y) {
    uint64_t row = 0;
    for (int x = 0; x < a->width; ++x) {
      const int d = at(a, x, y) - at(b, x, y);
      row += (uint32_t)(d * d);
    }
    sum += (double)row;
  }
  return sum;
}

/* Similarity in a 7x7 window with weights that fall off linearly. */
static double window(const Plane *a, const Plane *b, int cx, int cy) {
  enum { RADIUS = 3 };
  const double mean_floor = 20, variance_floor = 60, dark = 64;
  uint32_t n = 0, ma = 0, mb = 0, aa = 0, ab = 0, bb = 0;
  for (int y = qwc_max(cy - RADIUS, 0); y <= qwc_min(cy + RADIUS, a->height - 1); ++y)
    for (int x = qwc_max(cx - RADIUS, 0); x <= qwc_min(cx + RADIUS, a->width - 1); ++x) {
      const uint32_t w = (uint32_t)((RADIUS + 1 - abs(x - cx)) * (RADIUS + 1 - abs(y - cy)));
      const uint32_t p = (uint32_t)at(a, x, y), q = (uint32_t)at(b, x, y);
      n += w;
      ma += w * p;
      mb += w * q;
      aa += w * p * p;
      ab += w * p * q;
      bb += w * q * q;
    }
  const double mean_a = (double)ma / n, mean_b = (double)mb / n;
  const double energy = mean_a * mean_a + mean_b * mean_b;
  if (energy < dark) return 1; /* too dark to see a difference */
  const double covariance = (double)ab / n - mean_a * mean_b;
  const double variances = (double)aa / n - mean_a * mean_a + (double)bb / n - mean_b * mean_b;
  return (2 * mean_a * mean_b + mean_floor) *
         (2 * (covariance > 0 ? covariance : 0) + variance_floor) /
         ((energy + mean_floor) * (variances + variance_floor));
}

static double similarity(const Plane *a, const Plane *b) {
  double sum = 0;
  for (int y = 0; y < a->height; ++y)
    for (int x = 0; x < a->width; ++x) sum += window(a, b, x, y);
  return sum;
}

/* Squared distance to the best match among the pixels close by. */
static double local_error(const Plane *a, const Plane *b) {
  enum { RADIUS = 2 };
  double sum = 0;
  for (int cy = 0; cy < a->height; ++cy)
    for (int cx = 0; cx < a->width; ++cx) {
      const int value = at(b, cx, cy);
      int best = 255 * 255;
      for (int y = qwc_max(cy - RADIUS, 0); best && y <= qwc_min(cy + RADIUS, a->height - 1); ++y)
        for (int x = qwc_max(cx - RADIUS, 0); x <= qwc_min(cx + RADIUS, a->width - 1); ++x) {
          const int d = at(a, x, y) - value;
          best = qwc_min(best, d * d);
        }
      sum += best;
    }
  return sum;
}

static double measure(const Plane *a, const Plane *b, int type) {
  return type == PSNR ? squared_error(a, b) : type == SSIM ? similarity(a, b) : local_error(a, b);
}

static float decibels(double value, double size, int type) {
  double error = 0;
  if (size > 0) error = type == SSIM ? 1 - value / size : value / size / (255. * 255.);
  return error > 0 ? (float)fmin(99, -10 * log10(error)) : 99.f;
}

int WebPPlaneDistortion(const uint8_t *src, size_t src_stride, const uint8_t *ref,
                        size_t ref_stride, int width, int height, size_t x_step, int type,
                        float *distortion, float *result) {
  if (!src || !ref || !distortion || !result || width < 1 || height < 1 ||
      src_stride < x_step * (size_t)width || ref_stride < x_step * (size_t)width)
    return 0;
  const Plane a = {src, (int)src_stride, (int)x_step, width, height};
  const Plane b = {ref, (int)ref_stride, (int)x_step, width, height};
  const double value = measure(&a, &b, type);
  *distortion = (float)value;
  *result = decibels(value, (double)width * height, type);
  return 1;
}

/* Results are for B, G, R, A and all of them. */
int WebPPictureDistortion(const WebPPicture *src, const WebPPicture *ref, int type,
                          float result[5]) {
  if (!src || !ref || !result || src->width != ref->width || src->height != ref->height) return 0;
  WebPPicture copy[2];
  const WebPPicture *in[2] = {src, ref};
  int ok = 1;
  for (int i = 0; i < 2; ++i) {
    copy[i] = *in[i];
    copy[i].memory_ = copy[i].memory_argb_ = NULL;
    copy[i].error_code = VP8_ENC_OK;
    if (in[i]->use_argb) ok = ok && in[i]->argb;
    else ok = ok && WebPPictureYUVAToARGB(&copy[i]);
  }
  double sum = 0;
  const double size = (double)src->width * src->height;
  for (int c = 0; ok && c < 4; ++c) {
#ifdef __BIG_ENDIAN__
    const int offset = 3 - c;
#else
    const int offset = c;
#endif
    Plane p[2];
    for (int i = 0; i < 2; ++i)
      p[i] = (Plane){(const uint8_t *)copy[i].argb + offset, 4 * copy[i].argb_stride, 4,
                     src->width, src->height};
    const double value = measure(&p[0], &p[1], type);
    result[c] = decibels(value, size, type);
    sum += value;
  }
  if (ok) result[4] = decibels(sum, 4 * size, type);
  for (int i = 0; i < 2; ++i)
    if (!in[i]->use_argb) free(copy[i].memory_argb_);
  return ok;
}
