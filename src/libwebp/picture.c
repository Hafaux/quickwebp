/* SPDX-License-Identifier: Apache-2.0 */
/* WebPPicture: memory, views, scaling, imports, color conversion and alpha. */
#include <arm_neon.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "compat.h"
#include "vp8/convert.h"

/* The first error stays, as it is the cause of those that follow. */
int qwc_fail(const WebPPicture *p, WebPEncodingError error) {
  if (p->error_code == VP8_ENC_OK) ((WebPPicture *)p)->error_code = error;
  return 0;
}

/* ---- Memory ---- */

/* A picture without a writer still encodes, for its statistics. */
static int no_writer(const uint8_t *data, size_t size, const WebPPicture *p) {
  (void)data, (void)size, (void)p;
  return 1;
}

int WebPPictureInitInternal(WebPPicture *p, int version) {
  if (WEBP_ABI_IS_INCOMPATIBLE(version, WEBP_ENCODER_ABI_VERSION)) return 0;
  if (!p) return 1;
  memset(p, 0, sizeof(*p));
  p->writer = no_writer;
  return 1;
}

static void drop_argb(WebPPicture *p) {
  free(p->memory_argb_);
  p->memory_argb_ = NULL;
  p->argb = NULL;
  p->argb_stride = 0;
}

static void drop_yuva(WebPPicture *p) {
  free(p->memory_);
  p->memory_ = NULL;
  p->y = p->u = p->v = p->a = NULL;
  p->y_stride = p->uv_stride = p->a_stride = 0;
}

void WebPPictureFree(WebPPicture *p) {
  if (!p) return;
  drop_argb(p);
  drop_yuva(p);
}

/* Takes over a block with tight Y, U, V and A planes. */
static void adopt_planes(WebPPicture *p, uint8_t *block, int alpha) {
  const size_t half = ((size_t)p->width + 1) / 2;
  const size_t luma = (size_t)p->width * p->height, chroma = half * (((size_t)p->height + 1) / 2);
  drop_yuva(p);
  p->memory_ = p->y = block;
  p->u = p->y + luma;
  p->v = p->u + chroma;
  p->a = alpha ? p->v + chroma : NULL;
  p->y_stride = p->width;
  p->uv_stride = (int)half;
  p->a_stride = alpha ? p->width : 0;
}

static uint8_t *new_planes(const WebPPicture *p) {
  const uint64_t w = p->width, h = p->height;
  const uint64_t size = 2 * (w * h + ((w + 1) / 2) * ((h + 1) / 2));
  return size >> 40 ? NULL : malloc((size_t)size);
}

static int valid_size(const WebPPicture *p) {
  return (p->width > 0 && p->height > 0) || qwc_fail(p, VP8_ENC_ERROR_BAD_DIMENSION);
}

int qwc_alloc_yuva(WebPPicture *p) {
  if (p->colorspace & ~WEBP_CSP_ALPHA_BIT)
    return qwc_fail(p, VP8_ENC_ERROR_INVALID_CONFIGURATION);
  if (!valid_size(p)) return 0;
  uint8_t *block = new_planes(p);
  if (!block) return qwc_fail(p, VP8_ENC_ERROR_OUT_OF_MEMORY);
  adopt_planes(p, block, p->colorspace & WEBP_CSP_ALPHA_BIT);
  return 1;
}

int qwc_alloc_argb(WebPPicture *p) {
  if (!valid_size(p)) return 0;
  const uint64_t size = (uint64_t)p->width * (uint64_t)p->height * 4;
  uint32_t *argb = size >> 40 ? NULL : malloc((size_t)size);
  if (!argb) return qwc_fail(p, VP8_ENC_ERROR_OUT_OF_MEMORY);
  drop_argb(p);
  p->memory_argb_ = p->argb = argb;
  p->argb_stride = p->width;
  return 1;
}

int WebPPictureAlloc(WebPPicture *p) {
  if (!p) return 1;
  WebPPictureFree(p);
  if (p->colorspace & ~WEBP_CSP_ALPHA_BIT)
    return qwc_fail(p, VP8_ENC_ERROR_INVALID_CONFIGURATION);
  return p->use_argb ? qwc_alloc_argb(p) : qwc_alloc_yuva(p);
}

/* ---- Copies and views ---- */

