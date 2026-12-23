/* Public still-image adapters. One caller owns each context and its cache. */
#include "core/frame.h"
#if !defined(QUICKWEBP_NO_LOSSY) && !defined(QUICKWEBP_NO_DECODE)
#include "vp8/opacity.h"
#endif

#include <stdlib.h>
#include <string.h>

struct wll_encoder {
  wll_mem mem;
  int map_alpha;
  uint8_t lut[256];
  int level;
  int workers;
};

struct wll_decoder {
  wll_mem mem;
  int workers;
  size_t pixel_limit;
  size_t input_limit;
};

const char *wll_status_str(wll_status status) {
  switch (status) {
    case WLL_OK: return "Success";
    case WLL_ERR_INVALID_ARG: return "Invalid argument";
    case WLL_ERR_OUT_OF_MEMORY: return "Out of memory";
    case WLL_ERR_INVALID_DATA: return "Invalid or truncated WebP data";
    case WLL_ERR_UNSUPPORTED: return "Unsupported WebP feature or disabled codec";
    case WLL_ERR_LIMIT: return "Resource or bitstream limit exceeded";
    case WLL_ERR_DIMENSIONS: return "Dimensions exceed the WebP format limit";
    case WLL_ERR_PARTITION: return "VP8 partition size limit exceeded";
    case WLL_ERR_OUTPUT: return "Output storage refused";
    default: return "Unknown QuickWebP status";
  }
}

void wll_free(void *p) { free(p); }

static int valid_surface(int w, int h, size_t stride, int limit) {
  if (w < 1 || h < 1 || w > limit || h > limit) return 0;
  const size_t row = 4u * w;
  return stride >= row && stride <= (size_t)PTRDIFF_MAX / h;
}

static int concurrency(int workers) {
#ifdef QUICKWEBP_NO_THREADS
  (void)workers;
  return 1;
#else
  return workers == 0 ? WLL_MAX_WORKERS : workers;
#endif
}

static void encoder_init(wll_encoder *e) {
  wll_mem_init(&e->mem, WLL_DEFAULT_CACHE_LIMIT);
  e->map_alpha = 0;
  e->level = WLL_LEVEL_FAST;
  e->workers = concurrency(0);
}

wll_encoder *wll_encoder_new(void) {
  wll_encoder *e = malloc(sizeof(*e));
  if (e) encoder_init(e);
  return e;
}

void wll_encoder_free(wll_encoder *e) {
  if (e) wll_mem_release(&e->mem);
  free(e);
}

wll_status wll_encoder_set_threads(wll_encoder *e, int n) {
  if (!e || (unsigned)n > WLL_MAX_WORKERS) return WLL_ERR_INVALID_ARG;
  e->workers = concurrency(n);
  return WLL_OK;
}

wll_status wll_encoder_set_level(wll_encoder *e, int level) {
  if (!e || (unsigned)level > WLL_LEVEL_COMPACT) return WLL_ERR_INVALID_ARG;
  e->level = level;
  return WLL_OK;
}

wll_status wll_encoder_set_cache_limit(wll_encoder *e, size_t bytes) {
  if (!e) return WLL_ERR_INVALID_ARG;
  wll_mem_set_limit(&e->mem, bytes);
  return WLL_OK;
}

wll_status wll_encoder_set_alpha_lut(wll_encoder *e, const uint8_t *table) {
  if (!e) return WLL_ERR_INVALID_ARG;
  e->map_alpha = table != NULL;
  if (table) memcpy(e->lut, table, 256);
  return WLL_OK;
}

wll_status wll_encoder_set_alpha_levels(wll_encoder *e, int levels) {
  if (!e || levels < 2 || levels > 256) return WLL_ERR_INVALID_ARG;
  int intervals = levels - 1;
  e->map_alpha = levels != 256;
  if (e->map_alpha) {
    for (int i = 0; i < 256; ++i) {
      int j = (i * intervals + 127) / 255;
      e->lut[i] = (uint8_t)((j * 255 + intervals / 2) / intervals);
    }
  }
  return WLL_OK;
}

