/* SPDX-License-Identifier: Apache-2.0 */
/* WebPEncode and the one-call encoders. */
#include <arm_neon.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "compat.h"

/* ---- Progress ---- */

typedef struct {
  const WebPPicture *picture;
  int from, to, last;
} Progress;

static int report(void *context, int percent) {
  Progress *p = context;
  const int now = p->from + (p->to - p->from) * percent / 100;
  if (now <= p->last || !p->picture->progress_hook) return 1;
  p->last = now;
  return p->picture->progress_hook(now, p->picture);
}

/* ---- Results ---- */

typedef struct {
  qwc_vp8 *reader;
  double error[3];
} Decoded;

static double plane_error(const uint8_t *a, int a_stride, const uint8_t *b, int b_stride,
                          int width, int height) {
  double sum = 0;
  for (int y = 0; y < height; ++y, a += a_stride, b += b_stride) {
    uint32_t row = 0; /* enough for the widest image */
    for (int x = 0; x < width; ++x) row += (uint32_t)((a[x] - b[x]) * (a[x] - b[x]));
    sum += row;
  }
  return sum;
}

/* The part of plane_error() behind zero alpha: `scale` luma samples per side. */
static double hidden_error(const uint8_t *a, int a_stride, const uint8_t *b, int b_stride,
                           const qwc_source *src, int scale) {
  double sum = 0;
  for (int y = 0; y < src->height; y += scale, a += a_stride, b += b_stride) {
    const uint8_t *top = src->a + (ptrdiff_t)y * src->a_stride;
    const uint8_t *low = src->a + (ptrdiff_t)qwc_min(y + scale, src->height) * src->a_stride -
                         src->a_stride;
    for (int x = 0; x < src->width; x += scale) {
      const int right = qwc_min(x + scale, src->width) - 1, d = a[x / scale] - b[x / scale];
      if (!(top[x] | top[right] | low[x] | low[right])) sum += d * d;
    }
  }
  return sum;
}

/* Decodes a file of our own and compares its planes with the source. Colors that
 * the encoder was free to change do not count. */
static int check(const qwc_encoded *e, const qwc_source *src, int exact, int inspect,
                 Decoded *d) {
  qwc_file f;
  VP8StatusCode status = qwc_parse(e->file, e->size, 1, &f);
  memset(d, 0, sizeof(*d));
  if (status || !(d->reader = qwc_vp8_new(&f, 0, inspect, &status))) return 0;
  if (qwc_vp8_feed(d->reader, f.image, f.available)) {
    qwc_vp8_free(d->reader);
    d->reader = NULL;
    return 0;
  }
  const qwc_planes p = qwc_vp8_planes(d->reader);
  const int half = (p.width + 1) / 2, rows = (p.height + 1) / 2;
  d->error[0] = plane_error(p.y, p.y_stride, src->y, src->y_stride, p.width, p.height);
  d->error[1] = plane_error(p.u, p.uv_stride, src->u, src->uv_stride, half, rows);
  d->error[2] = plane_error(p.v, p.uv_stride, src->v, src->uv_stride, half, rows);
  if (src->a && !exact) {
    d->error[0] -= hidden_error(p.y, p.y_stride, src->y, src->y_stride, src, 1);
    d->error[1] -= hidden_error(p.u, p.uv_stride, src->u, src->uv_stride, src, 2);
    d->error[2] -= hidden_error(p.v, p.uv_stride, src->v, src->uv_stride, src, 2);
  }
  return 1;
}

static float decibels(double error, double samples) {
  return error > 0 && samples > 0 ? (float)(10 * log10(255. * 255 * samples / error)) : 99.f;
}

static double samples_of(const qwc_source *src, int plane) {
  return plane ? (double)((src->width + 1) / 2) * ((src->height + 1) / 2)
               : (double)src->width * src->height;
}

static float overall(const qwc_source *src, const Decoded *d) {
  return decibels(d->error[0] + d->error[1] + d->error[2],
                  samples_of(src, 0) + 2 * samples_of(src, 1));
}

static uint8_t to_byte(double v) { return v >= 255 ? 255 : v <= 0 ? 0 : (uint8_t)v; }