static void copy_plane(const uint8_t *from, int from_stride, uint8_t *to, int to_stride,
                       size_t bytes, int rows) {
  for (int y = 0; y < rows; ++y)
    memcpy(to + (ptrdiff_t)y * to_stride, from + (ptrdiff_t)y * from_stride, bytes);
}

/* Which pixels a picture holds. Views have no memory of their own. */
static int has_planes(const WebPPicture *p) {
  return p->y && p->u && p->v && (!(p->colorspace & WEBP_CSP_ALPHA_BIT) || p->a);
}

/* `to` has its size and allocates the same kind of pixels as `from`. */
static int copy_into(const WebPPicture *from, WebPPicture *to) {
  if (from->use_argb ? !from->argb : !has_planes(from))
    return qwc_fail(from, VP8_ENC_ERROR_NULL_PARAMETER);
  if (!(from->use_argb ? qwc_alloc_argb(to) : qwc_alloc_yuva(to))) return 0;
  const int w = to->width, h = to->height;
  if (from->use_argb) {
    for (int y = 0; y < h; ++y)
      memcpy(to->argb + (size_t)y * to->argb_stride,
             from->argb + (ptrdiff_t)y * from->argb_stride, 4 * (size_t)w);
    return 1;
  }
  const int half = (w + 1) / 2, rows = (h + 1) / 2;
  copy_plane(from->y, from->y_stride, to->y, to->y_stride, w, h);
  copy_plane(from->u, from->uv_stride, to->u, to->uv_stride, half, rows);
  copy_plane(from->v, from->uv_stride, to->v, to->uv_stride, half, rows);
  if (to->a) copy_plane(from->a, from->a_stride, to->a, to->a_stride, w, h);
  return 1;
}

/* The parameters of a picture without its pixels. */
static WebPPicture without_pixels(const WebPPicture *p) {
  WebPPicture q = *p;
  q.memory_ = q.memory_argb_ = NULL;
  q.y = q.u = q.v = q.a = NULL;
  q.argb = NULL;
  q.y_stride = q.uv_stride = q.a_stride = q.argb_stride = 0;
  return q;
}

int WebPPictureCopy(const WebPPicture *src, WebPPicture *dst) {
  if (!src || !dst) return 0;
  if (src == dst) return 1;
  WebPPicture copy = without_pixels(src);
  const int ok = copy_into(src, &copy);
  *dst = copy;
  return ok;
}

int WebPPictureIsView(const WebPPicture *p) {
  return p && (p->use_argb ? !p->memory_argb_ : !p->memory_);
}

int WebPPictureView(const WebPPicture *src, int left, int top, int width, int height,
                    WebPPicture *dst) {
  if (!src || !dst) return 0;
  if (!src->use_argb) {
    /* A chroma sample covers two pixels. */
    left &= ~1;
    top &= ~1;
  }
  if (left < 0 || top < 0 || width < 1 || height < 1 ||
      (int64_t)left + width > src->width || (int64_t)top + height > src->height)
    return 0;
  const WebPPicture from = *src;
  WebPPicture view = without_pixels(src);
  if (src == dst) {
    /* Cropping in place keeps the ownership of the whole block. */
    view.memory_ = from.memory_;
    view.memory_argb_ = from.memory_argb_;
  }
  view.width = width;
  view.height = height;
  if (from.use_argb) {
    if (from.argb) view.argb = from.argb + (ptrdiff_t)top * from.argb_stride + left;
    view.argb_stride = from.argb_stride;
  } else {
    const ptrdiff_t uv = (ptrdiff_t)(top / 2) * from.uv_stride + left / 2;
    if (from.y) view.y = from.y + (ptrdiff_t)top * from.y_stride + left;
    if (from.u) view.u = from.u + uv;
    if (from.v) view.v = from.v + uv;
    if (from.a) view.a = from.a + (ptrdiff_t)top * from.a_stride + left;
    view.y_stride = from.y_stride;
    view.uv_stride = from.uv_stride;
    view.a_stride = from.a_stride;
  }
  *dst = view;
  return 1;
}

int WebPPictureCrop(WebPPicture *p, int left, int top, int width, int height) {
  WebPPicture view;
  if (!p || !WebPPictureView(p, left, top, width, height, &view)) return 0;
  WebPPicture copy = without_pixels(&view);
  if (!copy_into(&view, &copy))
    return qwc_fail(p, view.error_code ? view.error_code : copy.error_code);
  WebPPictureFree(p);
  *p = copy;
  return 1;
}

