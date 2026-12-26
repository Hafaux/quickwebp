/* SPDX-License-Identifier: Apache-2.0 */
/* The decoding calls. Complete images in a packed mode without special options go
 * to the QuickWebP decoder. All others use the row readers, which also find the
 * status of damaged files. */
#include <stdlib.h>
#include <string.h>

#include "output.h"

/* ---- Complete images ---- */

static int is_plain(const WebPDecoderOptions *o) {
  return !o || (!o->bypass_filtering && !o->no_fancy_upsampling && !o->use_cropping &&
                !o->use_scaling && o->dithering_strength <= 0 &&
                o->alpha_dithering_strength <= 0);
}

/* A few damaged bytes can claim a large image. If there are so few, look at everything
 * before the pixels, so that they cannot claim the memory as well. */
static VP8StatusCode check_headers(const qwc_file *f) {
  if ((size_t)f->width * f->height / 64 <= f->size) return VP8_STATUS_OK;
  if (!f->lossless) return qwc_vp8_check(f);
  qwc_vp8l *d = qwc_vp8l_new(f->width, f->height);
  const VP8StatusCode status =
      d ? qwc_vp8l_headers(d, f->image, f->size, f->available) : VP8_STATUS_OUT_OF_MEMORY;
  qwc_vp8l_free(d);
  return status;
}

/* Returns VP8_STATUS_SUSPENDED if the row readers must do it. For lossy files they also
 * find out which error it is. Allocates the output. */
static VP8StatusCode decode_plain(const uint8_t *data, size_t size, const qwc_file *f,
                                  const WebPDecoderOptions *o, WebPDecBuffer *out) {
  if (!is_plain(o) || !WebPIsRGBMode(out->colorspace)) return VP8_STATUS_SUSPENDED;
  const VP8StatusCode ready = qwc_buffer_prepare(f, o, out);
  if (ready) return ready;
  qw_decoder *d = qw_decoder_new();
  if (!d) return VP8_STATUS_SUSPENDED;
  if (f->lossless) {
    data = f->image;
    size = f->size;
  }
  const int w = f->width, h = f->height;
  const WebPRGBABuffer *b = &out->u.RGBA;
  /* 4-byte modes are converted in place, unless reading the output is slow. */
  const int direct = qwc_bytes_per_pixel(out->colorspace) == 4 && b->stride > 0 &&
                     (out->is_external_memory < 2 || out->colorspace == MODE_RGBA);
  const size_t stride = direct ? (size_t)b->stride : 4 * (size_t)w;
  uint8_t *rgba = direct ? b->rgba : malloc(stride * h);
  qw_decoder_set_threads(d, o && o->use_threads ? 0 : 1);
  qw_decoder_set_limits(d, SIZE_MAX, SIZE_MAX, SIZE_MAX);
  const qw_status status =
      rgba ? qw_decoder_decode(d, data, size, rgba, w, h, stride) : QW_ERR_OUT_OF_MEMORY;
  const int ok = status == QW_OK;
  qw_decoder_free(d);
  if (ok) {
    const int flip = o && o->flip;
    if (!direct || out->colorspace != MODE_RGBA) {
      for (int y = 0; y < h; ++y) {
        const int row = !direct && flip ? h - 1 - y : y;
        qwc_pack_row(out->colorspace, rgba + y * stride, b->rgba + (ptrdiff_t)row * b->stride, w);
      }
    }
    if (direct && flip) {
      uint8_t swap[1024];
      for (int y = 0; y < h / 2; ++y) {
        uint8_t *p = rgba + y * stride, *q = rgba + (h - 1 - y) * stride;
        for (size_t at = 0, n; at < 4 * (size_t)w; at += n) {
          n = 4 * (size_t)w - at;
          if (n > sizeof(swap)) n = sizeof(swap);
          memcpy(swap, p + at, n);
          memcpy(p + at, q + at, n);
          memcpy(q + at, swap, n);
        }
      }
    }
  }
  if (!direct) free(rgba);
  if (ok) return VP8_STATUS_OK;
  return f->lossless && status == QW_ERR_INVALID_DATA ? VP8_STATUS_BITSTREAM_ERROR
                                                      : VP8_STATUS_SUSPENDED;
}