static void fill_map(const WebPPicture *p, const qwc_source *src, const qwc_encoded *e,
                     const Decoded *d) {
  const int cols = (p->width + 15) / 16, rows = (p->height + 15) / 16;
  const qwc_block *b = qwc_vp8_blocks(d->reader);
  const qwc_planes planes = qwc_vp8_planes(d->reader);
  uint8_t *out = p->extra_info;
  for (int y = 0; y < rows; ++y)
    for (int x = 0; x < cols; ++x, ++b, ++out) {
      switch (p->extra_info_type) {
        case 1: *out = !b->small; break;
        case 2: *out = b->segment; break;
        case 3: *out = (uint8_t)e->quantizer[b->segment]; break;
        case 4: *out = b->small ? 255 : b->mode; break;
        case 5: *out = b->uv; break;
        case 6: *out = to_byte((b->bits + 7) / 8); break;
        case 7: {
          const int w = qwc_min(16, p->width - 16 * x), h = qwc_min(16, p->height - 16 * y);
          *out = to_byte(plane_error(planes.y + 16 * ((ptrdiff_t)y * planes.y_stride + x),
                                     planes.y_stride,
                                     src->y + 16 * ((ptrdiff_t)y * src->y_stride + x),
                                     src->y_stride, w, h) / (w * h));
          break;
        }
        default: *out = 0;
      }
    }
}

/* Of a VP8L image with its header. The file is our own, so only a lack of memory can stop
 * this. */
static int describe_lossless(WebPAuxStats *s, const uint8_t *image, size_t size, int width,
                             int height) {
  qwc_vp8l *reader = qwc_vp8l_new(width, height);
  const int ok = reader && !qwc_vp8l_headers(reader, image, size, size);
  if (ok) {
    const qwc_vp8l_info info = qwc_vp8l_describe(reader);
    s->lossless_features = (uint32_t)info.features;
    s->histogram_bits = info.histogram_bits;
    s->transform_bits = info.transform_bits;
    s->cross_color_transform_bits = info.cross_color_bits;
    s->cache_bits = info.cache_bits;
    s->palette_size = info.palette_size;
    s->lossless_hdr_size = (int)info.header_size;
    s->lossless_data_size = (int)(size - info.header_size);
  }
  qwc_vp8l_free(reader);
  return ok;
}

/* Compressed alpha is a VP8L image behind one byte and without its header of 5 bytes. */
static int describe_alpha(WebPAuxStats *s, const qwc_alpha *alpha, int width, int height) {
  s->alpha_data_size = (int)alpha->size;
  if (!(alpha->data[0] & 3)) return 1;
  uint8_t *image = calloc(1, (size_t)alpha->size + 4);
  if (!image) return 0;
  memcpy(image + 5, alpha->data + 1, alpha->size - 1);
  const int ok = describe_lossless(s, image, (size_t)alpha->size + 4, width, height);
  free(image);
  s->lossless_hdr_size -= 5;
  s->lossless_size = (int)alpha->size - 1;
  return ok;
}

static int fill_stats(WebPAuxStats *s, const qwc_source *src, const qwc_encoded *e,
                      const Decoded *d, const qwc_alpha *alpha, double alpha_error) {
  const int count = ((src->width + 15) / 16) * ((src->height + 15) / 16);
  s->coded_size = (int)e->size;
  for (int i = 0; i < 3; ++i) s->PSNR[i] = decibels(d->error[i], samples_of(src, i));
  s->PSNR[3] = overall(src, d);
  s->PSNR[4] = decibels(alpha_error, samples_of(src, 0));
  double residuals[3][4] = {{0}};
  const qwc_block *b = qwc_vp8_blocks(d->reader);
  for (int i = 0; i < count; ++i, ++b) {
    ++s->block_count[b->small ? 0 : 1];
    s->block_count[2] += b->skipped;
    ++s->segment_size[b->segment];
    const int all = b->nonzero[0] + b->nonzero[1] + b->nonzero[2];
    for (int k = 0; all && k < 3; ++k)
      residuals[k][b->segment] += (double)b->bits * b->nonzero[k] / all / 8;
  }
  for (int i = 0; i < 4; ++i) {
    s->segment_quant[i] = e->quantizer[i];
    s->segment_level[i] = e->filter[i];
    for (int k = 0; k < 3; ++k) s->residual_bytes[k][i] = (int)(residuals[k][i] + .5);
  }
  qwc_vp8_header_bytes(d->reader, s->header_bytes);
  return !alpha || describe_alpha(s, alpha, src->width, src->height);
}

/* Replaces the planes with those of the file before the loop filter. Statistics and
 * extra information need the filtered ones, so they cannot share this pass. */