/* ---- Scaling ---- */

typedef struct {
  WebPPicture *to;
  uint8_t *plane;
  int stride;
} Scaled;

static void scaled_argb(void *context, int y, const uint8_t *row) {
  const Scaled *s = context;
  uint32_t *out = s->to->argb + (size_t)y * s->to->argb_stride;
  qwc_scale_output(out, row, s->to->width);
}

static void scaled_sample(void *context, int y, const uint8_t *row) {
  const Scaled *s = context;
  memcpy(s->plane + (size_t)y * s->stride, row, (size_t)s->stride);
}

static void scaled_weighed(void *context, int y, const uint8_t *row) {
  const Scaled *s = context;
  uint8_t *out = s->plane + (size_t)y * s->stride;
  for (int x = 0; x < s->stride; ++x, row += 2)
    out[x] = qwc_straight(row[0], row[1]);
}

static int scale_plane(const uint8_t *src, int stride, const uint8_t *a, int a_stride, int sw,
                       int sh, uint8_t *dst, int dw, int dh) {
  qwc_scaler s;
  uint8_t *row = a ? malloc(2 * (size_t)sw) : NULL;
  const int ok = (!a || row) && qwc_scaler_init(&s, a ? 2 : 1, sw, sh, dw, dh);
  Scaled target = {NULL, dst, dw};
  for (int y = 0; ok && y < sh; ++y) {
    const uint8_t *line = src + (ptrdiff_t)y * stride;
    if (a) {
      const uint8_t *alpha = a + (ptrdiff_t)y * a_stride;
      for (int x = 0; x < sw; ++x) {
        row[2 * x] = qwc_associate(line[x], alpha[x]);
        row[2 * x + 1] = alpha[x];
      }
      qwc_scaler_push(&s, row, scaled_weighed, &target);
    } else {
      qwc_scaler_push(&s, line, scaled_sample, &target);
    }
  }
  if (ok) qwc_scaler_free(&s);
  free(row);
  return ok;
}

static int scale_argb(const WebPPicture *p, WebPPicture *to) {
  qwc_scaler s;
  uint8_t *row = malloc(4 * (size_t)p->width);
  const int ok = row && qwc_scaler_init(&s, 4, p->width, p->height, to->width, to->height);
  Scaled target = {to, NULL, 0};
  for (int y = 0; ok && y < p->height; ++y) {
    qwc_scale_input(row, p->argb + (ptrdiff_t)y * p->argb_stride, p->width);
    qwc_scaler_push(&s, row, scaled_argb, &target);
  }
  if (ok) qwc_scaler_free(&s);
  free(row);
  return ok;
}

int WebPPictureRescale(WebPPicture *p, int width, int height) {
  if (!p) return 0;
  if (!qwc_scaled_size(p->width, p->height, &width, &height))
    return qwc_fail(p, VP8_ENC_ERROR_BAD_DIMENSION);
  if (p->use_argb ? !p->argb : !has_planes(p)) return qwc_fail(p, VP8_ENC_ERROR_NULL_PARAMETER);
  WebPPicture to = without_pixels(p);
  to.width = width;
  to.height = height;
  int ok = p->use_argb ? qwc_alloc_argb(&to) : qwc_alloc_yuva(&to);
  if (ok && p->use_argb) {
    ok = scale_argb(p, &to);
  } else if (ok) {
    const int half = (p->width + 1) / 2, rows = (p->height + 1) / 2;
    const int out_half = (width + 1) / 2, out_rows = (height + 1) / 2;
    /* Hidden luma must not leak into visible samples. */
    const uint8_t *a = to.a ? p->a : NULL;
    ok = scale_plane(p->y, p->y_stride, a, p->a_stride, p->width, p->height, to.y, width, height) &&
         scale_plane(p->u, p->uv_stride, NULL, 0, half, rows, to.u, out_half, out_rows) &&
         scale_plane(p->v, p->uv_stride, NULL, 0, half, rows, to.v, out_half, out_rows) &&
         (!a || scale_plane(a, p->a_stride, NULL, 0, p->width, p->height, to.a, width, height));
  }
  if (!ok) {
    WebPPictureFree(&to);
    return qwc_fail(p, VP8_ENC_ERROR_OUT_OF_MEMORY);
  }
  WebPPictureFree(p);
  *p = to;
  return 1;
}

