/* SPDX-License-Identifier: Apache-2.0 */
/* Decodes the same files with this library and a reference build of libwebp and
 * compares pixels, sizes and status codes.
 *   compare_decode LIBRARY REFERENCE [FILE.webp ...]
 * The built-in files come from the encoder of the reference. */
#include "api.h"
#include "images.h"

static Api own, ref;
static int checks, failures;
static const char *current = "";

#define CHECK(ok, ...)                               \
  do {                                               \
    ++checks;                                        \
    if (!(ok) && ++failures <= 60) {                 \
      printf("%s: ", current);                       \
      printf(__VA_ARGS__);                           \
      printf(" (line %d)\n", __LINE__);              \
    }                                                \
  } while (0)

static int pixel_bytes(int mode) {
  return mode == MODE_RGB || mode == MODE_BGR ? 3
         : mode == MODE_RGBA_4444 || mode == MODE_RGB_565 || mode == MODE_rgbA_4444 ? 2 : 4;
}

static double difference(const uint8_t *a, const uint8_t *b, int sa, int sb, int bytes, int h,
                         int *most) {
  double sum = 0;
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < bytes; ++x) {
      const int d = abs(a[(ptrdiff_t)y * sa + x] - b[(ptrdiff_t)y * sb + x]);
      if (d > *most) *most = d;
      sum += d * d;
    }
  return sum / ((double)bytes * h);
}

/* The mean squared error of all planes. */
static double compare_buffers(const WebPDecBuffer *a, const WebPDecBuffer *b, int *most) {
  *most = 0;
  if (a->width != b->width || a->height != b->height) return 1e9;
  const int w = a->width, h = a->height;
  if (a->colorspace < MODE_YUV)
    return difference(a->u.RGBA.rgba, b->u.RGBA.rgba, a->u.RGBA.stride, b->u.RGBA.stride,
                      w * pixel_bytes(a->colorspace), h, most);
  const WebPYUVABuffer *p = &a->u.YUVA, *q = &b->u.YUVA;
  double e = difference(p->y, q->y, p->y_stride, q->y_stride, w, h, most);
  e += difference(p->u, q->u, p->u_stride, q->u_stride, (w + 1) / 2, (h + 1) / 2, most);
  e += difference(p->v, q->v, p->v_stride, q->v_stride, (w + 1) / 2, (h + 1) / 2, most);
  if (a->colorspace == MODE_YUVA) {
    if (!p->a != !q->a) return 1e9;
    if (p->a) e += difference(p->a, q->a, p->a_stride, q->a_stride, w, h, most);
  }
  return e;
}

static int run(const Api *api, const uint8_t *data, size_t size, WebPDecoderConfig *c,
               const WebPDecoderOptions *o, int mode) {
  api->WebPInitDecoderConfigInternal(c, WEBP_DECODER_ABI_VERSION);
  c->options = *o;
  c->output.colorspace = mode;
  return api->WebPDecode(data, size, c);
}

static int decode_both_full(const uint8_t *data, size_t size, const WebPDecoderOptions *o,
                            int mode, const char *what, WebPDecoderConfig *a,
                            WebPDecoderConfig *b) {
  const int sa = run(&own, data, size, a, o, mode), sb = run(&ref, data, size, b, o, mode);
  CHECK(sa == sb, "%s mode %d: status %d, expected %d", what, mode, sa, sb);
  CHECK(!memcmp(&a->input, &b->input, sizeof(a->input)), "%s mode %d: features differ", what, mode);
  if (sa || sb) return 0;
  CHECK(a->output.width == b->output.width && a->output.height == b->output.height,
        "%s mode %d: size %dx%d, expected %dx%d", what, mode, a->output.width, a->output.height,
        b->output.width, b->output.height);
  int most;
  const double e = compare_buffers(&a->output, &b->output, &most);
  CHECK(!e, "%s mode %d: error %.3f, largest %d", what, mode, e, most);
  return 1;
}

static void decode_both(const uint8_t *data, size_t size, const WebPDecoderOptions *o, int mode,
                        const char *what) {
  WebPDecoderConfig a, b;
  decode_both_full(data, size, o, mode, what, &a, &b);
  own.WebPFreeDecBuffer(&a.output);
  ref.WebPFreeDecBuffer(&b.output);
}

/* Crops are compared with the same library's full decode. A lossy RGB decode
 * upsamples chroma with clamped edges inside the crop, so it can differ from
 * the full image only in the crop's first or last column or row, and only when
 * that edge is not the image edge: the first column or row always, the last
 * column when the crop width is even, the last row when the crop height is
 * even. Lossless planar chroma pairs adjacent pixels and rows, so it is exact
 * only when the crop's left and top are even and a side of odd length reaches
 * the image edge. */