static int show(const qwc_encoded *e, const WebPPicture *p) {
  qwc_file f;
  VP8StatusCode status = qwc_parse(e->file, e->size, 1, &f);
  if (status) return 0;
  qwc_vp8 *reader = qwc_vp8_new(&f, 1, 0, &status);
  if (!reader) return 0;
  const int ok = !qwc_vp8_feed(reader, f.image, f.available);
  const qwc_planes from = qwc_vp8_planes(reader);
  for (int y = 0; ok && y < p->height; ++y)
    memcpy(p->y + (ptrdiff_t)y * p->y_stride, from.y + (size_t)y * from.y_stride, p->width);
  for (int y = 0; ok && y < (p->height + 1) / 2; ++y) {
    const size_t at = (size_t)y * from.uv_stride;
    memcpy(p->u + (ptrdiff_t)y * p->uv_stride, from.u + at, (p->width + 1) / 2);
    memcpy(p->v + (ptrdiff_t)y * p->uv_stride, from.v + at, (p->width + 1) / 2);
  }
  qwc_vp8_free(reader);
  return ok;
}

/* ---- Lossy ---- */

typedef struct {
  const WebPConfig *config;
  const qwc_source *src;
  const qwc_alpha *alpha;
  Progress *progress;
  int workers, filter_percent;
} Lossy;

static WebPEncodingError attempt(const Lossy *l, int quality, int from, int to, qwc_encoded *e) {
  l->progress->from = from;
  l->progress->to = to;
  return qwc_vp8_encode(l->config, l->src, l->alpha, quality, l->filter_percent, l->workers,
                        report, l->progress, e);
}

/* Finds the quality for a size, or for a PSNR if `decibel_target` is positive.
 * Both grow with the quality. The first guesses follow the slope between the
 * last two attempts. */
static WebPEncodingError search(const Lossy *l, double size_target, double decibel_target,
                                int tries, int quality, qwc_encoded *best) {
  const int by_size = !(decibel_target > 0);
  /* Far more than there is, so that misses can still be compared. */
  const double target = by_size ? log(size_target) : fmin(decibel_target, 1000);
  int low = l->config->qmin, high = l->config->qmax; /* what is left to try */
  int other_quality = -1;
  double other = 0, best_miss = 0;
  for (int i = 0; i < tries && low <= high; ++i) {
    qwc_encoded e;
    const WebPEncodingError error = attempt(l, quality, 20 + 70 * i / tries,
                                            20 + 70 * (i + 1) / tries, &e);
    double value = 0;
    if (!error && by_size) {
      value = log((double)e.size);
    } else if (!error) {
      Decoded d;
      if (!check(&e, l->src, l->config->exact, 0, &d)) {
        free(e.file);
        return VP8_ENC_ERROR_OUT_OF_MEMORY;
      }
      value = overall(l->src, &d);
      qwc_vp8_free(d.reader);
    }
    if (error) {
      /* A smaller quality may still fit the format. */
      if (error != VP8_ENC_ERROR_PARTITION_OVERFLOW && error != VP8_ENC_ERROR_FILE_TOO_BIG)
        return error;
      high = quality - 1;
      quality = (low + high) / 2;
      continue;
    }
    const double miss = fabs(value - target);
    if (!best->file || miss < best_miss) {
      free(best->file);
      *best = e;
      best_miss = miss;
    } else {
      free(e.file);
    }
    if (value < target) low = quality + 1;
    else high = quality - 1;
    if (miss < (by_size ? .005 : .05)) break;
    double slope = by_size ? .025 : .12; /* typical values */
    if (other_quality >= 0 && other_quality != quality) {
      const double measured = (value - other) / (quality - other_quality);
      if (measured > 0) slope = measured;
    }
    other = value;
    other_quality = quality;
    int next = quality + (int)lrint(fmax(-100, fmin(100, (target - value) / slope)));
    /* Later attempts halve the range, since the slope is not constant. */
    if (i >= 3) next = (low + high) / 2;
    quality = qwc_clamp(next, low, qwc_max(low, high));
  }
  return best->file ? VP8_ENC_OK : VP8_ENC_ERROR_PARTITION_OVERFLOW;
}

