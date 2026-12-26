/* SPDX-License-Identifier: Apache-2.0 */
#include "output.h"

#include <stdlib.h>
#include <string.h>

/* ---- Buffers ---- */

int qwc_bytes_per_pixel(WEBP_CSP_MODE mode) {
  switch (mode) {
    case MODE_RGB:
    case MODE_BGR: return 3;
    case MODE_RGBA_4444:
    case MODE_rgbA_4444:
    case MODE_RGB_565: return 2;
    case MODE_YUV:
    case MODE_YUVA: return 1;
    default: return 4;
  }
}

/* The last row needs no padding. Strides may be negative. */
static int fits(const uint8_t *p, int stride, size_t size, int row, int rows) {
  const uint64_t step = (uint64_t)llabs((long long)stride);
  return p && step >= (uint64_t)row && step * (uint64_t)(rows - 1) + (uint64_t)row <= size;
}

static int check_buffer(const WebPDecBuffer *b) {
  const int w = b->width, h = b->height;
  if (WebPIsRGBMode(b->colorspace)) {
    const WebPRGBABuffer *p = &b->u.RGBA;
    const uint64_t row = (uint64_t)w * qwc_bytes_per_pixel(b->colorspace);
    return row <= INT32_MAX && fits(p->rgba, p->stride, p->size, (int)row, h);
  }
  const WebPYUVABuffer *p = &b->u.YUVA;
  const int uw = (w + 1) / 2, uh = (h + 1) / 2;
  return fits(p->y, p->y_stride, p->y_size, w, h) &&
         fits(p->u, p->u_stride, p->u_size, uw, uh) &&
         fits(p->v, p->v_stride, p->v_size, uw, uh) &&
         (b->colorspace != MODE_YUVA || fits(p->a, p->a_stride, p->a_size, w, h));
}

static VP8StatusCode allocate(WebPDecBuffer *b) {
  const uint64_t w = b->width, h = b->height;
  if (b->is_external_memory || b->private_memory)
    return check_buffer(b) ? VP8_STATUS_OK : VP8_STATUS_INVALID_PARAM;
  const uint64_t stride = w * qwc_bytes_per_pixel(b->colorspace);
  if (stride > INT32_MAX) return VP8_STATUS_INVALID_PARAM;
  const uint64_t size = stride * h, uv_stride = (w + 1) / 2, uv = uv_stride * ((h + 1) / 2);
  const int planar = !WebPIsRGBMode(b->colorspace), alpha = b->colorspace == MODE_YUVA;
  const uint64_t total = size + (planar ? 2 * uv : 0) + (alpha ? size : 0);
  uint8_t *p = total > PTRDIFF_MAX ? NULL : malloc((size_t)total);
  if (!p) return VP8_STATUS_OUT_OF_MEMORY;
  b->private_memory = p;
  if (!planar) {
    b->u.RGBA = (WebPRGBABuffer){p, (int)stride, (size_t)size};
    return VP8_STATUS_OK;
  }
  b->u.YUVA = (WebPYUVABuffer){.y = p,
                               .u = p + size,
                               .v = p + size + uv,
                               .a = alpha ? p + size + 2 * uv : NULL,
                               .y_stride = (int)stride,
                               .u_stride = (int)uv_stride,
                               .v_stride = (int)uv_stride,
                               .a_stride = alpha ? (int)stride : 0,
                               .y_size = (size_t)size,
                               .u_size = (size_t)uv,
                               .v_size = (size_t)uv,
                               .a_size = alpha ? (size_t)size : 0};
  return VP8_STATUS_OK;
}

/* A chroma sample covers two pixels, so crops of VP8 images start at even positions. */
static int crop_start(const qwc_file *f, int at) { return f->lossless ? at : at & ~1; }