/* ---- RGB to YUV ---- */

/* Keep complete pairs of rows together so each 4:2:0 cell belongs to
 * exactly one strip. Return -1 on allocation failure, otherwise the alpha flag. */
int qwc_convert_rgb(const void *source, int w, int h, uint8_t *y, uint8_t *u, uint8_t *v,
                    uint8_t *a) {
  const qwc_rgb_rows *rows_in = source;
  const uint8_t *src = rows_in->pixels;
  const ptrdiff_t stride = rows_in->stride;
  const qwc_layout l = rows_in->layout;
  if (stride > 0 && !l.swap && l.alpha == QWC_KEEP_ALPHA)
    return qw_import(src, (size_t)stride, w, h, 1, y, u, v, a);

  /* Target 32 KiB, with room for at least one pair of full rows. */
  const int rows = qwc_min(h, 2 * qwc_max(1, 4096 / w));
  const size_t pitch = 4 * (size_t)w;
  uint8_t *rgba = malloc(pitch * rows);
  if (!rgba) return -1;
  int alpha = 0;
  for (int first = 0; first < h;) {
    const int count = qwc_min(rows, h - first);
    const size_t at = (size_t)first * w, uv = (size_t)(first / 2) * (((size_t)w + 1) / 2);
    qwc_pack_rgb(src + first * stride, stride, w, count, l, rgba);
    int active = qw_import(rgba, pitch, w, count, 1, y + at, u + uv, v + uv, a + at);
    /* Fully opaque strips leave their alpha output untouched. */
    if (active && !alpha) memset(a, 255, at);
    if (!active && alpha) memset(a + at, 255, (size_t)count * w);
    alpha |= active;
    first += count;
  }
  free(rgba);
  return alpha;
}

static int planes_from_rgb(WebPPicture *p, const uint8_t *src, ptrdiff_t stride,
                           qwc_layout layout) {
  uint8_t *block = new_planes(p);
  if (!block) return qwc_fail(p, VP8_ENC_ERROR_OUT_OF_MEMORY);
  /* Read all pixels before releasing any storage owned by the picture. */
  const size_t n = (size_t)p->width * p->height;
  const size_t uv = ((size_t)p->width + 1) / 2 * (((size_t)p->height + 1) / 2);
  const qwc_rgb_rows source = {src, stride, layout};
  const int alpha = qwc_convert_rgb(&source, p->width, p->height, block, block + n,
                                    block + n + uv, block + n + 2 * uv);
  if (alpha < 0) {
    free(block);
    return qwc_fail(p, VP8_ENC_ERROR_OUT_OF_MEMORY);
  }
  adopt_planes(p, block, 1);
  if (!alpha) {
    p->a = NULL;
    p->a_stride = 0;
  }
  p->colorspace = alpha ? WEBP_YUV420A : WEBP_YUV420;
  p->use_argb = 0;
  return 1;
}

static uint8_t *rgba_from_argb(const WebPPicture *p) {
  const size_t row = 4 * (size_t)p->width;
  uint8_t *rgba = malloc(row * p->height);
  for (int y = 0; rgba && y < p->height; ++y)
    qwc_argb_to_rgba(p->argb + (ptrdiff_t)y * p->argb_stride, rgba + y * row, p->width);
  return rgba;
}