static uint32_t crop_state = 1;
static long long cropped[2][2], compared[2][2]; /* bytes by format and packed or planar */
static uint32_t crop_random(void) {
  crop_state = crop_state * 1664525u + 1013904223u;
  return crop_state >> 8;
}

static const uint8_t *plane_row(const WebPDecBuffer *b, int pl, int y) {
  const WebPYUVABuffer *q = &b->u.YUVA;
  switch (pl) {
    case 0: return q->y + (ptrdiff_t)y * q->y_stride;
    case 1: return q->u + (ptrdiff_t)y * q->u_stride;
    case 2: return q->v + (ptrdiff_t)y * q->v_stride;
    default: return q->a + (ptrdiff_t)y * q->a_stride;
  }
}

static void compare_crop(const WebPDecBuffer *crop, const WebPDecBuffer *full,
                         const WebPDecoderOptions *o, int mode, int lossless, const char *what,
                         const char *which) {
  const int cw = crop->width, ch = crop->height, W = full->width, H = full->height;
  const int L = lossless ? o->crop_left : o->crop_left & ~1;
  const int T = lossless ? o->crop_top : o->crop_top & ~1;
  const int flip = o->flip;
  int bad = 0, bx = 0, by = 0, bp = 0;
  if (mode < MODE_YUV) {
    const int bytes = pixel_bytes(mode);
    int x0 = 0, x1 = cw, top = -1, bottom = -1;
    if (!lossless) {
      if (L > 0) x0 = 1;
      if (!(cw & 1) && L + cw < W) x1 = cw - 1;
      if (T > 0) top = flip ? ch - 1 : 0;
      if (!(ch & 1) && T + ch < H) bottom = flip ? 0 : ch - 1;
    }
    cropped[lossless][0] += (long long)cw * ch * bytes;
    for (int y = 0; y < ch && !bad; ++y) {
      if (y == top || y == bottom || x0 >= x1) continue;
      compared[lossless][0] += (long long)(x1 - x0) * bytes;
      const int fy = flip ? H - T - ch + y : T + y;
      const uint8_t *cr = crop->u.RGBA.rgba + (ptrdiff_t)y * crop->u.RGBA.stride;
      const uint8_t *fr = full->u.RGBA.rgba + (ptrdiff_t)fy * full->u.RGBA.stride +
                          (ptrdiff_t)(L + x0) * bytes;
      if (memcmp(cr + (ptrdiff_t)x0 * bytes, fr, (size_t)(x1 - x0) * bytes)) {
        bad = 1;
        by = y;
        for (bx = x0; bx < x1 && !memcmp(cr + (ptrdiff_t)bx * bytes,
                                         fr + (ptrdiff_t)(bx - x0) * bytes, bytes); ++bx) {}
      }
    }
  } else {
    const int planes = mode == MODE_YUVA ? 4 : 3;
    for (int pl = 0; pl < planes && !bad; ++pl) {
      const int chroma = pl == 1 || pl == 2;
      const int pw = chroma ? (cw + 1) / 2 : cw, ph = chroma ? (ch + 1) / 2 : ch;
      int cols = pw, skip = -1;
      cropped[lossless][1] += (long long)pw * ph;
      if (chroma && lossless) {
        if ((L | T) & 1) continue;
        if ((cw & 1) && L + cw < W) --cols;
        if ((ch & 1) && T + ch < H) skip = flip ? 0 : ph - 1;
      }
      const int fh = chroma ? (H + 1) / 2 : H;
      const int ox = chroma ? L / 2 : L, oy = chroma ? T / 2 : T;
      for (int y = 0; y < ph && !bad; ++y) {
        if (y == skip) continue;
        compared[lossless][1] += cols;
        const int fy = flip ? fh - oy - ph + y : oy + y;
        if (memcmp(plane_row(crop, pl, y), plane_row(full, pl, fy) + ox, cols)) {
          bad = 1;
          bp = pl;
          by = y;
          const uint8_t *cr = plane_row(crop, pl, y), *fr = plane_row(full, pl, fy) + ox;
          for (bx = 0; bx < cols && cr[bx] == fr[bx]; ++bx) {}
        }
      }
    }
  }
  if (bad)
    CHECK(0, "%s %s mode %d: crop L%d T%d %dx%d flip %d differs from full at plane %d (%d,%d)",
          which, what, mode, o->crop_left, o->crop_top, cw, ch, flip, bp, bx, by);
}