static wll_status save(wll_encoder *e, const uint8_t *rgba, int width, int height,
                       size_t stride, int preset, int quality,
                       uint8_t **out, size_t *bytes) {
  if (out) *out = NULL;
  if (bytes) *bytes = 0;
  if (!e || !rgba || !out || !bytes || (unsigned)quality > 100 ||
      !valid_surface(width, height, stride,
                     preset < 0 ? WLL_MAX_DIMENSION : WLL_LOSSY_MAX_DIMENSION))
    return WLL_ERR_INVALID_ARG;
  if (preset < 0) {
#ifdef QUICKWEBP_NO_LOSSLESS
    return WLL_ERR_UNSUPPORTED;
#else
    return qw_vp8l_write(&e->mem, e->workers, e->level, rgba, width, height,
                         stride, out, bytes);
#endif
  }
#ifdef QUICKWEBP_NO_LOSSY
  return WLL_ERR_UNSUPPORTED;
#else
  return qw_vp8_write(&e->mem, e->workers, preset, rgba, width, height,
                      stride, quality, e->map_alpha ? e->lut : NULL, out, bytes);
#endif
}

wll_status wll_encoder_encode_to(wll_encoder *e, const uint8_t *src, int w, int h,
                                 size_t stride, wll_mode mode, int quality,
                                 wll_reserve_fn reserve, void *ctx, size_t *written) {
  if (written) *written = 0;
  if (!e || !src || !reserve || !written || (unsigned)mode > WLL_MODE_LOSSY_COMPACT ||
      (mode == WLL_MODE_LOSSLESS && quality != 0) || e->mem.reserve)
    return WLL_ERR_INVALID_ARG;
  int limit = mode ? WLL_LOSSY_MAX_DIMENSION : WLL_MAX_DIMENSION;
  if (w > limit || h > limit) return WLL_ERR_DIMENSIONS;
  e->mem.reserve = reserve;
  e->mem.reserve_context = ctx;
  e->mem.refused = 0;
  uint8_t *data;
  wll_status status = save(e, src, w, h, stride, (int)mode - 1, quality, &data, written);
  e->mem.reserve = NULL;
  e->mem.reserve_context = NULL;
  if (e->mem.refused) status = WLL_ERR_OUTPUT;
  if (status) *written = 0;
  return status;
}

static wll_status once(const uint8_t *rgba, int width, int height,
                       size_t stride, int preset, int quality,
                       uint8_t **out, size_t *bytes) {
  wll_encoder e;
  encoder_init(&e);
  wll_status st = save(&e, rgba, width, height, stride, preset, quality, out, bytes);
  wll_mem_release(&e.mem);
  return st;
}

wll_status wll_encoder_encode(wll_encoder *e, const uint8_t *src, int w, int h,
                              size_t pitch, uint8_t **dst, size_t *n) {
  return save(e, src, w, h, pitch, -1, 0, dst, n);
}

wll_status wll_encode_rgba(const uint8_t *src, int w, int h, size_t pitch,
                           uint8_t **dst, size_t *n) {
  return once(src, w, h, pitch, -1, 0, dst, n);
}

wll_status wll_encoder_encode_lossy(wll_encoder *e, const uint8_t *src, int w,
                                    int h, size_t pitch, int quality,
                                    uint8_t **dst, size_t *n) {
  return save(e, src, w, h, pitch, 0, quality, dst, n);
}

wll_status wll_encode_lossy_rgba(const uint8_t *src, int w, int h, size_t pitch,
                                 int quality, uint8_t **dst, size_t *n) {
  return once(src, w, h, pitch, 0, quality, dst, n);
}

wll_status wll_encoder_encode_lossy_compact(wll_encoder *e, const uint8_t *src,
                                            int w, int h, size_t pitch,
                                            int quality, uint8_t **dst,
                                            size_t *n) {
  return save(e, src, w, h, pitch, 1, quality, dst, n);
}