void qwc_pack_rgb(const uint8_t *pixels, ptrdiff_t stride, int w, int h, qwc_layout l,
                  uint8_t *base) {
  for (int y = 0; y < h; ++y) {
    const uint8_t *restrict in = pixels + (ptrdiff_t)y * stride;
    uint8_t *restrict out = base + (size_t)y * w * 4;
    if (!l.swap && l.alpha == QWC_KEEP_ALPHA) {
      memcpy(out, in, 4u * w);
      continue;
    }
    int x = 0;
    if (l.step == 4) {
      const uint8x16_t order = {2, 1, 0, 3, 6, 5, 4, 7, 10, 9, 8, 11, 14, 13, 12, 15};
      const uint8x16_t alpha = vreinterpretq_u8_u32(vdupq_n_u32(l.alpha ? 0 : 0xff000000u));
      for (; x <= w - 4; x += 4, in += 16, out += 16) {
        uint8x16_t v = vld1q_u8(in);
        if (l.alpha == QWC_CLEAR_HIDDEN) {
          uint32x4_t keep = vcgtq_u32(vreinterpretq_u32_u8(v), vdupq_n_u32(0xffffffu));
          v = vandq_u8(v, vreinterpretq_u8_u32(keep));
        }
        if (l.swap) v = vqtbl1q_u8(v, order);
        vst1q_u8(out, vorrq_u8(v, alpha));
      }
    } else {
      for (; x <= w - 16; x += 16, in += 48, out += 64) {
        const uint8x16x3_t rgb = vld3q_u8(in);
        uint8x16x4_t colors;
        colors.val[0] = rgb.val[l.swap ? 2 : 0];
        colors.val[1] = rgb.val[1];
        colors.val[2] = rgb.val[l.swap ? 0 : 2];
        colors.val[3] = vdupq_n_u8(255);
        vst4q_u8(out, colors);
      }
    }
    for (; x < w; ++x, in += l.step, out += 4) {
      out[0] = in[l.swap ? 2 : 0];
      out[1] = in[1];
      out[2] = in[l.swap ? 0 : 2];
      out[3] = l.alpha ? in[3] : 255;
      if (l.alpha == QWC_CLEAR_HIDDEN && !out[3]) memset(out, 0, 4);
    }
  }
}

static int import(WebPPicture *p, const uint8_t *pixels, int stride, qwc_layout l) {
  if (!p || !pixels || llabs((long long)stride) < l.step * (int64_t)p->width) return 0;
  if (!valid_size(p)) return 0;
  if (!p->use_argb) {
    const int ok = planes_from_rgb(p, pixels, stride, l);
    if (ok) drop_argb(p);
    return ok;
  }
  WebPPictureFree(p);
  if (!qwc_alloc_argb(p)) return 0;
  l.swap = !l.swap; /* ARGB words have BGRA byte order. */
  qwc_pack_rgb(pixels, stride, p->width, p->height, l, (uint8_t *)p->argb);
  return 1;
}

int WebPPictureImportRGB(WebPPicture *p, const uint8_t *rgb, int stride) {
  return import(p, rgb, stride, (qwc_layout){3, 0, QWC_OPAQUE});
}
int WebPPictureImportBGR(WebPPicture *p, const uint8_t *bgr, int stride) {
  return import(p, bgr, stride, (qwc_layout){3, 1, QWC_OPAQUE});
}
int WebPPictureImportRGBA(WebPPicture *p, const uint8_t *rgba, int stride) {
  return import(p, rgba, stride, (qwc_layout){4, 0, QWC_KEEP_ALPHA});
}
int WebPPictureImportBGRA(WebPPicture *p, const uint8_t *bgra, int stride) {
  return import(p, bgra, stride, (qwc_layout){4, 1, QWC_KEEP_ALPHA});
}
int WebPPictureImportRGBX(WebPPicture *p, const uint8_t *rgbx, int stride) {
  return import(p, rgbx, stride, (qwc_layout){4, 0, QWC_OPAQUE});
}
int WebPPictureImportBGRX(WebPPicture *p, const uint8_t *bgrx, int stride) {
  return import(p, bgrx, stride, (qwc_layout){4, 1, QWC_OPAQUE});
}

/* Replaces the rounding of the conversion by noise. The chroma of a cell is the
 * mean of its visible colors, taken in a space closer to linear light. */