/* ---- Rows ---- */

typedef struct {
  qwc_vp8 *lossy;
  qwc_vp8l *lossless;
  uint8_t *alpha;
  qwc_sink sink;
  int dithered; /* chroma rows */
  int dithering;
  WebPDecBuffer *flipped; /* the output while it is written upside down */
} Reader;

/* Without `restore` the output keeps describing the rows written so far. */
static void reader_free(Reader *r, int restore) {
  if (r->flipped && restore) qwc_buffer_flip(r->flipped);
  qwc_vp8_free(r->lossy);
  qwc_vp8l_free(r->lossless);
  free(r->alpha);
  qwc_sink_free(&r->sink);
  memset(r, 0, sizeof(*r));
}

/* Strong downsampling already smooths block edges. The threshold is based
 * on the coded frame, even when only a crop is being scaled. */
static int skip_loop_filter(const qwc_file *f, const WebPDecoderOptions *o) {
  if (!o) return 0;
  if (o->bypass_filtering) return 1;
  if (!o->use_scaling) return 0;
  int w = o->scaled_width, h = o->scaled_height;
  if (!qwc_scaled_size(o->use_cropping ? o->crop_width : f->width,
                       o->use_cropping ? o->crop_height : f->height, &w, &h))
    return 0;
  return w < f->width * 3 / 4 && h < f->height * 3 / 4;
}

/* Allocates the output, too. Suspends until enough headers are present, and can then be
 * called again. */
static VP8StatusCode reader_open(Reader *r, const qwc_file *f, const WebPDecoderOptions *o,
                                 WebPDecBuffer *out) {
  VP8StatusCode status;
  if (f->lossless) {
    if (!r->lossless) r->lossless = qwc_vp8l_new(f->width, f->height);
    if (!r->lossless) return VP8_STATUS_OUT_OF_MEMORY;
    status = qwc_vp8l_headers(r->lossless, f->image, f->size, f->available);
    if (status) return status;
  } else {
    r->lossy = qwc_vp8_new(f, skip_loop_filter(f, o), 0, &status);
    if (!r->lossy) return status;
    r->dithering = o ? qwc_clamp(o->dithering_strength, 0, 100) : 0;
    if (f->alpha) {
      r->alpha = malloc((size_t)f->width * f->height);
      if (!r->alpha) return VP8_STATUS_OUT_OF_MEMORY;
      status = qwc_alpha_read(f->alpha, f->alpha_size, o && o->use_threads ? qw_call_workers(0) : 1,
                              o ? qwc_clamp(o->alpha_dithering_strength, 0, 100) : 0, r->alpha,
                              f->width, f->height);
      if (status) return status;
    }
  }
  status = qwc_buffer_prepare(f, o, out);
  if (status) return status;
  status = qwc_sink_init(&r->sink, f, o, r->alpha, out);
  if (!status && o && o->flip) {
    r->flipped = out;
    qwc_buffer_flip(out);
  }
  return status;
}

static VP8StatusCode reader_feed(Reader *r, const qwc_file *f) {
  if (r->lossless)
    return qwc_vp8l_feed(r->lossless, f->image, f->size, f->available, qwc_sink_argb, &r->sink);
  const VP8StatusCode status = qwc_vp8_feed(r->lossy, f->image, f->available);
  const qwc_planes p = qwc_vp8_planes(r->lossy);
  if (r->dithering) {
    const int rows = p.ready == p.height ? (p.height + 1) / 2 : p.ready / 2;
    qwc_vp8_dither(r->lossy, r->dithered, rows, r->dithering);
    r->dithered = rows;
  }
  qwc_sink_planes(&r->sink, &p);
  return status;
}

