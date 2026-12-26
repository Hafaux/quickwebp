/* Public still-image adapters. One caller owns each context and its cache. */
#include "core/frame.h"
#if !defined(QUICKWEBP_NO_LOSSY) && !defined(QUICKWEBP_NO_DECODE)
#include "vp8/opacity.h"
#endif

#include <stdlib.h>
#include <string.h>

#if defined(__APPLE__) && !defined(QUICKWEBP_NO_THREADS)
#include <unistd.h>

/* A child cannot reuse the parent's libdispatch queues. Record the process
 * once, without leaving an atfork callback behind when a plugin unloads. */
static pid_t load_pid;
__attribute__((constructor)) static void remember_process(void) {
  load_pid = getpid();
}
#endif

struct qw_encoder {
  qw_workspace mem;
  int map_alpha;
  uint8_t lut[256];
  int workers;
};

struct qw_decoder {
  qw_workspace mem;
  int workers;
  size_t pixel_limit;
  size_t input_limit;
};

const char *qw_status_str(qw_status status) {
  switch (status) {
    case QW_OK: return "Success";
    case QW_ERR_INVALID_ARG: return "Invalid argument";
    case QW_ERR_OUT_OF_MEMORY: return "Out of memory";
    case QW_ERR_INVALID_DATA: return "Invalid or truncated WebP data";
    case QW_ERR_UNSUPPORTED: return "Unsupported WebP feature or disabled codec";
    case QW_ERR_LIMIT: return "Resource or bitstream limit exceeded";
    case QW_ERR_DIMENSIONS: return "Dimensions exceed the WebP format limit";
    case QW_ERR_PARTITION: return "VP8 partition size limit exceeded";
    case QW_ERR_OUTPUT: return "Output storage refused";
    default: return "Unknown QuickWebP status";
  }
}

void qw_free(void *p) { free(p); }

static int valid_surface(int w, int h, size_t stride, int limit) {
  if (w < 1 || h < 1 || w > limit || h > limit) return 0;
  const size_t row = 4u * w;
  return stride >= row && stride <= (size_t)PTRDIFF_MAX / h;
}

int qw_call_workers(int workers) {
#ifdef QUICKWEBP_NO_THREADS
  (void)workers;
  return 1;
#else
#ifdef __APPLE__
  if (workers != 1 && getpid() != load_pid) return 1;
#endif
  return workers == 0 ? QW_MAX_WORKERS : workers;
#endif
}

static void encoder_init(qw_encoder *e) {
  qw_workspace_init(&e->mem, QW_DEFAULT_CACHE_LIMIT);
  e->map_alpha = 0;
  e->workers = 0;
}

qw_encoder *qw_encoder_new(void) {
  qw_encoder *e = malloc(sizeof(*e));
  if (e) encoder_init(e);
  return e;
}

void qw_encoder_free(qw_encoder *e) {
  if (e) qw_workspace_clear(&e->mem);
  free(e);
}

qw_status qw_encoder_set_threads(qw_encoder *e, int n) {
  if (!e || (unsigned)n > QW_MAX_WORKERS) return QW_ERR_INVALID_ARG;
  e->workers = n;
  return QW_OK;
}

qw_status qw_encoder_set_cache_limit(qw_encoder *e, size_t bytes) {
  if (!e) return QW_ERR_INVALID_ARG;
  qw_workspace_trim(&e->mem, bytes);
  return QW_OK;
}

qw_status qw_encoder_set_alpha_lut(qw_encoder *e, const uint8_t *table) {
  if (!e) return QW_ERR_INVALID_ARG;
  e->map_alpha = table != NULL;
  if (table) memcpy(e->lut, table, 256);
  return QW_OK;
}

qw_status qw_encoder_set_alpha_levels(qw_encoder *e, int levels) {
  if (!e || levels < 2 || levels > 256) return QW_ERR_INVALID_ARG;
  int intervals = levels - 1;
  e->map_alpha = levels != 256;
  if (e->map_alpha) {
    for (int i = 0; i < 256; ++i) {
      int j = (i * intervals + 127) / 255;
      e->lut[i] = (uint8_t)((j * 255 + intervals / 2) / intervals);
    }
  }
  return QW_OK;
}

static const qw_encode_options defaults = QW_ENCODE_OPTIONS_INIT;