VP8StatusCode qwc_buffer_prepare(const qwc_file *f, const WebPDecoderOptions *o,
                                 WebPDecBuffer *out) {
  if (!out) return VP8_STATUS_INVALID_PARAM;
  int width = f->width, height = f->height;
  if (o && o->use_cropping) {
    const int64_t x = crop_start(f, o->crop_left), y = crop_start(f, o->crop_top);
    const int w = o->crop_width, h = o->crop_height;
    if (x < 0 || y < 0 || w < 1 || h < 1 || x + w > width || y + h > height)
      return VP8_STATUS_INVALID_PARAM;
    width = w;
    height = h;
  }
  if (o && o->use_scaling) {
    int w = o->scaled_width, h = o->scaled_height;
    if (!qwc_scaled_size(width, height, &w, &h)) return VP8_STATUS_INVALID_PARAM;
    width = w;
    height = h;
  }
  out->width = width;
  out->height = height;
  return (unsigned)out->colorspace < MODE_LAST ? allocate(out) : VP8_STATUS_INVALID_PARAM;
}

void qwc_buffer_flip(WebPDecBuffer *b) {
  if (WebPIsRGBMode(b->colorspace)) {
    WebPRGBABuffer *p = &b->u.RGBA;
    p->rgba += (ptrdiff_t)(b->height - 1) * p->stride;
    p->stride = -p->stride;
    return;
  }
  WebPYUVABuffer *p = &b->u.YUVA;
  const ptrdiff_t last = b->height - 1, half = last / 2;
  p->y += last * p->y_stride;
  p->u += half * p->u_stride;
  p->v += half * p->v_stride;
  p->y_stride = -p->y_stride;
  p->u_stride = -p->u_stride;
  p->v_stride = -p->v_stride;
  if (b->colorspace == MODE_YUVA) {
    p->a += last * p->a_stride;
    p->a_stride = -p->a_stride;
  }
}

int WebPInitDecBufferInternal(WebPDecBuffer *b, int version) {
  if (WEBP_ABI_IS_INCOMPATIBLE(version, WEBP_DECODER_ABI_VERSION) || !b) return 0;
  memset(b, 0, sizeof(*b));
  return 1;
}

void WebPFreeDecBuffer(WebPDecBuffer *b) {
  if (!b) return;
  if (b->is_external_memory <= 0) free(b->private_memory);
  b->private_memory = NULL;
}

/* ---- Pixels ---- */

/* A color times alpha over 255, rounded down. */
static inline uint8_t weigh(unsigned color, unsigned alpha) {
  return (uint8_t)(color * alpha / 255);
}

/* The same with 4-bit inputs widened by repetition. The high half is valid. */
static inline unsigned weigh_4(unsigned color, unsigned alpha) {
  return ((color >> 4) * 0x11 * (alpha >> 4) * 0x1111) >> 16;
}

static inline void pack_16(uint8_t *out, unsigned high, unsigned low) {
#if defined(WEBP_SWAP_16BIT_CSP) && WEBP_SWAP_16BIT_CSP
  out[0] = (uint8_t)low;
  out[1] = (uint8_t)high;
#else
  out[0] = (uint8_t)high;
  out[1] = (uint8_t)low;
#endif
}

static inline void pack_32(uint8_t *out, unsigned a, unsigned b, unsigned c, unsigned d) {
  out[0] = (uint8_t)a;
  out[1] = (uint8_t)b;
  out[2] = (uint8_t)c;
  out[3] = (uint8_t)d;
}

/* The inputs are read before the output is written, which may be the same. */
#define EACH_PIXEL                                 \
  for (int x = 0; x < width; ++x, p += 4)          \
    for (unsigned once = 1, r = p[0], g = p[1], b = p[2], a = p[3]; once; once = 0)