static void check_crop(const Api *api, const uint8_t *data, size_t size,
                       const WebPDecoderOptions *o, const WebPDecBuffer *full, int mode,
                       int lossless, const char *what, const char *which) {
  WebPDecoderConfig c;
  const int s = run(api, data, size, &c, o, mode);
  CHECK(!s, "%s %s mode %d: crop L%d T%d %dx%d flip %d failed with %d", which, what, mode,
        o->crop_left, o->crop_top, o->crop_width, o->crop_height, o->flip, s);
  if (!s) {
    CHECK(c.output.width == o->crop_width && c.output.height == o->crop_height,
          "%s %s mode %d: crop size %dx%d, expected %dx%d", which, what, mode,
          c.output.width, c.output.height, o->crop_width, o->crop_height);
    if (c.output.width == o->crop_width && c.output.height == o->crop_height)
      compare_crop(&c.output, full, o, mode, lossless, what, which);
  }
  api->WebPFreeDecBuffer(&c.output);
}

static void pick_crop(WebPDecoderOptions *o, int w, int h, int aligned) {
  if (!aligned) {
    o->crop_left = crop_random() % w;
    o->crop_top = crop_random() % h;
    o->crop_width = 1 + crop_random() % (w - o->crop_left);
    o->crop_height = 1 + crop_random() % (h - o->crop_top);
    return;
  }
  o->crop_left = 2 * (crop_random() % ((w + 1) / 2));
  o->crop_top = 2 * (crop_random() % ((h + 1) / 2));
  const int rw = w - o->crop_left, rh = h - o->crop_top;
  o->crop_width = rw >= 2 && (crop_random() & 1) ? 2 * (1 + crop_random() % (rw / 2)) : rw;
  o->crop_height = rh >= 2 && (crop_random() & 1) ? 2 * (1 + crop_random() % (rh / 2)) : rh;
}

static void decode_full_and_crops(const uint8_t *data, size_t size, const WebPDecoderOptions *o,
                                  int mode, const char *what, int w, int h, int lossless,
                                  int has_alpha) {
  WebPDecoderConfig a, b;
  if (decode_both_full(data, size, o, mode, what, &a, &b)) {
    /* Unaligned crops check the luma of lossless planar output; add an aligned
     * crop so its chroma is checked too. */
    const int passes = lossless && mode >= MODE_YUV ? 2 : 1;
    for (int pass = 0; pass < passes; ++pass) {
      WebPDecoderOptions p = *o;
      p.use_cropping = 1;
      pick_crop(&p, w, h, pass != 0);
      check_crop(&own, data, size, &p, &a.output, mode, lossless, what, "own");
      /* libwebp's cropped alpha is wrong with horizontally filtered alpha, so
       * lossy files with alpha are only checked against our own full decode. */
      if (!has_alpha || lossless)
        check_crop(&ref, data, size, &p, &b.output, mode, lossless, what, "ref");
    }
  }
  own.WebPFreeDecBuffer(&a.output);
  ref.WebPFreeDecBuffer(&b.output);
}

typedef uint8_t *Simple(const uint8_t *, size_t, int *, int *);

static void simple_functions(const uint8_t *data, size_t size) {
  Simple *const f[2][5] = {
      {own.WebPDecodeRGBA, own.WebPDecodeARGB, own.WebPDecodeBGRA, own.WebPDecodeRGB, own.WebPDecodeBGR},
      {ref.WebPDecodeRGBA, ref.WebPDecodeARGB, ref.WebPDecodeBGRA, ref.WebPDecodeRGB, ref.WebPDecodeBGR}};
  int w = 0, h = 0, ww = 0, hh = 0, most = 0;
  for (int i = 0; i < 5; ++i) {
    uint8_t *a = f[0][i](data, size, &w, &h), *b = f[1][i](data, size, &ww, &hh);
    CHECK(!a == !b && w == ww && h == hh, "simple %d: result differs", i);
    if (a && b)
      CHECK(!memcmp(a, b, (size_t)w * h * (i < 3 ? 4 : 3)), "simple %d: pixels differ", i);
    own.WebPFree(a);
    ref.WebPFree(b);
  }
  uint8_t *u[2], *v[2];
  int stride[2], half[2];
  uint8_t *a = own.WebPDecodeYUV(data, size, &w, &h, &u[0], &v[0], &stride[0], &half[0]);
  uint8_t *b = ref.WebPDecodeYUV(data, size, &ww, &hh, &u[1], &v[1], &stride[1], &half[1]);
  CHECK(!a == !b, "YUV result differs");
  if (a && b) {
    CHECK(stride[0] == stride[1] && half[0] == half[1], "YUV strides differ");
    double e = difference(a, b, stride[0], stride[1], w, h, &most);
    e += difference(u[0], u[1], half[0], half[1], (w + 1) / 2, (h + 1) / 2, &most);
    e += difference(v[0], v[1], half[0], half[1], (w + 1) / 2, (h + 1) / 2, &most);
    CHECK(!e, "YUV planes differ by %d", most);
    /* Caller memory: exact, too small, padded. */
    const size_t need = (size_t)w * h * 4;
    uint8_t *into[2] = {calloc(need + 64, 2), calloc(need + 64, 2)};
    for (int t = 0; t < 4; ++t) {
      const int s = w * 4 + (t == 3 ? 12 : t == 2 ? -1 : 0);
      const size_t room = t == 1 ? need - 1 : t == 3 ? 2 * need : need;
      uint8_t *p = own.WebPDecodeRGBAInto(data, size, into[0], room, s);
      uint8_t *q = ref.WebPDecodeRGBAInto(data, size, into[1], room, s);
      CHECK(!p == !q, "RGBAInto %d differs", t);
      CHECK(!p || p == into[0], "RGBAInto %d returned another pointer", t);
      if (p && q) CHECK(!memcmp(into[0], into[1], need), "RGBAInto %d pixels differ", t);
    }
    free(into[0]);
    free(into[1]);
  }
  own.WebPFree(a);
  ref.WebPFree(b);
}