/* `out` keeps no memory of ours after an error. */
static VP8StatusCode decode(const uint8_t *data, size_t size, const WebPDecoderOptions *o,
                            WebPDecBuffer *out) {
  qwc_file f;
  VP8StatusCode status = qwc_parse(data, size, 1, &f);
  if (status) return status;
  if (f.animated) return VP8_STATUS_UNSUPPORTED_FEATURE;
  status = check_headers(&f);
  if (!status) status = decode_plain(data, size, &f, o, out);
  if (status == VP8_STATUS_SUSPENDED) {
    Reader r = {0};
    status = reader_open(&r, &f, o, out);
    if (!status) status = reader_feed(&r, &f);
    reader_free(&r, 1);
    if (status == VP8_STATUS_SUSPENDED)
      status = f.bare && f.lossless ? VP8_STATUS_BITSTREAM_ERROR : VP8_STATUS_NOT_ENOUGH_DATA;
  }
  if (status) WebPFreeDecBuffer(out);
  return status;
}

/* ---- One call ---- */

static uint8_t *decode_new(WEBP_CSP_MODE mode, const uint8_t *data, size_t size, int *width,
                           int *height, WebPDecBuffer *copy) {
  WebPDecBuffer out;
  int w, h;
  if (!WebPInitDecBuffer(&out) || !WebPGetInfo(data, size, &w, &h)) return NULL;
  out.colorspace = mode;
  if (width) *width = w;
  if (height) *height = h;
  if (decode(data, size, NULL, &out)) return NULL;
  if (copy) *copy = out;
  return out.private_memory;
}

uint8_t *WebPDecodeRGB(const uint8_t *data, size_t size, int *width, int *height) {
  return decode_new(MODE_RGB, data, size, width, height, NULL);
}
uint8_t *WebPDecodeRGBA(const uint8_t *data, size_t size, int *width, int *height) {
  return decode_new(MODE_RGBA, data, size, width, height, NULL);
}
uint8_t *WebPDecodeARGB(const uint8_t *data, size_t size, int *width, int *height) {
  return decode_new(MODE_ARGB, data, size, width, height, NULL);
}
uint8_t *WebPDecodeBGR(const uint8_t *data, size_t size, int *width, int *height) {
  return decode_new(MODE_BGR, data, size, width, height, NULL);
}
uint8_t *WebPDecodeBGRA(const uint8_t *data, size_t size, int *width, int *height) {
  return decode_new(MODE_BGRA, data, size, width, height, NULL);
}

uint8_t *WebPDecodeYUV(const uint8_t *data, size_t size, int *width, int *height, uint8_t **u,
                       uint8_t **v, int *stride, int *uv_stride) {
  WebPDecBuffer out;
  if (!u || !v || !stride || !uv_stride) return NULL;
  uint8_t *y = decode_new(MODE_YUV, data, size, width, height, &out);
  if (y) {
    *u = out.u.YUVA.u;
    *v = out.u.YUVA.v;
    *stride = out.u.YUVA.y_stride;
    *uv_stride = out.u.YUVA.u_stride;
  }
  return y;
}

static uint8_t *decode_into(WEBP_CSP_MODE mode, const uint8_t *data, size_t size, uint8_t *rgba,
                            size_t rgba_size, int stride) {
  WebPDecBuffer out;
  if (!rgba || !WebPInitDecBuffer(&out)) return NULL;
  out.colorspace = mode;
  out.is_external_memory = 1;
  out.u.RGBA = (WebPRGBABuffer){rgba, stride, rgba_size};
  return decode(data, size, NULL, &out) ? NULL : rgba;
}

uint8_t *WebPDecodeRGBInto(const uint8_t *data, size_t size, uint8_t *out, size_t out_size,
                           int stride) {
  return decode_into(MODE_RGB, data, size, out, out_size, stride);
}
uint8_t *WebPDecodeRGBAInto(const uint8_t *data, size_t size, uint8_t *out, size_t out_size,
                            int stride) {
  return decode_into(MODE_RGBA, data, size, out, out_size, stride);
}
uint8_t *WebPDecodeARGBInto(const uint8_t *data, size_t size, uint8_t *out, size_t out_size,
                            int stride) {
  return decode_into(MODE_ARGB, data, size, out, out_size, stride);
}
uint8_t *WebPDecodeBGRInto(const uint8_t *data, size_t size, uint8_t *out, size_t out_size,
                           int stride) {
  return decode_into(MODE_BGR, data, size, out, out_size, stride);
}
uint8_t *WebPDecodeBGRAInto(const uint8_t *data, size_t size, uint8_t *out, size_t out_size,
                            int stride) {
  return decode_into(MODE_BGRA, data, size, out, out_size, stride);
}