void qwc_pack_row(WEBP_CSP_MODE mode, const uint8_t *p, uint8_t *out, int width) {
  switch (mode) {
    case MODE_RGB:
      EACH_PIXEL {
        out[3 * x] = (uint8_t)r;
        out[3 * x + 1] = (uint8_t)g;
        out[3 * x + 2] = (uint8_t)b;
        (void)a;
      }
      break;
    case MODE_BGR:
      EACH_PIXEL {
        out[3 * x] = (uint8_t)b;
        out[3 * x + 1] = (uint8_t)g;
        out[3 * x + 2] = (uint8_t)r;
        (void)a;
      }
      break;
    case MODE_RGBA:
      if (out != p) memcpy(out, p, 4 * (size_t)width);
      break;
    case MODE_BGRA: EACH_PIXEL pack_32(out + 4 * x, b, g, r, a); break;
    case MODE_ARGB: EACH_PIXEL pack_32(out + 4 * x, a, r, g, b); break;
    case MODE_rgbA:
      EACH_PIXEL pack_32(out + 4 * x, weigh(r, a), weigh(g, a), weigh(b, a), a);
      break;
    case MODE_bgrA:
      EACH_PIXEL pack_32(out + 4 * x, weigh(b, a), weigh(g, a), weigh(r, a), a);
      break;
    case MODE_Argb:
      EACH_PIXEL pack_32(out + 4 * x, a, weigh(r, a), weigh(g, a), weigh(b, a));
      break;
    case MODE_RGBA_4444:
      EACH_PIXEL pack_16(out + 2 * x, (r & 0xf0) | g >> 4, (b & 0xf0) | a >> 4);
      break;
    case MODE_rgbA_4444:
      EACH_PIXEL pack_16(out + 2 * x, (weigh_4(r, a) & 0xf0) | weigh_4(g, a) >> 4,
                         (weigh_4(b, a) & 0xf0) | a >> 4);
      break;
    case MODE_RGB_565:
      EACH_PIXEL {
        pack_16(out + 2 * x, (r & 0xf8) | g >> 5, (g << 3 & 0xe0) | b >> 3);
        (void)a;
      }
      break;
    default: break;
  }
}

/* ---- Rows ---- */

enum { Y, U, V, A };

static int planar(const qwc_sink *s) { return !WebPIsRGBMode(s->out->colorspace); }

static uint8_t *packed_row(const qwc_sink *s, int y) {
  const WebPRGBABuffer *b = &s->out->u.RGBA;
  return b->rgba + (ptrdiff_t)y * b->stride;
}

/* NULL for the alpha of a mode without it. The caller may have left a pointer there,
 * whose size nobody has checked. */
static uint8_t *planar_row(const qwc_sink *s, int plane, int row) {
  const WebPYUVABuffer *b = &s->out->u.YUVA;
  switch (plane) {
    case Y: return b->y + (ptrdiff_t)row * b->y_stride;
    case U: return b->u + (ptrdiff_t)row * b->u_stride;
    case V: return b->v + (ptrdiff_t)row * b->v_stride;
    default: return s->out->colorspace == MODE_YUVA ? b->a + (ptrdiff_t)row * b->a_stride : NULL;
  }
}