static qw_status save(qw_encoder *e, const uint8_t *rgba, int width, int height,
                       size_t stride, const qw_encode_options *options,
                       uint8_t **out, size_t *bytes) {
  if (out) *out = NULL;
  if (bytes) *bytes = 0;
  if (!options) options = &defaults;
  if (!e || !rgba || !out || !bytes || (unsigned)options->lossless > 1 ||
      (unsigned)options->quality > 100 ||
      (unsigned)options->effort > 1u + (unsigned)options->lossless)
    return QW_ERR_INVALID_ARG;
  int limit = options->lossless ? QW_MAX_DIMENSION : QW_LOSSY_MAX_DIMENSION;
  if (width > limit || height > limit) return QW_ERR_DIMENSIONS;
  if (!valid_surface(width, height, stride, limit)) return QW_ERR_INVALID_ARG;
  const int workers = qw_call_workers(e->workers);
  if (options->lossless) {
#ifdef QUICKWEBP_NO_LOSSLESS
    return QW_ERR_UNSUPPORTED;
#else
    return qw_vp8l_write(&e->mem, workers, options->effort, rgba, width,
                         height, stride, out, bytes);
#endif
  }
#ifdef QUICKWEBP_NO_LOSSY
  return QW_ERR_UNSUPPORTED;
#else
  return qw_vp8_write(&e->mem, workers, options->effort, rgba, width, height,
                      stride, options->quality, e->map_alpha ? e->lut : NULL,
                      out, bytes);
#endif
}

qw_status qw_encoder_encode_to(qw_encoder *e, const uint8_t *src, int w, int h,
                                 size_t stride, const qw_encode_options *options,
                                 qw_reserve_fn reserve, void *ctx, size_t *written) {
  if (written) *written = 0;
  if (!e || !reserve || !written || e->mem.reserve) return QW_ERR_INVALID_ARG;
  e->mem.reserve = reserve;
  e->mem.reserve_context = ctx;
  e->mem.refused = 0;
  uint8_t *data;
  qw_status status = save(e, src, w, h, stride, options, &data, written);
  e->mem.reserve = NULL;
  e->mem.reserve_context = NULL;
  if (e->mem.refused) status = QW_ERR_OUTPUT;
  if (status) *written = 0;
  return status;
}

qw_status qw_encoder_encode(qw_encoder *e, const uint8_t *src, int w, int h,
                              size_t pitch, const qw_encode_options *options,
                              uint8_t **dst, size_t *n) {
  if (e && e->mem.reserve) {
    if (dst) *dst = NULL;
    if (n) *n = 0;
    return QW_ERR_INVALID_ARG;
  }
  return save(e, src, w, h, pitch, options, dst, n);
}

#ifndef QUICKWEBP_NO_DECODE
static void decoder_init(qw_decoder *d) {
  qw_workspace_init(&d->mem, QW_DEFAULT_CACHE_LIMIT);
  d->mem.budget = QW_DEFAULT_MAX_WORKSPACE_BYTES;
  d->workers = 0;
  d->pixel_limit = QW_DEFAULT_MAX_PIXELS;
  d->input_limit = QW_DEFAULT_MAX_INPUT_BYTES;
}

qw_decoder *qw_decoder_new(void) {
  qw_decoder *d = malloc(sizeof(*d));
  if (d) decoder_init(d);
  return d;
}

void qw_decoder_free(qw_decoder *d) {
  if (d) qw_workspace_clear(&d->mem);
  free(d);
}

qw_status qw_decoder_set_threads(qw_decoder *d, int n) {
  if (!d || (unsigned)n > QW_MAX_WORKERS) return QW_ERR_INVALID_ARG;
  d->workers = n;
  return QW_OK;
}

qw_status qw_decoder_set_cache_limit(qw_decoder *d, size_t bytes) {
  if (!d) return QW_ERR_INVALID_ARG;
  qw_workspace_trim(&d->mem, bytes);
  return QW_OK;
}

qw_status qw_decoder_set_limits(qw_decoder *d, size_t pixels, size_t input,
                                  size_t workspace) {
  if (!d || !pixels || !input || !workspace) return QW_ERR_INVALID_ARG;
  if (workspace < d->mem.allocated) qw_workspace_clear(&d->mem);
  d->pixel_limit = pixels;
  d->input_limit = input;
  d->mem.budget = workspace;
  return QW_OK;
}

static qw_status prepare(qw_decoder *d, const uint8_t *data, size_t size,
                          qw_frame *f) {
  if (!d || !data) return QW_ERR_INVALID_ARG;
  if (size > d->input_limit) return QW_ERR_LIMIT;
  qw_status st = qw_parse(data, size, f);
  if (st) return st;
  if ((size_t)f->width * f->height > d->pixel_limit) return QW_ERR_LIMIT;
  return QW_OK;
}

#ifndef QUICKWEBP_NO_LOSSY
typedef struct {
  qw_workspace *m;
  const qw_frame *f;
  uint8_t *mask;
  int jobs;
} ReadMask;

static qw_status read_mask(void *context) {
  ReadMask *r = context;
  const qw_frame *f = r->f;
  return qw_opacity_read(r->m, r->jobs, f->alpha, f->alpha_size, r->mask,
                         f->width, f->height);
}
#endif