/* Tries weaker and stronger loop filters. */
static WebPEncodingError choose_filter(Lossy *l, int quality) {
  static const int percents[] = {100, 0, 50, 160};
  double least = HUGE_VAL;
  int best = 100;
  for (int i = 0; i < 4; ++i) {
    qwc_encoded e;
    Decoded d = {0};
    l->filter_percent = percents[i];
    const WebPEncodingError status = attempt(l, quality, 10 + 2 * i, 12 + 2 * i, &e);
    if (!status) {
      if (!check(&e, l->src, l->config->exact, 0, &d)) {
        free(e.file);
        return VP8_ENC_ERROR_OUT_OF_MEMORY;
      }
      const double error = d.error[0] + d.error[1] + d.error[2];
      if (error < least) {
        least = error;
        best = percents[i];
      }
    }
    qwc_vp8_free(d.reader);
    free(e.file);
    if (status == VP8_ENC_ERROR_USER_ABORT || status == VP8_ENC_ERROR_OUT_OF_MEMORY)
      return status;
  }
  l->filter_percent = best;
  return VP8_ENC_OK;
}

static int to_planes(const WebPConfig *config, WebPPicture *p) {
  if (!p->use_argb && p->y && p->u && p->v)
    return p->colorspace & ~WEBP_CSP_ALPHA_BIT ||
                   (p->colorspace & WEBP_CSP_ALPHA_BIT && !p->a)
               ? qwc_fail(p, VP8_ENC_ERROR_INVALID_CONFIGURATION)
               : 1;
  if (!p->argb) return qwc_fail(p, VP8_ENC_ERROR_NULL_PARAMETER);
  if (config->use_sharp_yuv || config->preprocessing & 4) return WebPPictureSharpARGBToYUVA(p);
  /* Noise hides the banding of coarse quantizers, and costs too much in detail
   * near the top. */
  const float strength = config->preprocessing & 2 ? 1 - .5f * config->quality / 100 : 0;
  return WebPPictureARGBToYUVADithered(p, WEBP_YUV420, strength);
}

static WebPEncodingError encode_lossy(const WebPConfig *config, WebPPicture *p,
                                      Progress *progress, qwc_encoded *out) {
  const int workers = config->thread_level && !config->low_memory ? qw_call_workers(0) : 1;
  if (!to_planes(config, p)) return p->error_code;
  if (!report(progress, 5)) return VP8_ENC_ERROR_USER_ABORT;
  const int transparent = WebPPictureHasTransparency(p);
  const qwc_source src = {.y = p->y, .u = p->u, .v = p->v, .a = transparent ? p->a : NULL,
                          .y_stride = p->y_stride, .uv_stride = p->uv_stride,
                          .a_stride = p->a_stride, .width = p->width, .height = p->height};
  qwc_alpha alpha = {0};
  uint8_t *payload = NULL;
  double alpha_error = 0;
  if (transparent) {
    alpha.data = payload = qwc_alpha_write(config, p->a, p->a_stride, p->width, p->height,
                                           workers, &alpha.size, &alpha_error);
    if (!payload) return VP8_ENC_ERROR_OUT_OF_MEMORY;
  }
  WebPEncodingError error = VP8_ENC_ERROR_USER_ABORT;
  if (!report(progress, 10)) goto done;
  const int quality = qwc_clamp(config->quality > 0 ? (int)(config->quality + .5f) : 0,
                                config->qmin, config->qmax);
  Lossy l = {config, &src, transparent ? &alpha : NULL, progress, workers, 100};
  if (config->autofilter) {
    error = choose_filter(&l, quality);
    if (error) goto done;
  }
  /* As documented for `pass`, targets need more than one. */
  double size = config->pass > 1 ? config->target_size : 0;
  const double psnr = config->pass > 1 && !(size > 0) ? config->target_PSNR : 0;
  int tries = config->pass;
  if (config->emulate_jpeg_size && !(size > 0) && !(psnr > 0)) {
    size = qwc_jpeg_size(&src, quality) + (double)alpha.size;
    tries = qwc_max(tries, 5);
  }
  error = size > 0 || psnr > 0 ? search(&l, size, psnr, tries, quality, out)
                               : attempt(&l, quality, 20, 90, out);
  if (!error && (p->stats || p->extra_info)) {
    Decoded d;
    if (check(out, &src, config->exact, 1, &d)) {
      if (p->stats && !fill_stats(p->stats, &src, out, &d, l.alpha, alpha_error))
        error = VP8_ENC_ERROR_OUT_OF_MEMORY;
      if (p->extra_info) fill_map(p, &src, out, &d);
    } else {
      error = VP8_ENC_ERROR_OUT_OF_MEMORY;
    }
    qwc_vp8_free(d.reader);
  }
  if (!error && config->show_compressed && !show(out, p)) error = VP8_ENC_ERROR_OUT_OF_MEMORY;
done:
  free(payload);
  return error;
}