static void dither(const uint8_t *rgba, WebPPicture *p, double amount) {
  enum { GAMMA_NUMERATOR = 4, GAMMA_DENOMINATOR = 5 };
  const double gamma = (double)GAMMA_NUMERATOR / GAMMA_DENOMINATOR;
  double linear[256];
  for (int i = 0; i < 256; ++i) linear[i] = pow(i / 255., gamma);
  uint32_t state = 0x9e3779b9u;
  const int w = p->width, h = p->height;
#define NOISE (.5 + amount * ((qwc_random(&state) >> 8) / 16777216. - .5))
  for (int y = 0; y < h; ++y) {
    const uint8_t *in = rgba + 4 * (size_t)y * w;
    for (int x = 0; x < w; ++x, in += 4)
      p->y[(size_t)y * p->y_stride + x] = (uint8_t)qwc_clamp(
          (int)((16839. * in[0] + 33059. * in[1] + 6420. * in[2]) / 65536 + 16 + NOISE), 0, 255);
  }
  for (int y = 0; y < h; y += 2)
    for (int x = 0; x < w; x += 2) {
      double sum[3] = {0}, weight = 0, flat[3] = {0};
      for (int k = 0; k < 4; ++k) {
        const uint8_t *in = rgba + 4 * ((size_t)qwc_min(y + (k >> 1), h - 1) * w +
                                        qwc_min(x + (k & 1), w - 1));
        weight += in[3];
        for (int c = 0; c < 3; ++c) {
          sum[c] += in[3] * linear[in[c]];
          flat[c] += linear[in[c]];
        }
      }
      double rgb[3];
      for (int c = 0; c < 3; ++c)
        rgb[c] = 255 * pow(weight > 0 ? sum[c] / weight : flat[c] / 4, 1 / gamma);
      const size_t at = (size_t)(y / 2) * p->uv_stride + x / 2;
      p->u[at] = (uint8_t)qwc_clamp(
          (int)((-9719 * rgb[0] - 19081 * rgb[1] + 28800 * rgb[2]) / 65536 + 128 + NOISE), 0, 255);
      p->v[at] = (uint8_t)qwc_clamp(
          (int)((28800 * rgb[0] - 24116 * rgb[1] - 4684 * rgb[2]) / 65536 + 128 + NOISE), 0, 255);
    }
#undef NOISE
}

static int argb_to_yuva(WebPPicture *p, float dithering, int sharp) {
  if (!p) return 0;
  if (!p->argb) return qwc_fail(p, VP8_ENC_ERROR_NULL_PARAMETER);
  if (p->colorspace & ~WEBP_CSP_ALPHA_BIT)
    return qwc_fail(p, VP8_ENC_ERROR_INVALID_CONFIGURATION);
  if (!valid_size(p)) return 0;
  /* Only sharpening and dithering need a second pass over all RGBA rows. */
  if (!sharp && !(dithering > 0))
    return planes_from_rgb(p, (const uint8_t *)p->argb, (ptrdiff_t)p->argb_stride * 4,
                           (qwc_layout){4, 1, QWC_KEEP_ALPHA});
  uint8_t *rgba = rgba_from_argb(p);
  if (!rgba) return qwc_fail(p, VP8_ENC_ERROR_OUT_OF_MEMORY);
  int ok = planes_from_rgb(p, rgba, 4 * (ptrdiff_t)p->width, (qwc_layout){4, 0, QWC_KEEP_ALPHA});
  if (ok && sharp)
    ok = qwc_sharpen(rgba, p) || qwc_fail(p, VP8_ENC_ERROR_OUT_OF_MEMORY);
  else if (ok && dithering > 0)
    dither(rgba, p, dithering < 1 ? dithering : 1);
  free(rgba);
  return ok;
}

int WebPPictureARGBToYUVADithered(WebPPicture *p, WebPEncCSP colorspace, float dithering) {
  if (p && colorspace & ~WEBP_CSP_ALPHA_BIT)
    return qwc_fail(p, VP8_ENC_ERROR_INVALID_CONFIGURATION);
  return argb_to_yuva(p, dithering, 0);
}
int WebPPictureARGBToYUVA(WebPPicture *p, WebPEncCSP colorspace) {
  return WebPPictureARGBToYUVADithered(p, colorspace, 0);
}
int WebPPictureSharpARGBToYUVA(WebPPicture *p) { return argb_to_yuva(p, 0, 1); }
int WebPPictureSmartARGBToYUVA(WebPPicture *p) { return WebPPictureSharpARGBToYUVA(p); }

/* ---- YUV to RGB ---- */

/* The conversion kernels read past the end of the rows. */
static const uint8_t *padded(uint8_t *copy, const uint8_t *row, int width) {
  memcpy(copy, row, width);
  memset(copy + width, row[width - 1], 32);
  return copy;
}