VP8StatusCode qwc_sink_init(qwc_sink *s, const qwc_file *f, const WebPDecoderOptions *o,
                            const uint8_t *alpha, WebPDecBuffer *out) {
  static const WebPDecoderOptions none;
  if (!o) o = &none;
  *s = (qwc_sink){.out = out,
                  .fancy = !o->no_fancy_upsampling,
                  .width = f->width,
                  .height = f->height,
                  .scaled = o->use_scaling != 0,
                  .out_width = out->width,
                  .out_height = out->height,
                  .alpha = out->colorspace == MODE_YUV ? NULL : alpha,
                  .alpha_stride = f->width};
  if (o->use_cropping) {
    s->left = crop_start(f, o->crop_left);
    s->top = crop_start(f, o->crop_top);
    s->width = o->crop_width;
    s->height = o->crop_height;
  }
  const int sw = s->width, sh = s->height, dw = s->out_width, dh = s->out_height;
  const size_t widest = (size_t)qwc_max(sw, dw) + 16;
  s->rows = malloc(8 * widest);
  if (f->lossless && planar(s)) s->pair = malloc(4 * widest);
  if (s->scaled) s->samples = malloc(4 * widest);
  if (!s->rows || (f->lossless && planar(s) && !s->pair) || (s->scaled && !s->samples))
    return VP8_STATUS_OUT_OF_MEMORY;
  if (!s->scaled) return VP8_STATUS_OK;
  if (f->lossless) {
    return qwc_scaler_init(&s->scaler[0], 4, sw, sh, dw, dh) ? VP8_STATUS_OK
                                                             : VP8_STATUS_OUT_OF_MEMORY;
  }
  /* RGB needs full-size chroma. In YUVA output hidden luma must not leak into
   * visible samples, so alpha is a weight there. */
  const int cw = (sw + 1) / 2, ch = (sh + 1) / 2;
  const int uw = planar(s) ? (dw + 1) / 2 : dw, uh = planar(s) ? (dh + 1) / 2 : dh;
  const int weighed = s->alpha && planar(s);
  if (!qwc_scaler_init(&s->scaler[Y], 1 + weighed, sw, sh, dw, dh) ||
      !qwc_scaler_init(&s->scaler[U], 1, cw, ch, uw, uh) ||
      !qwc_scaler_init(&s->scaler[V], 1, cw, ch, uw, uh) ||
      (s->alpha && !qwc_scaler_init(&s->scaler[A], 1, sw, sh, dw, dh)))
    return VP8_STATUS_OUT_OF_MEMORY;
  for (int i = 0; i < 3 + (s->alpha != NULL); ++i) {
    s->plane_stride[i] = s->scaler[i].dw + 16;
    s->plane[i] = calloc(s->scaler[i].dh, (size_t)s->plane_stride[i]);
    if (!s->plane[i]) return VP8_STATUS_OUT_OF_MEMORY;
  }
  return VP8_STATUS_OK;
}

void qwc_sink_free(qwc_sink *s) {
  free(s->rows);
  free(s->pair);
  free(s->samples);
  for (int i = 0; i < 4; ++i) {
    free(s->plane[i]);
    qwc_scaler_free(&s->scaler[i]);
  }
  memset(s, 0, sizeof(*s));
}

/* ---- VP8 ---- */

static const uint8_t *alpha_row(const qwc_sink *s, int y) {
  return s->alpha + (size_t)(s->top + y) * s->alpha_stride + s->left;
}

static void write_rgba(const qwc_sink *s, uint8_t *rgba, const uint8_t *alpha, int y) {
  if (alpha)
    for (int x = 0; x < s->out_width; ++x) rgba[4 * x + 3] = alpha[x];
  qwc_pack_row(s->out->colorspace, rgba, packed_row(s, y), s->out_width);
}

static void convert_rows(qwc_sink *s, const uint8_t *y, const uint8_t *u, const uint8_t *v,
                         int y_stride, int uv_stride, int limit) {
  const int w = s->width, h = s->height;
  uint8_t *first = s->rows, *second = s->rows + 4 * (size_t)w;
  while (s->done < limit) {
    const int i = s->done;
    const uint8_t *row = y + (size_t)i * y_stride;
    const uint8_t *alpha = s->alpha ? alpha_row(s, i) : NULL;
    if (!s->fancy) {
      const size_t at = (size_t)(i / 2) * uv_stride;
      qwc_plain_row(row, u + at, v + at, 1, first, w);
      write_rgba(s, first, alpha, i);
      s->done = i + 1;
      continue;
    }
    /* Rows 2k-1 and 2k lie between the chroma rows k-1 and k. The first row and
     * the last of an even number of rows have a single neighbour. */
    const int near = i ? (i - 1) / 2 : 0, both = i && i + 1 < h;
    if (both && i + 1 >= limit) return;
    const size_t a = (size_t)near * uv_stride, b = a + (both ? uv_stride : 0);
    qwc_fancy_rows(row, row + y_stride, u + a, v + a, u + b, v + b, first,
                   both ? second : NULL, w);
    write_rgba(s, first, alpha, i);
    if (both) write_rgba(s, second, s->alpha ? alpha_row(s, i + 1) : NULL, i + 1);
    s->done = i + 1 + both;
  }
}