/* ---- Lossless ---- */

/* Removes `bits` low bits of the colors where the change is hard to see. Flat areas
 * and slow gradients stay exact. Alpha and hidden colors always do. */
static int simplify(uint8_t *rgba, int width, int height, int bits) {
  const size_t row = 4 * (size_t)width;
  /* Keep the original row and its two predecessors. Later rows have not
   * been rounded yet and can still be read in place. */
  uint8_t *saved = malloc(row * qwc_min(3, height));
  if (!saved) return 0;
  const int step = 1 << bits, least = qwc_max(1, step / 4);
  for (int y = 0; y < height; ++y) {
    uint8_t *out = rgba + y * row;
    const uint8_t *line = memcpy(saved + (y % 3) * row, out, row);
    const uint8_t *up = saved + (qwc_max(y - 1, 0) % 3) * row;
    const uint8_t *top = saved + (qwc_max(y - 2, 0) % 3) * row;
    const uint8_t *down = rgba + qwc_min(y + 1, height - 1) * row;
    const uint8_t *bottom = rgba + qwc_min(y + 2, height - 1) * row;
    for (int x = 0; x < width; ++x) {
      const int k = 4 * x;
      const uint8_t *p = line + k;
      const uint8_t *near[8] = {
          line + 4 * qwc_max(x - 1, 0), line + 4 * qwc_min(x + 1, width - 1), up + k, down + k,
          line + 4 * qwc_max(x - 2, 0), line + 4 * qwc_min(x + 2, width - 1), top + k, bottom + k};
      /* Four pixels with two neighbors on either side. Any channel can
       * trigger rounding, but only the RGB of visible pixels may change. */
      if (x >= 2 && x + 6 <= width) {
        const uint8x16_t a = vld1q_u8(p);
        uint8x16_t diff = vdupq_n_u8(0);
        for (int i = 0; i < 8; ++i) diff = vmaxq_u8(diff, vabdq_u8(a, vld1q_u8(near[i])));
        const uint8x16_t busy = vcgeq_u8(diff, vdupq_n_u8((uint8_t)least));
        uint32x4_t use = vcgtq_u32(vreinterpretq_u32_u8(busy), vdupq_n_u32(0));
        use = vandq_u32(use, vcgtq_u32(vreinterpretq_u32_u8(a), vdupq_n_u32(0xffffffu)));
        use = vandq_u32(use, vdupq_n_u32(0xffffffu));
        /* Round half up, saturating the final step to 255. */
        const uint8x16_t high = vtstq_u8(a, vdupq_n_u8((uint8_t)(step / 2)));
        const uint8x16_t base = vbicq_u8(a, vdupq_n_u8((uint8_t)(step - 1)));
        const uint8x16_t rounded = vqaddq_u8(base, vandq_u8(high, vdupq_n_u8((uint8_t)step)));
        vst1q_u8(out + k, vbslq_u8(vreinterpretq_u8_u32(use), rounded, a));
        x += 3;
        continue;
      }
      if (!p[3]) continue;
      int busy = 0;
      for (int i = 0; i < 8 && !busy; ++i)
        for (int c = 0; c < 4; ++c) busy |= abs(p[c] - near[i][c]) >= least;
      if (!busy) continue;
      for (int c = 0; c < 3; ++c) {
        const int v = ((p[c] + step / 2) >> bits) << bits;
        out[k + c] = (uint8_t)qwc_min(v, 255);
      }
    }
  }
  free(saved);
  return 1;
}

static int has_palette(const uint8_t *rgba, size_t count) {
  uint32_t table[1024];
  uint8_t used[1024] = {0};
  int colors = 0;
  for (size_t i = 0; i < count; ++i) {
    uint32_t p;
    memcpy(&p, rgba + 4 * i, 4);
    unsigned at = (p * 0x9e3779b1u) >> 22;
    while (used[at] && table[at] != p) at = (at + 1) & 1023;
    if (used[at]) continue;
    if (++colors > 256) return 0;
    used[at] = 1;
    table[at] = p;
  }
  return 1;
}