wll_status wll_encode_lossy_compact_rgba(const uint8_t *src, int w, int h,
                                         size_t pitch, int quality,
                                         uint8_t **dst, size_t *n) {
  return once(src, w, h, pitch, 1, quality, dst, n);
}

#ifndef QUICKWEBP_NO_DECODE
static void decoder_init(wll_decoder *d) {
  wll_mem_init(&d->mem, WLL_DEFAULT_CACHE_LIMIT);
  d->mem.budget = WLL_DEFAULT_MAX_WORKSPACE_BYTES;
  d->workers = concurrency(0);
  d->pixel_limit = WLL_DEFAULT_MAX_PIXELS;
  d->input_limit = WLL_DEFAULT_MAX_INPUT_BYTES;
}

wll_decoder *wll_decoder_new(void) {
  wll_decoder *d = malloc(sizeof(*d));
  if (d) decoder_init(d);
  return d;
}

void wll_decoder_free(wll_decoder *d) {
  if (d) wll_mem_release(&d->mem);
  free(d);
}

wll_status wll_decoder_set_threads(wll_decoder *d, int n) {
  if (!d || (unsigned)n > WLL_MAX_WORKERS) return WLL_ERR_INVALID_ARG;
  d->workers = concurrency(n);
  return WLL_OK;
}

wll_status wll_decoder_set_cache_limit(wll_decoder *d, size_t bytes) {
  if (!d) return WLL_ERR_INVALID_ARG;
  wll_mem_set_limit(&d->mem, bytes);
  return WLL_OK;
}

wll_status wll_decoder_set_limits(wll_decoder *d, size_t pixels, size_t input,
                                  size_t workspace) {
  if (!d || !pixels || !input || !workspace) return WLL_ERR_INVALID_ARG;
  if (workspace < d->mem.allocated) wll_mem_release(&d->mem);
  d->pixel_limit = pixels;
  d->input_limit = input;
  d->mem.budget = workspace;
  return WLL_OK;
}

static wll_status prepare(wll_decoder *d, const uint8_t *data, size_t size,
                          qw_frame *f) {
  if (!d || !data) return WLL_ERR_INVALID_ARG;
  if (size > d->input_limit) return WLL_ERR_LIMIT;
  wll_status st = qw_parse(data, size, f);
  if (st) return st;
  if ((size_t)f->width * f->height > d->pixel_limit) return WLL_ERR_LIMIT;
  return WLL_OK;
}

#ifndef QUICKWEBP_NO_LOSSY
typedef struct {
  wll_mem *m;
  const qw_frame *f;
  uint8_t *mask;
  int jobs;
} ReadMask;

static wll_status read_mask(void *context) {
  ReadMask *r = context;
  const qw_frame *f = r->f;
  return qw_opacity_read(r->m, r->jobs, f->alpha, f->alpha_size, r->mask,
                         f->width, f->height);
}
#endif