/* Writes row `i` of planar output. `alpha` may be NULL. */
static void copy_row(const qwc_sink *s, int i, const uint8_t *y, const uint8_t *u,
                     const uint8_t *v, const uint8_t *alpha) {
  const int w = s->out_width, half = (w + 1) / 2;
  memcpy(planar_row(s, Y, i), y, w);
  if (!(i & 1)) {
    memcpy(planar_row(s, U, i / 2), u, half);
    memcpy(planar_row(s, V, i / 2), v, half);
  }
  uint8_t *a = planar_row(s, A, i);
  if (a && alpha) memcpy(a, alpha, w);
  else if (a) memset(a, 255, w);
}

static void copy_rows(qwc_sink *s, const uint8_t *y, const uint8_t *u, const uint8_t *v,
                      int y_stride, int uv_stride, int limit) {
  for (; s->done < limit; ++s->done) {
    const int i = s->done;
    const size_t half = (size_t)(i / 2) * uv_stride;
    copy_row(s, i, y + (size_t)i * y_stride, u + half, v + half,
             s->alpha ? alpha_row(s, i) : NULL);
  }
}

typedef struct {
  qwc_sink *s;
  int plane;
} Target;

static void scaled_plane(void *context, int y, const uint8_t *row) {
  const Target *t = context;
  const qwc_sink *s = t->s;
  const qwc_scaler *q = &s->scaler[t->plane];
  uint8_t *out = s->plane[t->plane] + (size_t)y * s->plane_stride[t->plane];
  if (q->channels == 1) {
    memcpy(out, row, (size_t)q->dw);
  } else {
    for (int x = 0; x < q->dw; ++x) out[x] = qwc_straight(row[2 * x], row[2 * x + 1]);
  }
}

static void feed(qwc_sink *s, int plane, const uint8_t *src, int stride, int limit) {
  qwc_scaler *q = &s->scaler[plane];
  Target t = {s, plane};
  for (int *y = &s->fed[plane]; *y < limit; ++*y) {
    const uint8_t *row = src + (size_t)*y * stride;
    if (q->channels == 2) {
      uint8_t *samples = (uint8_t *)s->samples;
      const uint8_t *a = alpha_row(s, *y);
      for (int x = 0; x < q->sw; ++x) {
        samples[2 * x] = qwc_associate(row[x], a[x]);
        samples[2 * x + 1] = a[x];
      }
      row = samples;
    }
    qwc_scaler_push(q, row, scaled_plane, &t);
  }
}

static void scale_rows(qwc_sink *s, const uint8_t *y, const uint8_t *u, const uint8_t *v,
                       int y_stride, int uv_stride, int limit) {
  const int chroma = limit == s->height ? (limit + 1) / 2 : limit / 2;
  feed(s, Y, y, y_stride, limit);
  feed(s, U, u, uv_stride, chroma);
  feed(s, V, v, uv_stride, chroma);
  if (s->alpha) feed(s, A, s->alpha + (size_t)s->top * s->alpha_stride + s->left,
                     s->alpha_stride, limit);
  /* Only rows with all their samples are written, as the output may move later. */
  const int half = planar(s);
  for (; s->done < s->scaler[Y].out && s->done >> half < s->scaler[U].out; ++s->done) {
    const uint8_t *row[4] = {0};
    for (int i = 0; i < 4; ++i) {
      const int at = i == U || i == V ? s->done >> half : s->done;
      if (s->plane[i]) row[i] = s->plane[i] + (size_t)at * s->plane_stride[i];
    }
    if (planar(s)) {
      copy_row(s, s->done, row[Y], row[U], row[V], row[A]);
    } else {
      qwc_plain_row(row[Y], row[U], row[V], 0, s->rows, s->out_width);
      write_rgba(s, s->rows, row[A], s->done);
    }
  }
}