int WebPPictureYUVAToARGB(WebPPicture *p) {
  if (!p) return 0;
  if (!has_planes(p)) return qwc_fail(p, VP8_ENC_ERROR_NULL_PARAMETER);
  if (p->colorspace & ~WEBP_CSP_ALPHA_BIT)
    return qwc_fail(p, VP8_ENC_ERROR_INVALID_CONFIGURATION);
  const int w = p->width, h = p->height, half = (w + 1) / 2;
  const uint8_t *alpha = p->colorspace & WEBP_CSP_ALPHA_BIT ? p->a : NULL;
  const size_t room = (size_t)w + 32;
  if (!valid_size(p)) return 0;
  uint8_t *rows = malloc(14 * room);
  if (!rows) return qwc_fail(p, VP8_ENC_ERROR_OUT_OF_MEMORY);
  if (!qwc_alloc_argb(p)) {
    free(rows);
    return 0;
  }
  uint8_t *rgba[2] = {rows + 6 * room, rows + 10 * room};
  for (int y = 0; y < h;) {
    /* Rows 2k-1 and 2k lie between the chroma rows k-1 and k. */
    const int both = y && y + 1 < h;
    const uint8_t *in[6];
    for (int k = 0; k < 2; ++k) {
      const int row = y + (k && both), uv = (y ? (y - 1) / 2 : 0) + (k && both);
      in[3 * k] = padded(rows + 3 * k * room, p->y + (ptrdiff_t)row * p->y_stride, w);
      in[3 * k + 1] = padded(rows + (3 * k + 1) * room, p->u + (ptrdiff_t)uv * p->uv_stride, half);
      in[3 * k + 2] = padded(rows + (3 * k + 2) * room, p->v + (ptrdiff_t)uv * p->uv_stride, half);
    }
    qwc_fancy_rows(in[0], in[3], in[1], in[2], in[4], in[5], rgba[0], both ? rgba[1] : NULL, w);
    for (int k = 0; k <= both; ++k, ++y) {
      uint32_t *out = p->argb + (size_t)y * p->argb_stride;
      const uint8_t *q = rgba[k], *a = alpha ? alpha + (ptrdiff_t)y * p->a_stride : NULL;
      for (int x = 0; x < w; ++x, q += 4)
        out[x] = (a ? a[x] : 255u) << 24 | (uint32_t)q[0] << 16 | (uint32_t)q[1] << 8 | q[2];
    }
  }
  free(rows);
  p->use_argb = 1;
  return 1;
}

/* ---- Alpha ---- */

int WebPPictureHasTransparency(const WebPPicture *p) {
  if (!p) return 0;
  if (p->use_argb) {
    for (int y = 0; p->argb && y < p->height; ++y) {
      const uint32_t *row = p->argb + (ptrdiff_t)y * p->argb_stride;
      for (int x = 0; x < p->width; ++x)
        if (row[x] >> 24 != 255) return 1;
    }
    return 0;
  }
  for (int y = 0; p->colorspace & WEBP_CSP_ALPHA_BIT && p->a && y < p->height; ++y) {
    const uint8_t *row = p->a + (ptrdiff_t)y * p->a_stride;
    for (int x = 0; x < p->width; ++x)
      if (row[x] != 255) return 1;
  }
  return 0;
}

enum { CELL = 8 };

static void clean_argb(WebPPicture *p) {
  for (int y = 0; y + CELL <= p->height; y += CELL) {
    int run = 0;
    uint32_t color = 0;
    for (int x = 0; x + CELL <= p->width; x += CELL) {
      uint32_t *cell = p->argb + (ptrdiff_t)y * p->argb_stride + x, any = 0;
      for (int j = 0; j < CELL; ++j)
        for (int i = 0; i < CELL; ++i) any |= cell[(ptrdiff_t)j * p->argb_stride + i] >> 24;
      if (any) {
        run = 0;
        continue;
      }
      /* Neighbouring empty cells share the first color. */
      if (!run) color = cell[0];
      run = 1;
      for (int j = 0; j < CELL; ++j)
        for (int i = 0; i < CELL; ++i) cell[(ptrdiff_t)j * p->argb_stride + i] = color;
    }
  }
}