static wll_status render(wll_decoder *d, const qw_frame *f, uint8_t *dst,
                         size_t stride) {
  wll_mem *m = &d->mem;
  const int w = f->width, h = f->height, jobs = d->workers;
  if (f->lossless) {
#ifdef QUICKWEBP_NO_LOSSLESS
    return WLL_ERR_UNSUPPORTED;
#else
    return qw_vp8l_read(m, jobs, f, dst, stride);
#endif
  }
#ifdef QUICKWEBP_NO_LOSSY
  (void)w;
  (void)h;
  return WLL_ERR_UNSUPPORTED;
#else
  if (!f->alpha) return qw_vp8_read(m, jobs, f, dst, stride, NULL);
  const size_t n = (size_t)w * h;
  /* A raw plane needs neither a copy nor scratch storage. Ignore the
   * reserved high bits and allow preprocessing values 0 and 1. */
  if (f->alpha_size > n && !(f->alpha[0] & 0x2f)) {
    qw_alpha alpha = {.plane = f->alpha + 1};
    return qw_vp8_read(m, jobs, f, dst, stride, &alpha);
  }
  uint8_t *mask = wll_mem_alloc(m, n);
  if (!mask) return WLL_ERR_OUT_OF_MEMORY;
  ReadMask task = {m, f, mask, jobs};
  qw_alpha alpha = {.plane = mask};
  int color_jobs = jobs;
  wll_status st = WLL_OK;
#ifndef QUICKWEBP_NO_THREADS
  if (jobs > 1 && n >= 4096 && !m->skip_optional) {
    /* The common ALPH decoder writes green directly into the mask.
     * Reserve one worker for it and leave the rest for color. */
    task.jobs = 1;
    color_jobs -= task.jobs;
    alpha.load = read_mask;
    alpha.context = &task;
  } else
#endif
  {
    /* On the tight-budget retry only one set of scratch buffers is live. */
    st = read_mask(&task);
  }
  if (!st) st = qw_vp8_read(m, color_jobs, f, dst, stride, &alpha);
  if (!st && alpha.pending)
    qw_opacity_merge(jobs, mask, w, alpha.pending, dst, stride);
  wll_mem_free(m, mask);
  return st;
#endif
}

static wll_status decode(wll_decoder *d, const qw_frame *f, uint8_t *dst,
                         size_t stride) {
  wll_mem *m = &d->mem;
  m->exceeded = m->skip_optional = 0;
  wll_status status = render(d, f, dst, stride);
  /* A cached block larger than requested, or speculative acceleration,
   * can crowd out a required allocation. Retry from an empty cache. */
  if ((status == WLL_ERR_OUT_OF_MEMORY || status == WLL_ERR_LIMIT) &&
      m->exceeded) {
    wll_mem_release(m);
    m->exceeded = 0;
    m->skip_optional = 1;
    status = render(d, f, dst, stride);
    m->skip_optional = 0;
    if (status == WLL_ERR_OUT_OF_MEMORY && m->exceeded) status = WLL_ERR_LIMIT;
  }
  return status;
}

wll_status wll_decoder_decode(wll_decoder *d, const uint8_t *data, size_t size,
                              uint8_t *dst, int w, int h, size_t stride) {
  if (!dst || !valid_surface(w, h, stride, WLL_MAX_DIMENSION))
    return WLL_ERR_INVALID_ARG;
  qw_frame frame;
  wll_status st = prepare(d, data, size, &frame);
  if (st) return st;
  if (frame.width != w || frame.height != h) return WLL_ERR_INVALID_ARG;
  uintptr_t a = (uintptr_t)data, b = (uintptr_t)dst;
  if (b >= a ? b - a < size : a - b < stride * (h - 1) + 4u * w)
    return WLL_ERR_INVALID_ARG;
  return decode(d, &frame, dst, stride);
}

wll_status wll_decoder_decode_alloc(wll_decoder *d, const uint8_t *data,
                                    size_t size, uint8_t **out, int *width,
                                    int *height) {
  if (!out) return WLL_ERR_INVALID_ARG;
  *out = NULL;
  qw_frame frame;
  wll_status st = prepare(d, data, size, &frame);
  if (st) return st;
  const size_t stride = 4u * frame.width;
  uint8_t *pixels = malloc(stride * frame.height);
  if (!pixels) return WLL_ERR_OUT_OF_MEMORY;
  st = decode(d, &frame, pixels, stride);
  if (st) {
    free(pixels);
    return st;
  }
  *out = pixels;
  if (width) *width = frame.width;
  if (height) *height = frame.height;
  return WLL_OK;
}

wll_status wll_decode_rgba(const uint8_t *data, size_t size, uint8_t **out,
                           int *width, int *height) {
  wll_decoder d;
  decoder_init(&d);
  wll_status st = wll_decoder_decode_alloc(&d, data, size, out, width, height);
  wll_mem_release(&d.mem);
  return st;
}
#endif