static WebPEncodingError encode_lossless(const WebPConfig *config, WebPPicture *p,
                                         Progress *progress, qwc_encoded *out) {
  if (!p->use_argb && !WebPPictureYUVAToARGB(p)) return p->error_code;
  if (!p->argb) return VP8_ENC_ERROR_NULL_PARAMETER;
  const int w = p->width, h = p->height;
  const size_t count = (size_t)w * h;
  uint8_t *rgba = malloc(4 * count);
  if (!rgba) return VP8_ENC_ERROR_OUT_OF_MEMORY;
  const qwc_layout l = {4, 1, config->exact ? QWC_KEEP_ALPHA : QWC_CLEAR_HIDDEN};
  qwc_pack_rgb((const uint8_t *)p->argb, (ptrdiff_t)p->argb_stride * 4, w, h, l, rgba);
  WebPEncodingError error = VP8_ENC_ERROR_OUT_OF_MEMORY;
  /* 1 bit at 80 to 99, 2 at 60 to 79, 3 below: an error of 4 at most. */
  const int bits = qwc_min(3, (119 - config->near_lossless) / 20);
  const int reduce = config->near_lossless < 100 && !has_palette(rgba, count);
  const int effort = config->method < 2 ? 0 : config->method > 4 || config->quality >= 90 ? 2 : 1;
  const qw_encode_options options = {1, 100, effort};
  if (!report(progress, 15)) {
    free(rgba);
    return VP8_ENC_ERROR_USER_ABORT;
  }
  qw_encoder *encoder = qw_encoder_new();
  if (!encoder) {
    free(rgba);
    return VP8_ENC_ERROR_OUT_OF_MEMORY;
  }
  qw_encoder_set_threads(encoder, config->thread_level && !config->low_memory ? 0 : 1);
  qw_encoder_set_cache_limit(encoder, 0);
  qw_status status = qw_encoder_encode(encoder, rgba, w, h, 4 * (size_t)w, &options, &out->file,
                                       &out->size);
  /* Fewer colors do not always help the prediction. The smaller file wins. */
  if (!status && reduce) {
    uint8_t *file = NULL;
    size_t size = 0;
    status = simplify(rgba, w, h, bits) ? qw_encoder_encode(encoder, rgba, w, h, 4 * (size_t)w,
                                                            &options, &file, &size)
                                        : QW_ERR_OUT_OF_MEMORY;
    if (!status && size < out->size) {
      qw_free(out->file);
      out->file = file;
      out->size = size;
    } else {
      qw_free(file);
    }
  }
  qw_encoder_free(encoder);
  free(rgba);
  if (status) return status == QW_ERR_LIMIT ? VP8_ENC_ERROR_FILE_TOO_BIG : error;
  if (p->extra_info) memset(p->extra_info, 0, (size_t)((w + 15) / 16) * ((h + 15) / 16));
  if (p->stats) {
    WebPAuxStats *s = p->stats;
    s->coded_size = s->lossless_size = (int)out->size;
    for (int i = 0; i < 5; ++i) s->PSNR[i] = 99;
    qwc_file f;
    if (qwc_parse(out->file, out->size, 1, &f) || !describe_lossless(s, f.image, f.size, w, h))
      return VP8_ENC_ERROR_OUT_OF_MEMORY;
  }
  return VP8_ENC_OK;
}

/* ---- Entry points ---- */

int WebPEncode(const WebPConfig *config, WebPPicture *p) {
  if (!p) return 0;
  p->error_code = VP8_ENC_OK;
  if (!config) return qwc_fail(p, VP8_ENC_ERROR_NULL_PARAMETER);
  if (!WebPValidateConfig(config)) return qwc_fail(p, VP8_ENC_ERROR_INVALID_CONFIGURATION);
  if (p->width < 1 || p->height < 1 || p->width > WEBP_MAX_DIMENSION ||
      p->height > WEBP_MAX_DIMENSION)
    return qwc_fail(p, VP8_ENC_ERROR_BAD_DIMENSION);
  if (!p->writer) return qwc_fail(p, VP8_ENC_ERROR_NULL_PARAMETER);
  if (p->stats) memset(p->stats, 0, sizeof(*p->stats));
  Progress progress = {.picture = p, .to = 100};
  qwc_encoded out = {0};
  WebPEncodingError error = report(&progress, 1) ? VP8_ENC_OK : VP8_ENC_ERROR_USER_ABORT;
  if (!error)
    error = config->lossless ? encode_lossless(config, p, &progress, &out)
                             : encode_lossy(config, p, &progress, &out);
  progress.from = 0;
  progress.to = 100;
  if (!error && !report(&progress, 95)) error = VP8_ENC_ERROR_USER_ABORT;
  if (!error && !p->writer(out.file, out.size, p)) error = VP8_ENC_ERROR_BAD_WRITE;
  if (config->lossless) qw_free(out.file);
  else free(out.file);
  if (!error && !report(&progress, 100)) error = VP8_ENC_ERROR_USER_ABORT;
  return error ? qwc_fail(p, error) : 1;
}