/* libwebp 1.6 multiplies a plane by zero if it grows in height and has this width.
 * regressions.c checks that QuickWebP keeps the color. */
static int skipped;
static int turns_black(int w, int h, int to_w, int to_h) {
  return to_h > h && (to_w > w ? to_w - 1 : w) == 1;
}

/* Whether that happens to any plane. Lossless images are scaled before the conversion. */
static int scales_to_black(int w, int h, int to_w, int to_h, int lossless, int planar) {
  if (turns_black(w, h, to_w, to_h)) return 1;
  if (planar) to_w = (to_w + 1) / 2, to_h = (to_h + 1) / 2;
  return !lossless && turns_black((w + 1) / 2, (h + 1) / 2, to_w, to_h);
}

static void advanced(const uint8_t *data, size_t size, int w, int h, int lossless, int has_alpha) {
  WebPDecoderOptions o = {0};
  for (int mode = 0; mode < MODE_LAST; ++mode) {
    decode_full_and_crops(data, size, &o, mode, "plain", w, h, lossless, has_alpha);
    WebPDecoderOptions p = o;
    p.flip = 1;
    decode_full_and_crops(data, size, &p, mode, "flip", w, h, lossless, has_alpha);
    if (w > 4 && h > 4) {
      p = (WebPDecoderOptions){.use_cropping = 1, .crop_left = w / 3, .crop_top = h / 4 + 1,
                               .crop_width = w / 2, .crop_height = h / 2};
      decode_both(data, size, &p, mode, "crop");
      p.flip = 1;
      p.crop_left = p.crop_top = 0;
      decode_both(data, size, &p, mode, "crop at the corner");
    }
  }
  static const int modes[] = {MODE_RGBA, MODE_rgbA, MODE_YUVA};
  for (int i = 0; i < 3; ++i) {
    WebPDecoderOptions p = {.bypass_filtering = 1};
    decode_both(data, size, &p, modes[i], "no filter");
    p = (WebPDecoderOptions){.no_fancy_upsampling = 1};
    decode_both(data, size, &p, modes[i], "plain upsampling");
    p = (WebPDecoderOptions){.use_threads = 1};
    decode_both(data, size, &p, modes[i], "threads");
  }
  for (int k = 0; k < 40; ++k) {
    WebPDecoderOptions p = {.use_cropping = 1};
    p.crop_left = (int)(test_random() % (w + 2)) - (k > 30);
    p.crop_top = (int)(test_random() % (h + 2)) - (k > 34);
    p.crop_width = test_random() % (w + 1);
    p.crop_height = test_random() % (h + 1);
    if (k & 1) p.crop_width = w - p.crop_left, p.crop_height = h - p.crop_top;
    p.no_fancy_upsampling = k % 5 == 0;
    decode_both(data, size, &p, k % 3 ? MODE_BGRA : MODE_YUVA, "random crop");
  }
  const int sizes[][2] = {{w / 2, h / 2}, {w, 0}, {0, h / 3}, {w * 2, h * 2}, {1, 1},
                          {w + 7, h - 1}, {0, 0}, {-3, 5}, {w / 3, 2 * h}, {33000, 2},
                          {w * 3 / 4, h * 3 / 4}, {w * 3 / 4 - 1, h * 3 / 4 - 1}};
  for (size_t k = 0; k < sizeof(sizes) / sizeof(sizes[0]); ++k) {
    int sw = sizes[k][0], sh = sizes[k][1];
    if (!sw) sw = (w * sh + h - 1) / h; /* a side left open */
    if (!sh) sh = (h * sw + w - 1) / w;
    WebPDecoderOptions p = {.use_scaling = 1, .scaled_width = sizes[k][0], .scaled_height = sizes[k][1]};
    static const int outputs[] = {MODE_RGBA, MODE_rgbA, MODE_YUV, MODE_YUVA};
    for (int i = 0; i < 4; ++i) {
      if (scales_to_black(w, h, sw, sh, lossless, outputs[i] >= MODE_YUV)) ++skipped;
      else decode_both(data, size, &p, outputs[i], "scale");
    }
  }
}