uint8_t *WebPDecodeYUVInto(const uint8_t *data, size_t size, uint8_t *luma, size_t luma_size,
                           int luma_stride, uint8_t *u, size_t u_size, int u_stride, uint8_t *v,
                           size_t v_size, int v_stride) {
  WebPDecBuffer out;
  if (!luma || !WebPInitDecBuffer(&out)) return NULL;
  out.colorspace = MODE_YUV;
  out.is_external_memory = 1;
  out.u.YUVA = (WebPYUVABuffer){.y = luma, .u = u, .v = v,
                                .y_stride = luma_stride, .u_stride = u_stride,
                                .v_stride = v_stride,
                                .y_size = luma_size, .u_size = u_size, .v_size = v_size};
  return decode(data, size, NULL, &out) ? NULL : luma;
}

/* ---- Advanced ---- */

int WebPInitDecoderConfigInternal(WebPDecoderConfig *config, int version) {
  if (WEBP_ABI_IS_INCOMPATIBLE(version, WEBP_DECODER_ABI_VERSION) || !config) return 0;
  memset(config, 0, sizeof(*config));
  return 1;
}

int WebPValidateDecoderConfig(const WebPDecoderConfig *config) {
  if (!config || (unsigned)config->output.colorspace >= MODE_LAST) return 0;
  const WebPDecoderOptions *o = &config->options;
  int width = config->input.width, height = config->input.height;
  if (o->use_cropping) {
    if (o->crop_left < 0 || o->crop_top < 0 || o->crop_width < 1 || o->crop_height < 1) return 0;
    /* The size of the image may not be known yet. VP8 starts at even positions. */
    const int even = config->input.format == 1 ? ~1 : ~0;
    if ((width > 0 && (int64_t)(o->crop_left & even) + o->crop_width > width) ||
        (height > 0 && (int64_t)(o->crop_top & even) + o->crop_height > height))
      return 0;
    width = o->crop_width;
    height = o->crop_height;
  }
  if (o->use_scaling) {
    int w = o->scaled_width, h = o->scaled_height;
    if (w < 0 || h < 0 || (!w && !h)) return 0;
    if (width > 0 && height > 0 && !qwc_scaled_size(width, height, &w, &h)) return 0;
  }
  return o->dithering_strength >= 0 && o->dithering_strength <= 100 &&
         o->alpha_dithering_strength >= 0 && o->alpha_dithering_strength <= 100;
}

VP8StatusCode WebPDecode(const uint8_t *data, size_t size, WebPDecoderConfig *config) {
  if (!config) return VP8_STATUS_INVALID_PARAM;
  const VP8StatusCode status = WebPGetFeatures(data, size, &config->input);
  if (status == VP8_STATUS_NOT_ENOUGH_DATA) return VP8_STATUS_BITSTREAM_ERROR;
  if (status) return status;
  return decode(data, size, &config->options, &config->output);
}

/* ---- Incremental ---- */

typedef enum { HEADERS, IMAGE, FINISHED, FAILED } Stage;

struct WebPIDecoder {
  Stage stage;
  enum { UNDECIDED, APPEND, UPDATE } feeding;
  uint8_t *memory; /* everything appended so far */
  size_t size, capacity;
  size_t last_size; /* of the last update */
  WebPDecBuffer own, *out;
  const WebPDecoderOptions *options;
  Reader reader;
  size_t image_offset;
  qwc_file file;
  int known, started; /* the size, and that the output is allocated */
  int rows;
};

static WebPIDecoder *new_decoder(WebPDecBuffer *out, const WebPDecoderOptions *options) {
  WebPIDecoder *d = calloc(1, sizeof(*d));
  if (!d) return NULL;
  d->out = out ? out : &d->own;
  d->options = options;
  return d;
}

WebPIDecoder *WebPINewDecoder(WebPDecBuffer *out) { return new_decoder(out, NULL); }