/* Cells cut by the right or bottom edge get no common color, only the mean. */
static void clean_planes(WebPPicture *p) {
  for (int y = 0; y < p->height; y += CELL) {
    const int rows = qwc_min(CELL, p->height - y);
    int run = 0;
    uint8_t color[3] = {0};
    for (int x = 0; x < p->width; x += CELL) {
      const int cols = qwc_min(CELL, p->width - x);
      const uint8_t *a = p->a + (ptrdiff_t)y * p->a_stride + x;
      uint8_t *luma = p->y + (ptrdiff_t)y * p->y_stride + x;
      int seen = 0, sum = 0;
      for (int j = 0; j < rows; ++j)
        for (int i = 0; i < cols; ++i)
          if (a[(ptrdiff_t)j * p->a_stride + i]) {
            ++seen;
            sum += luma[(ptrdiff_t)j * p->y_stride + i];
          }
      if (seen || rows < CELL || cols < CELL) {
        run = 0;
        if (!seen) continue;
        for (int j = 0; j < rows; ++j)
          for (int i = 0; i < cols; ++i)
            if (!a[(ptrdiff_t)j * p->a_stride + i])
              luma[(ptrdiff_t)j * p->y_stride + i] = (uint8_t)(sum / seen);
        continue;
      }
      uint8_t *u = p->u + (ptrdiff_t)(y / 2) * p->uv_stride + x / 2;
      uint8_t *v = p->v + (ptrdiff_t)(y / 2) * p->uv_stride + x / 2;
      if (!run) color[0] = *luma, color[1] = *u, color[2] = *v;
      run = 1;
      for (int j = 0; j < CELL; ++j) memset(luma + (ptrdiff_t)j * p->y_stride, color[0], CELL);
      for (int j = 0; j < CELL / 2; ++j) {
        memset(u + (ptrdiff_t)j * p->uv_stride, color[1], CELL / 2);
        memset(v + (ptrdiff_t)j * p->uv_stride, color[2], CELL / 2);
      }
    }
  }
}

void WebPCleanupTransparentArea(WebPPicture *p) {
  if (!p) return;
  if (p->use_argb) {
    if (p->argb) clean_argb(p);
  } else if (p->colorspace & WEBP_CSP_ALPHA_BIT && has_planes(p)) {
    clean_planes(p);
  }
}

/* Division by 255 with rounding down. */
static inline uint32_t mix(uint32_t back, uint32_t front, uint32_t alpha) {
  return ((back * (255 - alpha) + front * alpha) * 0x101 + 256) >> 16;
}

void WebPBlendAlpha(WebPPicture *p, uint32_t background) {
  if (!p) return;
  const uint32_t r = background >> 16 & 0xff, g = background >> 8 & 0xff, b = background & 0xff;
  const int w = p->width, h = p->height;
  if (p->use_argb) {
    for (int y = 0; p->argb && y < h; ++y) {
      uint32_t *row = p->argb + (ptrdiff_t)y * p->argb_stride;
      for (int x = 0; x < w; ++x) {
        const uint32_t c = row[x], a = c >> 24;
        if (a == 255) continue;
        row[x] = 0xff000000u | mix(r, c >> 16 & 0xff, a) << 16 | mix(g, c >> 8 & 0xff, a) << 8 |
                 mix(b, c & 0xff, a);
      }
    }
    return;
  }
  if (!(p->colorspace & WEBP_CSP_ALPHA_BIT) || !has_planes(p)) return;
  const uint32_t luma = (uint32_t)qwc_luma((int)r, (int)g, (int)b);
  const int back[2] = {qwc_chroma_u(4 * (int)r, 4 * (int)g, 4 * (int)b),
                       qwc_chroma_v(4 * (int)r, 4 * (int)g, 4 * (int)b)};
  for (int y = 0; y < h; ++y) {
    uint8_t *row = p->y + (ptrdiff_t)y * p->y_stride;
    const uint8_t *a = p->a + (ptrdiff_t)y * p->a_stride;
    for (int x = 0; x < w; ++x) row[x] = (uint8_t)mix(luma, row[x], a[x]);
    if (y & 1) continue;
    const uint8_t *below = y + 1 < h ? a + p->a_stride : a;
    for (int x = 0; x < w; x += 2) {
      const int next = x + (x + 1 < w);
      const int sum = a[x] + a[next] + below[x] + below[next];
      for (int c = 0; c < 2; ++c) {
        uint8_t *uv = (c ? p->v : p->u) + (ptrdiff_t)(y / 2) * p->uv_stride + x / 2;
        *uv = (uint8_t)((back[c] * (1020 - sum) + *uv * sum + 510) / 1020);
      }
    }
  }
  for (int y = 0; y < h; ++y) memset(p->a + (ptrdiff_t)y * p->a_stride, 255, w);
}