static void prefixes(const uint8_t *data, size_t size) {
  for (size_t n = 0; n <= size; n += n < 80 ? 1 : 1 + size / 90) {
    /* A copy of the exact size lets a sanitizer find reads past the end. */
    uint8_t *part = malloc(n ? n : 1);
    memcpy(part, data, n);
    WebPBitstreamFeatures a, b;
    const int sa = own.WebPGetFeaturesInternal(part, n, &a, WEBP_DECODER_ABI_VERSION);
    const int sb = ref.WebPGetFeaturesInternal(part, n, &b, WEBP_DECODER_ABI_VERSION);
    CHECK(sa == sb, "features of %zu bytes: %d, expected %d", n, sa, sb);
    if (!sa && !sb) CHECK(!memcmp(&a, &b, sizeof(a)), "features of %zu bytes differ", n);
    int w = 0, h = 0, ww = 0, hh = 0;
    CHECK(own.WebPGetInfo(part, n, &w, &h) == ref.WebPGetInfo(part, n, &ww, &hh) && w == ww && h == hh,
          "info of %zu bytes differs", n);
    WebPDecoderOptions o = {0};
    WebPDecoderConfig c, d;
    const int ca = run(&own, part, n, &c, &o, MODE_RGBA), cb = run(&ref, part, n, &d, &o, MODE_RGBA);
    CHECK(ca == cb, "decoding %zu of %zu bytes: %d, expected %d", n, size, ca, cb);
    own.WebPFreeDecBuffer(&c.output);
    ref.WebPFreeDecBuffer(&d.output);
    free(part);
  }
}

static void incremental(const uint8_t *data, size_t size, size_t step, int append, int mode,
                        const WebPDecoderOptions *o) {
  WebPDecoderConfig c, d;
  own.WebPInitDecoderConfigInternal(&c, WEBP_DECODER_ABI_VERSION);
  ref.WebPInitDecoderConfigInternal(&d, WEBP_DECODER_ABI_VERSION);
  c.options = d.options = *o;
  c.output.colorspace = d.output.colorspace = mode;
  WebPIDecoder *a = own.WebPIDecode(NULL, 0, &c), *b = ref.WebPIDecode(NULL, 0, &d);
  CHECK(!a == !b, "WebPIDecode differs");
  if (!a || !b) return;
  int before = 0;
  for (size_t at = 0; at < size;) {
    const size_t n = size - at < step ? size - at : step;
    int sa, sb;
    if (append) {
      sa = own.WebPIAppend(a, data + at, n);
      sb = ref.WebPIAppend(b, data + at, n);
    } else {
      sa = own.WebPIUpdate(a, data, at + n);
      sb = ref.WebPIUpdate(b, data, at + n);
    }
    at += n;
    CHECK(sa == sb, "incremental %zu/%zu step %zu: %d, expected %d", at, size, step, sa, sb);
    int left = -1, top = -1, w = -1, h = -1, l2 = -1, t2 = -1, w2 = -1, h2 = -1;
    const WebPDecBuffer *p = own.WebPIDecodedArea(a, &left, &top, &w, &h);
    const WebPDecBuffer *q = ref.WebPIDecodedArea(b, &l2, &t2, &w2, &h2);
    /* The number of finished rows and the moment of the allocation may differ. */
    if (h > 0 && h2 > 0)
      CHECK(w == w2 && !left && !top, "area at %zu/%zu: width %d, expected %d", at, size, w, w2);
    CHECK(h >= before || !p, "decoded rows went back from %d to %d", before, h);
    if (p) before = h;
    if (p && q && h > 0 && h2 > 0 && mode < MODE_YUV && !o->use_scaling && !o->flip) {
      /* Rows that both report as final must already be right. */
      int most = 0;
      const double e = difference(p->u.RGBA.rgba, q->u.RGBA.rgba, p->u.RGBA.stride, q->u.RGBA.stride,
                                  w * pixel_bytes(mode), h < h2 ? h : h2, &most);
      CHECK(!e, "partial rows differ by %d at %zu/%zu", most, at, size);
    }
    if (sa != VP8_STATUS_SUSPENDED || sb != VP8_STATUS_SUSPENDED) break;
  }
  const int done = own.WebPIUpdate(a, data, size) == VP8_STATUS_OK &&
                   ref.WebPIUpdate(b, data, size) == VP8_STATUS_OK;
  int last = 0, last2 = 0, w = 0, h = 0, s = 0, w2 = 0, h2 = 0, s2 = 0;
  if (!done) {
    /* A bare VP8L stream must arrive in one piece in the reference. */
  } else if (mode < MODE_YUV) {
    const uint8_t *p = own.WebPIDecGetRGB(a, &last, &w, &h, &s);
    const uint8_t *q = ref.WebPIDecGetRGB(b, &last2, &w2, &h2, &s2);
    CHECK(!p == !q && last == last2 && w == w2 && h == h2 && s == s2, "WebPIDecGetRGB differs");
  } else {
    uint8_t *u, *v, *al, *u2, *v2, *al2;
    int us, as, us2, as2;
    const uint8_t *p = own.WebPIDecGetYUVA(a, &last, &u, &v, &al, &w, &h, &s, &us, &as);
    const uint8_t *q = ref.WebPIDecGetYUVA(b, &last2, &u2, &v2, &al2, &w2, &h2, &s2, &us2, &as2);
    CHECK(!p == !q && last == last2 && w == w2 && h == h2 && s == s2 && (!p || (us == us2 && as == as2)),
          "WebPIDecGetYUVA differs");
  }
  int most = 0;
  if (done)
    CHECK(!compare_buffers(&c.output, &d.output, &most), "incremental result differs by %d", most);
  own.WebPIDelete(a);
  ref.WebPIDelete(b);
  own.WebPFreeDecBuffer(&c.output);
  ref.WebPFreeDecBuffer(&d.output);
}