WebPIDecoder *WebPIDecode(const uint8_t *data, size_t size, WebPDecoderConfig *config) {
  WebPBitstreamFeatures features;
  if (data && size > 0 && WebPGetFeatures(data, size, config ? &config->input : &features))
    return NULL;
  return config ? new_decoder(&config->output, &config->options) : new_decoder(NULL, NULL);
}

WebPIDecoder *WebPINewRGB(WEBP_CSP_MODE mode, uint8_t *rgba, size_t size, int stride) {
  if ((unsigned)mode >= MODE_YUV || (rgba && (!size || !stride))) return NULL;
  WebPIDecoder *d = new_decoder(NULL, NULL);
  if (!d) return NULL;
  d->own.colorspace = mode;
  if (rgba) {
    d->own.is_external_memory = 1;
    d->own.u.RGBA = (WebPRGBABuffer){rgba, stride, size};
  }
  return d;
}

WebPIDecoder *WebPINewYUVA(uint8_t *luma, size_t luma_size, int luma_stride, uint8_t *u,
                           size_t u_size, int u_stride, uint8_t *v, size_t v_size, int v_stride,
                           uint8_t *a, size_t a_size, int a_stride) {
  if (luma && (!u || !v || !luma_size || !u_size || !v_size || !luma_stride || !u_stride ||
               !v_stride || (a && (!a_size || !a_stride))))
    return NULL;
  WebPIDecoder *d = new_decoder(NULL, NULL);
  if (!d) return NULL;
  d->own.colorspace = luma && !a ? MODE_YUV : MODE_YUVA;
  if (luma) {
    d->own.is_external_memory = 1;
    d->own.u.YUVA = (WebPYUVABuffer){luma, u, v, a, luma_stride, u_stride, v_stride, a_stride,
                                     luma_size, u_size, v_size, a_size};
  }
  return d;
}

WebPIDecoder *WebPINewYUV(uint8_t *luma, size_t luma_size, int luma_stride, uint8_t *u,
                          size_t u_size, int u_stride, uint8_t *v, size_t v_size, int v_stride) {
  return WebPINewYUVA(luma, luma_size, luma_stride, u, u_size, u_stride, v, v_size, v_stride,
                      NULL, 0, 0);
}

void WebPIDelete(WebPIDecoder *d) {
  if (!d) return;
  reader_free(&d->reader, 0);
  free(d->memory);
  WebPFreeDecBuffer(&d->own);
  free(d);
}

static VP8StatusCode finish(WebPIDecoder *d, VP8StatusCode status) {
  if (status == VP8_STATUS_NOT_ENOUGH_DATA) status = VP8_STATUS_BITSTREAM_ERROR;
  if (status != VP8_STATUS_SUSPENDED) {
    reader_free(&d->reader, !status);
    d->stage = status ? FAILED : FINISHED;
  }
  return status;
}

static VP8StatusCode advance(WebPIDecoder *d, const uint8_t *data, size_t size) {
  if (d->stage == HEADERS) {
    VP8StatusCode status = qwc_parse(data, size, 0, &d->file);
    if (status == VP8_STATUS_NOT_ENOUGH_DATA) return VP8_STATUS_SUSPENDED;
    if (status) return finish(d, status);
    qwc_file *f = &d->file;
    d->known = f->lossless;
    if (f->animated) return finish(d, VP8_STATUS_UNSUPPORTED_FEATURE);
    d->image_offset = (size_t)(f->image - data);
    if (f->available == f->size && !f->bare) {
      status = check_headers(f);
      if (status) return finish(d, status);
      status = decode_plain(data, size, f, d->options, d->out);
      if (!status) d->rows = d->out->height;
      if (status != VP8_STATUS_SUSPENDED) {
        d->started = 1;
        return finish(d, status);
      }
    }
    status = reader_open(&d->reader, f, d->options, d->out);
    if (status) return finish(d, status);
    d->started = 1;
    d->stage = IMAGE;
  }
  qwc_file *f = &d->file;
  const size_t left = size - d->image_offset;
  f->image = data + d->image_offset;
  if (f->bare) f->size = left;
  f->available = left < f->size ? left : f->size;
  VP8StatusCode status = reader_feed(&d->reader, f);
  d->rows = d->reader.sink.done;
  /* The rest of the image may be outside the cropped area. */
  if (status == VP8_STATUS_SUSPENDED && f->lossless && d->rows == d->out->height)
    status = VP8_STATUS_OK;
  return finish(d, status);
}