static qw_status render(qw_decoder *d, const qw_frame *f, uint8_t *dst,
                         size_t stride) {
  qw_workspace *m = &d->mem;
  const int w = f->width, h = f->height, jobs = qw_call_workers(d->workers);
  if (f->lossless) {
#ifdef QUICKWEBP_NO_LOSSLESS
    return QW_ERR_UNSUPPORTED;
#else
    return qw_vp8l_read(m, jobs, f, dst, stride);
#endif
  }
#ifdef QUICKWEBP_NO_LOSSY
  (void)w;
  (void)h;
  return QW_ERR_UNSUPPORTED;
#else
  if (!f->alpha) return qw_vp8_read(m, jobs, f, dst, stride, NULL);
  const size_t n = (size_t)w * h;
  /* A raw plane needs neither a copy nor scratch storage. Ignore the
   * reserved high bits and allow preprocessing values 0 and 1. */
  if (f->alpha_size > n && !(f->alpha[0] & 0x2f)) {
    qw_alpha alpha = {.plane = f->alpha + 1};
    return qw_vp8_read(m, jobs, f, dst, stride, &alpha);
  }
  uint8_t *mask = qw_scratch(m, n);
  if (!mask) return QW_ERR_OUT_OF_MEMORY;
  ReadMask task = {m, f, mask, jobs};
  qw_alpha alpha = {.plane = mask};
  int color_jobs = jobs;
  qw_status st = QW_OK;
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
  qw_drop(m, mask);
  return st;
#endif
}

static qw_status decode(qw_decoder *d, const qw_frame *f, uint8_t *dst,
                         size_t stride) {
  qw_workspace *m = &d->mem;
  m->exceeded = m->skip_optional = 0;
  qw_status status = render(d, f, dst, stride);
  /* A cached block larger than requested, or speculative acceleration,
   * can crowd out a required allocation. Retry from an empty cache. */
  if ((status == QW_ERR_OUT_OF_MEMORY || status == QW_ERR_LIMIT) &&
      m->exceeded) {
    qw_workspace_clear(m);
    m->exceeded = 0;
    m->skip_optional = 1;
    status = render(d, f, dst, stride);
    m->skip_optional = 0;
    if (status == QW_ERR_OUT_OF_MEMORY && m->exceeded) status = QW_ERR_LIMIT;
  }
  return status;
}

qw_status qw_decoder_decode(qw_decoder *d, const uint8_t *data, size_t size,
                              uint8_t *dst, int w, int h, size_t stride) {
  if (!dst || !valid_surface(w, h, stride, QW_MAX_DIMENSION))
    return QW_ERR_INVALID_ARG;
  qw_frame frame;
  qw_status st = prepare(d, data, size, &frame);
  if (st) return st;
  if (frame.width != w || frame.height != h) return QW_ERR_INVALID_ARG;
  uintptr_t a = (uintptr_t)data, b = (uintptr_t)dst;
  if (b >= a ? b - a < size : a - b < stride * (h - 1) + 4u * w)
    return QW_ERR_INVALID_ARG;
  return decode(d, &frame, dst, stride);
}

/* A few damaged bytes can claim a large image. If there are so few, make sure that the
 * headers are fine before allocating the output. */
static qw_status check_headers(qw_decoder *d, const qw_frame *f) {
  if ((size_t)f->width * f->height / 64 <= f->size) return QW_OK;
  d->mem.exceeded = 0;
#ifndef QUICKWEBP_NO_LOSSLESS
  if (f->lossless) return qw_vp8l_check(&d->mem, f);
#endif
#ifndef QUICKWEBP_NO_LOSSY
  if (!f->lossless) return qw_vp8_check(f);
#endif
  return QW_ERR_UNSUPPORTED;
}

static qw_status check(qw_decoder *d, const uint8_t *data, size_t size, qw_frame *f) {
  qw_status st = prepare(d, data, size, f);
  if (!st) st = check_headers(d, f);
  if (st == QW_ERR_OUT_OF_MEMORY && d->mem.exceeded) st = QW_ERR_LIMIT;
  return st;
}

qw_status qw_decoder_check(qw_decoder *d, const uint8_t *data, size_t size, int *width,
                           int *height) {
  qw_frame frame;
  qw_status st = check(d, data, size, &frame);
  if (st) return st;
  if (width) *width = frame.width;
  if (height) *height = frame.height;
  return QW_OK;
}

qw_status qw_decoder_decode_alloc(qw_decoder *d, const uint8_t *data,
                                    size_t size, uint8_t **out, int *width,
                                    int *height) {
  if (!out) return QW_ERR_INVALID_ARG;
  *out = NULL;
  qw_frame frame;
  qw_status st = check(d, data, size, &frame);
  if (st) return st;
  const size_t stride = 4u * frame.width;
  uint8_t *pixels = malloc(stride * frame.height);
  if (!pixels) return QW_ERR_OUT_OF_MEMORY;
  st = decode(d, &frame, pixels, stride);
  if (st) {
    free(pixels);
    return st;
  }
  *out = pixels;
  if (width) *width = frame.width;
  if (height) *height = frame.height;
  return QW_OK;
}
#endif