/* Damaged files. The readers notice damage at different points, and coefficients
 * out of range have no defined result. Differences that damaged data can explain
 * are counted by class: a different decode status (only one of them accepts, or two
 * reject codes), other pixels, a different incremental status, a different header
 * status or info status, or another alpha flag in a header both accept. Any
 * other difference is a failure that names its class. */
static int damaged, disagreed, unlike, accepted, rejected, reject_code, header_status, header_fields;
static int info_status, incremental_status;
static void damage(const uint8_t *data, size_t size) {
  uint8_t *copy = malloc(size);
  for (int k = 0; k < 60; ++k) {
    memcpy(copy, data, size);
    const size_t range = k < 25 && size > 60 ? 60 : size;
    for (int i = 0; i < 1 + k % 3; ++i) copy[test_random() % range] ^= 1 << test_random() % 8;
    WebPBitstreamFeatures f, fo;
    const int fb_st = ref.WebPGetFeaturesInternal(copy, size, &f, WEBP_DECODER_ABI_VERSION);
    if (!fb_st && (double)f.width * f.height > 4e6) continue;
    const int fa_st = own.WebPGetFeaturesInternal(copy, size, &fo, WEBP_DECODER_ABI_VERSION);
    if (fa_st != fb_st) {
      ++header_status;
    } else if (!fa_st) {
      if (fo.width != f.width || fo.height != f.height || fo.format != f.format ||
          fo.has_animation != f.has_animation)
        CHECK(0, "damaged header fields: own %dx%d alpha %d animation %d format %d, reference "
              "%dx%d alpha %d animation %d format %d", fo.width, fo.height, fo.has_alpha,
              fo.has_animation, fo.format, f.width, f.height, f.has_alpha, f.has_animation,
              f.format);
      else if (fo.has_alpha != f.has_alpha)
        ++header_fields;
    }
    int iw = 0, ih = 0, rw = 0, rh = 0;
    const int oi = own.WebPGetInfo(copy, size, &iw, &ih);
    const int ri = ref.WebPGetInfo(copy, size, &rw, &rh);
    if (oi != ri)
      ++info_status;
    else if (oi && (iw != rw || ih != rh))
      CHECK(0, "damaged info size: %dx%d, reference %dx%d", iw, ih, rw, rh);
    WebPDecoderOptions o = {0};
    WebPDecoderConfig a, b;
    const int sa = run(&own, copy, size, &a, &o, MODE_RGBA);
    const int sb = run(&ref, copy, size, &b, &o, MODE_RGBA);
    ++damaged;
    if (sa != sb) {
      ++disagreed;
      if (!sa) ++accepted;
      else if (!sb) ++rejected;
      else ++reject_code;
      if (getenv("VERBOSE")) printf("%s: damaged %d: %d, reference %d\n", current, k, sa, sb);
    }
    int pixel_diff = 0;
    if (!sa && !sb) {
      if (a.output.width != b.output.width || a.output.height != b.output.height) {
        CHECK(0, "damaged decoded size: %dx%d, reference %dx%d", a.output.width, a.output.height,
              b.output.width, b.output.height);
      } else {
        int most;
        pixel_diff = compare_buffers(&a.output, &b.output, &most) > 0;
        unlike += pixel_diff;
      }
    }
    WebPIDecoder *c = own.WebPINewDecoder(NULL), *d = ref.WebPINewDecoder(NULL);
    const int ia = own.WebPIAppend(c, copy, size), ib = ref.WebPIAppend(d, copy, size);
    if (ia != ib) {
      ++incremental_status;
      if (getenv("VERBOSE"))
        printf("%s: damaged incremental %d: %d, reference %d\n", current, k, ia, ib);
    } else if (!ia) {
      int la = 0, lb = 0, wa = 0, ha = 0, wb = 0, hb = 0, sta = 0, stb = 0;
      const uint8_t *pa = own.WebPIDecGetRGB(c, &la, &wa, &ha, &sta);
      const uint8_t *pb = ref.WebPIDecGetRGB(d, &lb, &wb, &hb, &stb);
      if (!!pa != !!pb || wa != wb || ha != hb || sta != stb || la != lb) {
        CHECK(0, "damaged incremental shape: %dx%d stride %d rows %d, reference "
              "%dx%d stride %d rows %d", wa, ha, sta, la, wb, hb, stb, lb);
      } else if (pa && pb) {
        int differs = 0;
        for (int y = 0; y < ha && !differs; ++y)
          differs = memcmp(pa + (ptrdiff_t)y * sta, pb + (ptrdiff_t)y * stb, (size_t)wa * 3) != 0;
        if (differs && !pixel_diff)
          CHECK(0, "damaged incremental pixels differ at %dx%d", wa, ha);
      }
    }
    own.WebPIDelete(c);
    ref.WebPIDelete(d);
    own.WebPFreeDecBuffer(&a.output);
    ref.WebPFreeDecBuffer(&b.output);
  }
  free(copy);
}