/* Returns VP8_STATUS_SUSPENDED if the decoder can take more data. */
static VP8StatusCode accept(WebPIDecoder *d, const uint8_t *data, int feeding) {
  if (!d || !data) return VP8_STATUS_INVALID_PARAM;
  if (d->stage == FAILED) return VP8_STATUS_BITSTREAM_ERROR;
  if (d->stage == FINISHED) return VP8_STATUS_OK;
  if (d->feeding != UNDECIDED && (int)d->feeding != feeding) return VP8_STATUS_INVALID_PARAM;
  d->feeding = feeding;
  return VP8_STATUS_SUSPENDED;
}

VP8StatusCode WebPIAppend(WebPIDecoder *d, const uint8_t *data, size_t size) {
  const VP8StatusCode status = accept(d, data, APPEND);
  if (status != VP8_STATUS_SUSPENDED) return status;
  if (size > SIZE_MAX / 4 - d->size) return VP8_STATUS_OUT_OF_MEMORY;
  if (d->size + size > d->capacity) {
    const size_t capacity = d->size + size + d->size / 2 + 4096;
    uint8_t *memory = realloc(d->memory, capacity);
    if (!memory) return VP8_STATUS_OUT_OF_MEMORY;
    d->memory = memory;
    d->capacity = capacity;
  }
  if (size) memcpy(d->memory + d->size, data, size);
  d->size += size;
  return d->size ? advance(d, d->memory, d->size) : VP8_STATUS_SUSPENDED;
}

VP8StatusCode WebPIUpdate(WebPIDecoder *d, const uint8_t *data, size_t size) {
  const VP8StatusCode status = accept(d, data, UPDATE);
  if (status != VP8_STATUS_SUSPENDED) return status;
  if (size < d->last_size) return VP8_STATUS_INVALID_PARAM;
  d->last_size = size;
  return advance(d, data, size);
}

const WebPDecBuffer *WebPIDecodedArea(const WebPIDecoder *d, int *left, int *top, int *width,
                                      int *height) {
  const WebPDecBuffer *out = d && (d->started || d->known) ? d->out : NULL;
  if (left) *left = 0;
  if (top) *top = 0;
  if (width) *width = out ? out->width : 0;
  if (height) *height = out ? d->rows : 0;
  return out;
}

uint8_t *WebPIDecGetRGB(const WebPIDecoder *d, int *last_y, int *width, int *height,
                        int *stride) {
  const WebPDecBuffer *out = WebPIDecodedArea(d, NULL, NULL, NULL, NULL);
  if (!out || !WebPIsRGBMode(out->colorspace)) return NULL;
  if (last_y) *last_y = d->rows;
  if (width) *width = out->width;
  if (height) *height = out->height;
  if (stride) *stride = out->u.RGBA.stride;
  return out->u.RGBA.rgba;
}

uint8_t *WebPIDecGetYUVA(const WebPIDecoder *d, int *last_y, uint8_t **u, uint8_t **v,
                         uint8_t **a, int *width, int *height, int *stride, int *uv_stride,
                         int *a_stride) {
  const WebPDecBuffer *out = WebPIDecodedArea(d, NULL, NULL, NULL, NULL);
  if (!out || WebPIsRGBMode(out->colorspace)) return NULL;
  if (last_y) *last_y = d->rows;
  if (u) *u = out->u.YUVA.u;
  if (v) *v = out->u.YUVA.v;
  if (a) *a = out->u.YUVA.a;
  if (width) *width = out->width;
  if (height) *height = out->height;
  if (stride) *stride = out->u.YUVA.y_stride;
  if (uv_stride) *uv_stride = out->u.YUVA.u_stride;
  if (a_stride) *a_stride = out->u.YUVA.a_stride;
  return out->u.YUVA.y;
}