void qwc_sink_planes(qwc_sink *s, const qwc_planes *p) {
  const uint8_t *y = p->y + (size_t)s->top * p->y_stride + s->left;
  const size_t skip = (size_t)(s->top / 2) * p->uv_stride + s->left / 2;
  const int limit = qwc_clamp(p->ready - s->top, 0, s->height);
  if (limit <= s->taken) return;
  s->taken = limit;
  if (s->scaled)
    scale_rows(s, y, p->u + skip, p->v + skip, p->y_stride, p->uv_stride, limit);
  else if (planar(s))
    copy_rows(s, y, p->u + skip, p->v + skip, p->y_stride, p->uv_stride, limit);
  else
    convert_rows(s, y, p->u + skip, p->v + skip, p->y_stride, p->uv_stride, limit);
}

/* ---- VP8L ---- */

void qwc_argb_to_rgba(const uint32_t *argb, uint8_t *rgba, int width) {
  for (int x = 0; x < width; ++x) {
    const uint32_t p = argb[x];
    pack_32(rgba + 4 * x, p >> 16 & 0xff, p >> 8 & 0xff, p & 0xff, p >> 24);
  }
}

static void argb_to_luma(const qwc_sink *s, const uint32_t *p, int y) {
  uint8_t *luma = planar_row(s, Y, y), *alpha = planar_row(s, A, y);
  for (int x = 0; x < s->out_width; ++x) {
    luma[x] = (uint8_t)qwc_luma(p[x] >> 16 & 0xff, p[x] >> 8 & 0xff, p[x] & 0xff);
    if (alpha) alpha[x] = (uint8_t)(p[x] >> 24);
  }
}

/* Row `y` completes a pair, or is the last one and has no other. */
static void argb_to_planes(const qwc_sink *s, const uint32_t *p, int y) {
  const int w = s->out_width;
  if (y & 1) argb_to_luma(s, s->pair, y - 1);
  argb_to_luma(s, p, y);
  /* Each row rounds on its own, and then their average rounds up. */
  const uint32_t *row[2] = {y & 1 ? s->pair : p, p};
  uint8_t *u = planar_row(s, U, y / 2), *v = planar_row(s, V, y / 2);
  for (int x = 0; x < w; x += 2) {
    const int next = x + (x + 1 < w);
    int cu = 1, cv = 1;
    for (int i = 0; i < 2; ++i) {
      const uint32_t m = row[i][x], n = row[i][next];
      const int r = 2 * (int)((m >> 16 & 0xff) + (n >> 16 & 0xff));
      const int g = 2 * (int)((m >> 8 & 0xff) + (n >> 8 & 0xff));
      const int b = 2 * (int)((m & 0xff) + (n & 0xff));
      cu += qwc_chroma_u(r, g, b);
      cv += qwc_chroma_v(r, g, b);
    }
    u[x / 2] = (uint8_t)(cu / 2);
    v[x / 2] = (uint8_t)(cv / 2);
  }
}

static void write_argb(qwc_sink *s, const uint32_t *argb, int y) {
  if (planar(s)) {
    /* The first row of a pair waits for its chroma. The output may move until then. */
    if (!(y & 1) && y + 1 < s->out_height) {
      memcpy(s->pair, argb, 4 * (size_t)s->out_width);
      return;
    }
    argb_to_planes(s, argb, y);
  } else {
    qwc_argb_to_rgba(argb, s->rows, s->out_width);
    write_rgba(s, s->rows, NULL, y);
  }
  s->done = y + 1;
}

static void scaled_argb(void *context, int y, const uint8_t *row) {
  qwc_sink *s = context;
  qwc_scale_output(s->samples, row, s->out_width);
  write_argb(s, s->samples, y);
}

void qwc_sink_argb(void *sink, int y, const uint32_t *argb) {
  qwc_sink *s = sink;
  y -= s->top;
  if (y < 0 || y >= s->height) return;
  argb += s->left;
  s->taken = y + 1;
  if (!s->scaled) {
    write_argb(s, argb, y);
    return;
  }
  uint8_t *samples = (uint8_t *)s->samples;
  qwc_scale_input(samples, argb, s->width);
  qwc_scaler_push(&s->scaler[0], samples, scaled_argb, s);
}