static void file(const char *name, const uint8_t *data, size_t size) {
  current = name;
  int w, h;
  if (!ref.WebPGetInfo(data, size, &w, &h)) return;
  WebPBitstreamFeatures f;
  const int known = !ref.WebPGetFeaturesInternal(data, size, &f, WEBP_DECODER_ABI_VERSION);
  simple_functions(data, size);
  advanced(data, size, w, h, known && f.format == 2, known && f.has_alpha);
  prefixes(data, size);
  WebPDecoderOptions o = {0};
  incremental(data, size, 1 + size / 300, 1, MODE_RGBA, &o);
  incremental(data, size, 1 + size / 41, 0, MODE_BGR, &o);
  incremental(data, size, 1 + size / 53, 1, MODE_YUVA, &o);
  o.use_cropping = 1;
  o.crop_width = w / 2 + 1;
  o.crop_height = h / 2 + 1;
  o.crop_top = h / 4;
  incremental(data, size, 1 + size / 53, 1, MODE_rgbA, &o);
  o = (WebPDecoderOptions){.use_scaling = 1, .scaled_width = w / 2 + 1, .scaled_height = h / 2 + 1, .flip = 1};
  incremental(data, size, 1 + size / 53, 0, MODE_RGBA, &o);
  damage(data, size);
}

static uint8_t *encode(const WebPConfig *c, const uint8_t *rgba, int w, int h, size_t *size) {
  WebPPicture p;
  WebPMemoryWriter out;
  ref.WebPPictureInitInternal(&p, WEBP_ENCODER_ABI_VERSION);
  ref.WebPMemoryWriterInit(&out);
  p.width = w;
  p.height = h;
  p.use_argb = c->lossless;
  p.writer = ref.WebPMemoryWrite;
  p.custom_ptr = &out;
  ref.WebPPictureImportRGBA(&p, rgba, w * 4);
  if (!ref.WebPEncode(c, &p)) exit(2);
  ref.WebPPictureFree(&p);
  *size = out.size;
  uint8_t *copy = malloc(out.size);
  memcpy(copy, out.mem, out.size);
  ref.WebPMemoryWriterClear(&out);
  return copy;
}