/* Simple calls use the same compact preset as method 4. Borrow RGBA
 * whenever possible. Other layouts need one conversion, including bottom-up
 * images whose stride cannot be represented by the core's size_t pitch. */
static size_t encode(const uint8_t *pixels, int width, int height, int stride,
                     int channels, int blue_first, float quality, int lossless,
                     uint8_t **output) {
  if (!output) return 0;
  *output = NULL;
  if (!pixels || width < 1 || height < 1 || width > WEBP_MAX_DIMENSION ||
      height > WEBP_MAX_DIMENSION || !(quality >= 0 && quality <= 100) ||
      (stride > -channels * width && stride < channels * width))
    return 0;
  const qwc_layout layout = {channels, blue_first, channels == 4 ? QWC_KEEP_ALPHA : QWC_OPAQUE};
  const qwc_rgb_rows source = {pixels, stride, layout};
  qw_workspace workspace;
  qw_workspace_init(&workspace, 0);
  size_t bytes = 0;
  uint8_t *file = NULL;
  qw_status status;
  if (lossless) {
    const uint8_t *rgba = pixels;
    size_t pitch = (size_t)stride;
    uint8_t *converted = NULL;
    if (channels != 4 || blue_first || stride < 0) {
      pitch = 4u * width;
      converted = malloc(pitch * height);
      if (!converted) return 0;
      qwc_pack_rgb(pixels, stride, width, height, source.layout, converted);
      rgba = converted;
    }
    status = qw_vp8l_write(&workspace, 1, 1, rgba, width, height, pitch, &file, &bytes);
    free(converted);
  } else {
    status = qw_vp8_write_from(&workspace, 1, 1, &source, qwc_convert_rgb, width, height,
                               (int)(quality + .5f), &file, &bytes);
  }
  qw_workspace_clear(&workspace);
  if (status) return 0;
  *output = file;
  return bytes;
}

enum { LOSSLESS_QUALITY = 70 };

size_t WebPEncodeRGB(const uint8_t *rgb, int width, int height, int stride, float quality,
                     uint8_t **output) {
  return encode(rgb, width, height, stride, 3, 0, quality, 0, output);
}
size_t WebPEncodeBGR(const uint8_t *bgr, int width, int height, int stride, float quality,
                     uint8_t **output) {
  return encode(bgr, width, height, stride, 3, 1, quality, 0, output);
}
size_t WebPEncodeRGBA(const uint8_t *rgba, int width, int height, int stride, float quality,
                      uint8_t **output) {
  return encode(rgba, width, height, stride, 4, 0, quality, 0, output);
}
size_t WebPEncodeBGRA(const uint8_t *bgra, int width, int height, int stride, float quality,
                      uint8_t **output) {
  return encode(bgra, width, height, stride, 4, 1, quality, 0, output);
}
size_t WebPEncodeLosslessRGB(const uint8_t *rgb, int width, int height, int stride,
                             uint8_t **output) {
  return encode(rgb, width, height, stride, 3, 0, LOSSLESS_QUALITY, 1, output);
}
size_t WebPEncodeLosslessBGR(const uint8_t *bgr, int width, int height, int stride,
                             uint8_t **output) {
  return encode(bgr, width, height, stride, 3, 1, LOSSLESS_QUALITY, 1, output);
}
size_t WebPEncodeLosslessRGBA(const uint8_t *rgba, int width, int height, int stride,
                              uint8_t **output) {
  return encode(rgba, width, height, stride, 4, 0, LOSSLESS_QUALITY, 1, output);
}
size_t WebPEncodeLosslessBGRA(const uint8_t *bgra, int width, int height, int stride,
                              uint8_t **output) {
  return encode(bgra, width, height, stride, 4, 1, LOSSLESS_QUALITY, 1, output);
}