int main(int argc, char **argv) {
  if (argc < 3) return 2;
  setvbuf(stdout, NULL, _IOLBF, 0);
  load_api(argv[1], &own);
  load_api(argv[2], &ref);
  for (int i = 3; i < argc; ++i) {
    FILE *f = fopen(argv[i], "rb");
    if (!f) return 2;
    fseek(f, 0, SEEK_END);
    const long size = ftell(f);
    rewind(f);
    if (size < 0) {
      fclose(f);
      return 2;
    }
    const size_t length = (size_t)size;
    uint8_t *data = malloc(length ? length : 1);
    if (!data) {
      fclose(f);
      return 2;
    }
    if (fread(data, 1, length, f) != length) {
      free(data);
      fclose(f);
      return 2;
    }
    fclose(f);
    file(argv[i], data, length);
    free(data);
  }
  static const int sizes[][2] = {{1, 1}, {2, 3}, {16, 16}, {17, 33}, {64, 47}, {131, 97}, {300, 210}};
  static const char *const kinds[] = {"Photo", "Shapes", "Noise", "Flat", "Soft alpha", "Hard alpha"};
  for (int s = 0; argc == 3 && s < 7; ++s)
    for (int kind = 0; kind < IMAGE_KINDS; ++kind) {
      const int w = sizes[s][0], h = sizes[s][1];
      uint8_t *rgba = make_image(kind, w, h);
      for (int variant = 0; variant < 8; ++variant) {
        WebPConfig c;
        ref.WebPConfigInitInternal(&c, WEBP_PRESET_DEFAULT, 75.f, WEBP_ENCODER_ABI_VERSION);
        static const float quality[8] = {75, 5, 100, 40, 60, 0, 75, 100};
        c.quality = quality[variant];
        c.lossless = variant >= 5;
        c.method = variant == 5 ? 0 : variant == 7 ? 6 : 4;
        c.filter_type = variant != 3;
        c.filter_sharpness = variant == 1 ? 5 : 0;
        c.partitions = variant % 4;
        c.segments = 1 + variant % 4;
        c.alpha_quality = variant == 4 ? 30 : 100;
        c.alpha_compression = variant != 3;
        c.alpha_filtering = variant % 3;
        c.near_lossless = variant == 6 ? 40 : 100;
        size_t size;
        uint8_t *data = encode(&c, rgba, w, h, &size);
        char name[80];
        snprintf(name, sizeof(name), "%s %dx%d %d", kinds[kind], w, h, variant);
        file(name, data, size);
        /* The same image without its container. */
        if (kind == PHOTO && s < 5 && !memcmp(data + 12, "VP8", 3) && data[15] != 88) {
          snprintf(name, sizeof(name), "%s %dx%d %d bare", kinds[kind], w, h, variant);
          file(name, data + 20, size - 20);
        }
        free(data);
      }
      free(rgba);
    }
  /* Known kinds of difference may not become more common either. The limits are
   * per thousand damaged files, somewhat above what the generated files give. */
  const struct { const char *name; int count; double limit; } classes[] = {
    {"acceptance that libwebp lacks", accepted, 7}, {"rejection that libwebp lacks", rejected, 7},
    {"reject code", reject_code, 45},
    {"pixel", unlike, .5},                {"incremental status", incremental_status, 70},
    {"header status", header_status, 1.5}, {"alpha flag", header_fields, .5},
    {"info status", info_status, 1},
  };
  for (size_t k = 0; k < sizeof(classes) / sizeof(*classes) && damaged > 5000; ++k)
    CHECK(classes[k].count * 1000. <= classes[k].limit * damaged,
          "%d of %d damaged files have another %s, limit %.1f per thousand", classes[k].count,
          damaged, classes[k].name, classes[k].limit);
  printf("decode: %d checks, %d failed. Of %d damaged files, %d had another status "
         "(%d accepted only here, %d only by libwebp, %d other reject codes), %d other pixels, %d another "
         "incremental status, %d another header status, %d other header alpha flags and %d "
         "another info status. Skipped %d sizes\n",
         checks, failures, damaged, disagreed, accepted, rejected, reject_code, unlike,
         incremental_status, header_status, header_fields, info_status, skipped);
  for (int i = 0; i < 4; ++i)
    printf("crops: %lld of %lld %s %s bytes compared with the full image\n", compared[i / 2][i % 2],
           cropped[i / 2][i % 2], i / 2 ? "lossless" : "lossy", i % 2 ? "planar" : "packed");
  CHECK(compared[1][0] == cropped[1][0], "lossless packed crops were not compared completely");
  return failures != 0;
}
