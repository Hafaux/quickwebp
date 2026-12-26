/* SPDX-License-Identifier: Apache-2.0 */
/* Checks the encoder, the pictures and the configurations next to a reference
 * build of libwebp.
 *   compare_encode LIBRARY REFERENCE
 * Files of this library must decode to the same pixels with both decoders. */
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

enum { ENC = WEBP_ENCODER_ABI_VERSION, W = 133, H = 77 };

/* ---- Configurations ---- */

static void configurations(void) {
  current = "config";
  WebPConfig a, b;
  for (int preset = -1; preset < 8; ++preset)
    for (int q = -1; q <= 101; q += 17) {
      memset(&a, 0, sizeof(a));
      memset(&b, 0, sizeof(b));
      const int ra = own.WebPConfigInitInternal(&a, preset, q, ENC);
      const int rb = ref.WebPConfigInitInternal(&b, preset, q, ENC);
      a.use_delta_palette = b.use_delta_palette = 0; /* not set by the reference */
      CHECK(ra == rb && !memcmp(&a, &b, sizeof(a)), "preset %d quality %d differs", preset, q);
    }
  for (int level = -2; level < 12; ++level) {
    const int ra = own.WebPConfigLosslessPreset(&a, level);
    const int rb = ref.WebPConfigLosslessPreset(&b, level);
    CHECK(ra == rb && !memcmp(&a, &b, sizeof(a)), "lossless preset %d differs", level);
  }
  CHECK(!own.WebPConfigInitInternal(&a, 0, 75, 0x100) && !own.WebPConfigInitInternal(NULL, 0, 75, ENC) &&
            !own.WebPValidateConfig(NULL),
        "invalid arguments are accepted");
  /* Every field on its own, and then random combinations. */
  for (size_t field = 0; field < sizeof(WebPConfig) / 4; ++field)
    for (int v = -3; v < 110; ++v) {
      ref.WebPConfigInitInternal(&a, 0, 50, ENC);
      a.use_delta_palette = 0;
      const float f = (float)v;
      if (field == offsetof(WebPConfig, quality) / 4 || field == offsetof(WebPConfig, target_PSNR) / 4)
        memcpy((char *)&a + 4 * field, &f, 4);
      else
        memcpy((char *)&a + 4 * field, &v, 4);
      CHECK(own.WebPValidateConfig(&a) == ref.WebPValidateConfig(&a), "field %zu value %d differs",
            field, v);
    }
}

/* ---- Pictures ---- */

static WebPPicture picture(const Api *api, const uint8_t *rgba, int w, int h, int argb) {
  WebPPicture p;
  api->WebPPictureInitInternal(&p, ENC);
  p.width = w;
  p.height = h;
  p.use_argb = argb;
  if (!api->WebPPictureImportRGBA(&p, rgba, 4 * w)) printf("import failed\n");
  return p;
}

static int rows_differ(const uint8_t *a, int sa, const uint8_t *b, int sb, int bytes, int h) {
  int most = 0;
  if (!a != !b) return 256;
  for (int y = 0; a && y < h; ++y)
    for (int x = 0; x < bytes; ++x) {
      const int d = abs(a[(ptrdiff_t)y * sa + x] - b[(ptrdiff_t)y * sb + x]);
      if (d > most) most = d;
    }
  return most;
}

/* The largest difference, or 256 if the pictures have other properties. */
static int pictures_differ(const WebPPicture *a, const WebPPicture *b) {
  if (a->use_argb != b->use_argb || a->colorspace != b->colorspace || a->width != b->width ||
      a->height != b->height || a->y_stride != b->y_stride || a->uv_stride != b->uv_stride ||
      a->a_stride != b->a_stride || a->argb_stride != b->argb_stride ||
      a->error_code != b->error_code)
    return 256;
  const int w = a->width, h = a->height;
  if (a->use_argb)
    return rows_differ((uint8_t *)a->argb, 4 * a->argb_stride, (uint8_t *)b->argb,
                       4 * b->argb_stride, 4 * w, h);
  int most = rows_differ(a->y, a->y_stride, b->y, b->y_stride, w, h);
  int d = rows_differ(a->u, a->uv_stride, b->u, b->uv_stride, (w + 1) / 2, (h + 1) / 2);
  most = d > most ? d : most;
  d = rows_differ(a->v, a->uv_stride, b->v, b->uv_stride, (w + 1) / 2, (h + 1) / 2);
  most = d > most ? d : most;
  d = rows_differ(a->a, a->a_stride, b->a, b->a_stride, w, h);
  return d > most ? d : most;
}

#define BOTH(call) (own.call == ref.call)

static void distortions(const uint8_t *rgba, const uint8_t *other) {
  for (int argb = 0; argb < 2; ++argb) {
    WebPPicture a = picture(&ref, rgba, W, H, argb), b = picture(&ref, other, W, H, argb);
    for (int type = 0; type < 3; ++type) {
      float x[5], y[5];
      const int ra = own.WebPPictureDistortion(&a, &b, type, x);
      const int rb = ref.WebPPictureDistortion(&a, &b, type, y);
      CHECK(ra == rb, "distortion %d result differs", type);
      if (ra && rb)
        for (int i = 0; i < 5; ++i)
          CHECK(fabs(x[i] - y[i]) < .02, "distortion %d of plane %d: %f, expected %f", type, i,
                x[i], y[i]);
    }
    if (!argb)
      for (int type = 0; type < 3; ++type) {
        float d[2] = {0}, r[2] = {0};
        own.WebPPlaneDistortion(a.y, a.y_stride, b.y, b.y_stride, W, H, 1, type, &d[0], &r[0]);
        ref.WebPPlaneDistortion(a.y, a.y_stride, b.y, b.y_stride, W, H, 1, type, &d[1], &r[1]);
        CHECK(fabs(d[0] - d[1]) <= 1e-4 * fabs(d[1]) && fabs(r[0] - r[1]) < .02,
              "plane distortion %d: %f %f, expected %f %f", type, d[0], r[0], d[1], r[1]);
      }
    ref.WebPPictureFree(&a);
    ref.WebPPictureFree(&b);
  }
}

/* One sample differs a little, so the result is better than the 99 dB of equal images. */
static void small_difference(void) {
  enum { N = 512 };
  uint8_t *a = malloc(4 * N * N), *b = malloc(4 * N * N);
  memset(a, 180, 4 * N * N);
  memset(b, 180, 4 * N * N);
  b[4 * (N * N / 2 + N / 2)] = 181;
  WebPPicture p = picture(&ref, a, N, N, 1), q = picture(&ref, b, N, N, 1);
  for (int type = 0; type < 3; ++type) {
    float x[5], y[5];
    const int ra = own.WebPPictureDistortion(&p, &q, type, x);
    const int rb = ref.WebPPictureDistortion(&p, &q, type, y);
    CHECK(ra && rb, "small difference");
    if (ra && rb)
      for (int i = 0; i < 5; ++i)
        CHECK(fabs(x[i] - y[i]) < .02, "small difference %d of plane %d: %f, expected %f", type,
              i, x[i], y[i]);
  }
  ref.WebPPictureFree(&p);
  ref.WebPPictureFree(&q);
  free(a);
  free(b);
}

/* The error of the colors that a decoder shows. */
static double shown_error(WebPPicture *p, const uint8_t *rgba) {
  WebPPicture q;
  float result[5];
  ref.WebPPictureCopy(p, &q);
  ref.WebPPictureYUVAToARGB(&q);
  WebPPicture source = picture(&ref, rgba, p->width, p->height, 1);
  ref.WebPPictureDistortion(&source, &q, 0, result);
  ref.WebPPictureFree(&source);
  ref.WebPPictureFree(&q);
  return result[4];
}

static void pictures(int kind) {
  uint8_t *rgba = make_image(kind, W, H), *other = make_image(kind, W, H);
  for (int i = 0; i < 4 * W * H; i += 3) other[i] ^= test_random() % 16;
  distortions(rgba, other);
  for (int argb = 0; argb < 2; ++argb) {
    WebPPicture a = picture(&own, rgba, W, H, argb), b = picture(&ref, rgba, W, H, argb), c, d;
    CHECK(!pictures_differ(&a, &b), "import differs");
    CHECK(own.WebPPictureHasTransparency(&a) == ref.WebPPictureHasTransparency(&b), "transparency differs");
    own.WebPPictureCopy(&a, &c);
    ref.WebPPictureCopy(&b, &d);
    CHECK(!pictures_differ(&c, &d) && !own.WebPPictureIsView(&c), "copy differs");
    own.WebPBlendAlpha(&c, 0x3080d0);
    ref.WebPBlendAlpha(&d, 0x3080d0);
    int most = pictures_differ(&c, &d);
    CHECK(most <= (argb ? 0 : 2), "blended picture differs by %d", most);
    own.WebPPictureFree(&c);
    ref.WebPPictureFree(&d);
    static const int areas[][4] = {{3, 5, 40, 31}, {0, 0, W, H}, {W - 1, H - 1, 1, 1}, {W - 1, 0, 2, 2},
                                   {-1, 0, 5, 5}, {4, 4, 0, 3}, {7, 7, W - 6, 5}};
    for (int i = 0; i < 7; ++i) {
      const int *r = areas[i];
      const int va = own.WebPPictureView(&a, r[0], r[1], r[2], r[3], &c);
      const int vb = ref.WebPPictureView(&b, r[0], r[1], r[2], r[3], &d);
      CHECK(va == vb, "view %d result differs", i);
      if (!va || !vb) continue;
      CHECK(!pictures_differ(&c, &d) && own.WebPPictureIsView(&c), "view %d differs", i);
      /* Scaling a view makes it a picture of its own. */
      for (int k = 0; k < 4; ++k) {
        WebPPicture e, f, whole;
        own.WebPPictureView(&a, r[0], r[1], r[2], r[3], &e);
        /* The reference changes the pixels behind the view. */
        ref.WebPPictureCopy(&b, &whole);
        ref.WebPPictureView(&whole, r[0], r[1], r[2], r[3], &f);
        const int w = k == 0 ? 20 : k == 1 ? 0 : k == 2 ? 90 : 0, h = k == 0 ? 11 : k == 1 ? 9 : 0;
        CHECK(own.WebPPictureRescale(&e, w, h) == ref.WebPPictureRescale(&f, w, h) &&
                  e.width == f.width && e.height == f.height && e.error_code == f.error_code,
              "view %d scale %d: %dx%d e%d, expected %dx%d e%d", i, k, e.width, e.height,
              e.error_code, f.width, f.height, f.error_code);
        if (e.error_code == VP8_ENC_OK && f.error_code == VP8_ENC_OK)
          CHECK(!pictures_differ(&e, &f), "view %d scale %d pixels differ", i, k);
        own.WebPPictureFree(&e);
        ref.WebPPictureFree(&f);
        ref.WebPPictureFree(&whole);
      }
      own.WebPPictureCrop(&c, 1, 1, 1, 1);
      own.WebPPictureFree(&c);
    }
    /* A view may replace its source, which then stays the owner. */
    own.WebPPictureCopy(&a, &c);
    ref.WebPPictureCopy(&b, &d);
    CHECK(own.WebPPictureView(&c, 9, 7, 50, 40, &c) == ref.WebPPictureView(&d, 9, 7, 50, 40, &d) &&
              own.WebPPictureIsView(&c) == ref.WebPPictureIsView(&d) && !pictures_differ(&c, &d),
          "view in place differs");
    own.WebPPictureFree(&c);
    ref.WebPPictureFree(&d);
    own.WebPPictureCopy(&a, &c);
    ref.WebPPictureCopy(&b, &d);
    CHECK(own.WebPPictureCrop(&c, 9, 7, 50, 40) && ref.WebPPictureCrop(&d, 9, 7, 50, 40) &&
              !pictures_differ(&c, &d), "crop differs");
    own.WebPPictureFree(&c);
    ref.WebPPictureFree(&d);
    if (argb) {
      own.WebPPictureCopy(&a, &c);
      ref.WebPPictureCopy(&b, &d);
      CHECK(own.WebPPictureARGBToYUVA(&c, 0) == ref.WebPPictureARGBToYUVA(&d, 0) &&
                !pictures_differ(&c, &d), "YUV conversion differs");
      const double plain = shown_error(&c, rgba);
      c.use_argb = d.use_argb = 1;
      own.WebPPictureARGBToYUVADithered(&c, 0, 1.f);
      CHECK(!c.use_argb && shown_error(&c, rgba) > fmin(plain - 1.5, 45), "dithered error %.2f, plain %.2f",
            shown_error(&c, rgba), plain);
      c.use_argb = d.use_argb = 1;
      CHECK(own.WebPPictureSharpARGBToYUVA(&c) && ref.WebPPictureSharpARGBToYUVA(&d) && !c.use_argb,
            "sharp conversion failed");
      const double sharp = shown_error(&c, rgba), expected = shown_error(&d, rgba);
      CHECK(sharp >= fmin(plain, expected) - .1 && sharp > expected - 1.5, "sharp PSNR %.2f, reference %.2f, plain %.2f",
            sharp, expected, plain);
      own.WebPPictureFree(&c);
      ref.WebPPictureFree(&d);
    } else {
      own.WebPPictureCopy(&a, &c);
      ref.WebPPictureCopy(&b, &d);
      CHECK(own.WebPPictureYUVAToARGB(&c) && ref.WebPPictureYUVAToARGB(&d), "RGB conversion failed");
      CHECK(!pictures_differ(&c, &d), "RGB conversion differs by %d", pictures_differ(&c, &d));
      own.WebPPictureFree(&c);
      ref.WebPPictureFree(&d);
    }
    own.WebPCleanupTransparentArea(&a);
    ref.WebPCleanupTransparentArea(&b);
    most = pictures_differ(&a, &b);
    CHECK(!most, "cleaned picture differs by %d", most);
    own.WebPPictureFree(&a);
    ref.WebPPictureFree(&b);
  }
  /* All layouts, with padding and upside down. */
  typedef int Import(WebPPicture *, const uint8_t *, int);
  Import *const f[2][6] = {{own.WebPPictureImportRGB, own.WebPPictureImportBGR, own.WebPPictureImportRGBA,
                            own.WebPPictureImportBGRA, own.WebPPictureImportRGBX, own.WebPPictureImportBGRX},
                           {ref.WebPPictureImportRGB, ref.WebPPictureImportBGR, ref.WebPPictureImportRGBA,
                            ref.WebPPictureImportBGRA, ref.WebPPictureImportRGBX, ref.WebPPictureImportBGRX}};
  for (int i = 0; i < 6; ++i)
    for (int k = 0; k < 6; ++k) {
      WebPPicture a, b;
      own.WebPPictureInitInternal(&a, ENC);
      ref.WebPPictureInitInternal(&b, ENC);
      a.width = b.width = 50;
      a.height = b.height = 21;
      a.use_argb = b.use_argb = k & 1;
      const int bytes = 50 * (i < 2 ? 3 : 4), stride = k < 2 ? bytes : k < 4 ? bytes + 8 : -bytes - 5;
      const uint8_t *from = stride < 0 ? rgba - 20 * stride : rgba;
      CHECK(f[0][i](&a, from, stride) == f[1][i](&b, from, stride) && !pictures_differ(&a, &b),
            "import %d stride %d differs", i, stride);
      CHECK(!f[0][i](&a, from, bytes - 1) && !f[0][i](&a, NULL, bytes) && !f[0][i](NULL, from, bytes),
            "import %d accepts bad arguments", i);
      own.WebPPictureFree(&a);
      ref.WebPPictureFree(&b);
    }
  free(rgba);
  free(other);
}

/* ---- Encoding ---- */

typedef struct {
  int calls, last, stop_at, backwards;
} Hook;
static int hook(int percent, const WebPPicture *p) {
  Hook *h = p->user_data;
  ++h->calls;
  h->backwards |= percent < h->last || percent > 100;
  h->last = percent;
  return percent < h->stop_at;
}
static int refuse(const uint8_t *data, size_t size, const WebPPicture *p) {
  (void)data, (void)size, (void)p;
  return 0;
}

typedef struct {
  size_t size;
  double psnr, ssim;
  WebPAuxStats stats;
} Outcome;

/* Structural similarity in dB, as the reference measures it. Changes `out`: the colors of
 * transparent pixels do not count. */
static double similarity(const uint8_t *rgba, uint8_t *out, int w, int h) {
  float result[5] = {0};
  for (int i = 0; i < w * h; ++i)
    if (!rgba[4 * i + 3]) memcpy(out + 4 * i, rgba + 4 * i, 4);
  WebPPicture p = picture(&ref, rgba, w, h, 1), q = picture(&ref, out, w, h, 1);
  CHECK(ref.WebPPictureDistortion(&p, &q, 1, result), "similarity");
  ref.WebPPictureFree(&p);
  ref.WebPPictureFree(&q);
  return result[4];
}

/* The incremental decoder of the reference must take the file at once, in halves and in
 * single bytes. */
static void in_steps(const uint8_t *file, size_t size, int w, int h) {
  const size_t steps[] = {size, size / 2 + 1, 1};
  for (int i = 0; i < (size < 2000 ? 3 : 2); ++i) {
    WebPIDecoder *d = ref.WebPINewRGB(MODE_RGBA, NULL, 0, 0);
    VP8StatusCode status = VP8_STATUS_SUSPENDED;
    for (size_t at = 0; at < size && status == VP8_STATUS_SUSPENDED; at += steps[i])
      status = ref.WebPIAppend(d, file + at, size - at < steps[i] ? size - at : steps[i]);
    CHECK(!status, "steps of %zu bytes: status %d for %dx%d and %zu bytes", steps[i], status, w, h, size);
    ref.WebPIDelete(d);
  }
}

/* Small files have so few mode bits that a reader can load them with the headers. */
static void tiny(void) {
  current = "tiny";
  for (int kind = 0; kind < IMAGE_KINDS; ++kind)
    for (int w = 1; w <= 18; w += w < 8 ? 1 : 3)
      for (int h = 1; h <= 18; h += h < 8 ? 2 : 3) {
        uint8_t *rgba = make_image(kind, w, h);
        for (int quality = 5; quality <= 100; quality += 19)
          for (int method = 0; method <= 4; method += 2) {
            WebPConfig c;
            WebPMemoryWriter out;
            own.WebPConfigInitInternal(&c, 0, (float)quality, ENC);
            c.method = method;
            WebPPicture p = picture(&own, rgba, w, h, 1);
            own.WebPMemoryWriterInit(&out);
            p.writer = own.WebPMemoryWrite;
            p.custom_ptr = &out;
            CHECK(own.WebPEncode(&c, &p), "tiny image");
            in_steps(out.mem, out.size, w, h);
            own.WebPMemoryWriterClear(&out);
            own.WebPPictureFree(&p);
          }
        free(rgba);
      }
}

/* Encodes with `api` and decodes with both libraries. */
static Outcome encode(const Api *api, const WebPConfig *c, const uint8_t *rgba, int w, int h, int argb) {
  Outcome o = {0};
  WebPMemoryWriter out;
  Hook state = {.stop_at = 1000};
  WebPPicture p = picture(api, rgba, w, h, argb);
  api->WebPMemoryWriterInit(&out);
  p.writer = api->WebPMemoryWrite;
  p.custom_ptr = &out;
  p.stats = &o.stats;
  p.user_data = &state;
  p.progress_hook = hook;
  const int ok = api->WebPEncode(c, &p);
  CHECK(ok && !p.error_code, "encoding failed with %d", p.error_code);
  if (api == &own)
    CHECK(state.calls > 3 && !state.backwards && state.last == 100, "progress: %d calls, last %d", state.calls,
        state.last);
  CHECK(!!p.use_argb == !!c->lossless, "use_argb is %d after encoding", p.use_argb);
  int wa, ha, wb, hb;
  uint8_t *a = own.WebPDecodeRGBA(out.mem, out.size, &wa, &ha);
  uint8_t *b = ref.WebPDecodeRGBA(out.mem, out.size, &wb, &hb);
  CHECK(a && b && wa == w && ha == h && wb == w && hb == h, "the file does not decode");
  if (a && b) {
    CHECK(!memcmp(a, b, (size_t)w * h * 4), "the decoders disagree");
    double error = 0, visible = 0;
    int wrong_alpha = 0, wrong = 0;
    for (int i = 0; i < w * h; ++i) {
      const int alpha = rgba[4 * i + 3];
      const int same_alpha = b[4 * i + 3] == alpha;
      wrong_alpha += !same_alpha;
      if (!alpha && !(c->lossless && c->exact)) continue;
      ++visible;
      for (int k = 0; k < 3; ++k) {
        const int d = b[4 * i + k] - rgba[4 * i + k];
        wrong += d != 0;
        error += d * d;
      }
    }
    o.psnr = error > 0 ? 10 * log10(255. * 255 * 3 * visible / error) : 99;
    /* The near-lossless mode of the reference changes alpha too. */
    if ((c->alpha_quality == 100 || c->lossless) && (c->near_lossless == 100 || api == &own))
      CHECK(!wrong_alpha, "%d alpha values changed", wrong_alpha);
    if (c->lossless && c->near_lossless == 100 && argb) CHECK(!wrong, "%d lossless samples changed", wrong);
    o.ssim = similarity(rgba, b, w, h);
  }
  own.WebPFree(a);
  ref.WebPFree(b);
  if (api == &own) in_steps(out.mem, out.size, w, h);
  o.size = out.size;
  CHECK(o.stats.coded_size == (int)out.size, "coded_size is %d of %zu", o.stats.coded_size, out.size);
  api->WebPMemoryWriterClear(&out);
  api->WebPPictureFree(&p);
  return o;
}

static double size_ratio, psnr_gain, ssim_gain;
static int compared;

static void matrix(const uint8_t *rgba, int w, int h, const char *image) {
  char name[100];
  WebPConfig base;
  own.WebPConfigInitInternal(&base, 0, 75, ENC);
#define CASE(text, ...)                                                               \
  do {                                                                                \
    WebPConfig c = base;                                                              \
    __VA_ARGS__;                                                                      \
    snprintf(name, sizeof(name), "%s %s", image, text);                               \
    current = name;                                                                   \
    CHECK(own.WebPValidateConfig(&c), "invalid test");                                \
    const Outcome a = encode(&own, &c, rgba, w, h, 1), b = encode(&ref, &c, rgba, w, h, 1); \
    size_ratio += log((double)a.size / b.size);                                       \
    /* Differences beyond 48 dB are invisible. */                                     \
    psnr_gain += fmin(a.psnr, 48) - fmin(b.psnr, 48);                                 \
    ssim_gain += fmin(a.ssim, 25) - fmin(b.ssim, 25);                                 \
    ++compared;                                                                       \
    if (getenv("VERBOSE"))                                                            \
      printf("%-34s %7zu %6.2f %6.2f   reference %7zu %6.2f %6.2f\n", name, a.size, a.psnr, \
             a.ssim, b.size, b.psnr, b.ssim);                                         \
  } while (0)
  for (int m = 0; m <= 6; ++m) CASE("method", c.method = m);
  static const float q[] = {0, 10, 35, 60, 80, 90, 100};
  for (int i = 0; i < 7; ++i) CASE("quality", c.quality = q[i]);
  for (int i = 1; i <= 4; ++i) CASE("segments", c.segments = i; c.sns_strength = 100; c.preprocessing = i & 1);
  for (int i = 0; i <= 3; ++i) CASE("partitions", c.partitions = i; c.thread_level = i & 1);
  CASE("simple filter", c.filter_type = 0; c.filter_strength = 80);
  CASE("sharp filter", c.filter_sharpness = 7; c.filter_strength = 100);
  CASE("no filter", c.filter_strength = 0; c.sns_strength = 0);
  CASE("autofilter", c.autofilter = 1);
  CASE("raw alpha", c.alpha_compression = 0);
  CASE("best alpha", c.alpha_filtering = 2);
  CASE("alpha quality", c.alpha_quality = 20; c.alpha_filtering = 0);
  CASE("sharp yuv", c.use_sharp_yuv = 1);
  CASE("dithering", c.preprocessing = 2);
  CASE("partition limit", c.partition_limit = 100);
  CASE("exact", c.exact = 1);
  CASE("low memory", c.low_memory = 1; c.thread_level = 1);
  CASE("emulate jpeg", c.emulate_jpeg_size = 1);
  for (int level = 0; level <= 9; level += 3) CASE("lossless", own.WebPConfigLosslessPreset(&c, level));
  CASE("lossless exact", c.lossless = 1; c.exact = 1; c.thread_level = 1);
  CASE("near lossless", c.lossless = 1; c.near_lossless = 40);
  /* YUV input. */
  current = "YUV input";
  encode(&own, &base, rgba, w, h, 0);
  WebPConfig c = base;
  c.lossless = 1;
  encode(&own, &c, rgba, w, h, 0);
}

static void targets(const uint8_t *rgba, int w, int h) {
  WebPConfig c;
  own.WebPConfigInitInternal(&c, 0, 75, ENC);
  const Outcome plain = encode(&own, &c, rgba, w, h, 1);
  c.quality = 0;
  const Outcome low = encode(&own, &c, rgba, w, h, 1);
  c.quality = 100;
  const Outcome high = encode(&own, &c, rgba, w, h, 1);
  c.quality = 75;
  c.pass = 8;
  for (int percent = 60; percent <= 200; percent += 35) {
    c.target_size = (int)plain.size * percent / 100;
    const Outcome o = encode(&own, &c, rgba, w, h, 1);
    const double best = fmax(low.size, fmin(high.size, c.target_size));
    CHECK(fabs(o.size / best - 1) < .12, "size %zu for a target of %d", o.size, c.target_size);
  }
  c.target_size = 0;
  for (int target = 32; target <= 44; target += 4) {
    c.target_PSNR = (float)target;
    const Outcome o = encode(&own, &c, rgba, w, h, 1);
    const double best = fmax(low.stats.PSNR[3], fmin(high.stats.PSNR[3], target));
    CHECK(fabs(o.stats.PSNR[3] - best) < .8, "PSNR %.2f for a target of %d", o.stats.PSNR[3], target);
  }
  /* Out of reach: the best there is. */
  c.target_PSNR = INFINITY;
  CHECK(encode(&own, &c, rgba, w, h, 1).size >= high.size * 9 / 10, "infinite PSNR");
  c.target_PSNR = 1e12f;
  CHECK(encode(&own, &c, rgba, w, h, 1).size >= high.size * 9 / 10, "PSNR of 1e12");
}

/* The partitions, segments and filters as another decoder would see them, and
 * the failures of callbacks. */
static void behavior(const uint8_t *rgba, int w, int h) {
  current = "behavior";
  WebPConfig c;
  own.WebPConfigInitInternal(&c, 0, 90, ENC);
  uint8_t map[256];
  WebPAuxStats s;
  const int blocks = ((w + 15) / 16) * ((h + 15) / 16);
  for (int type = 0; type <= 7; ++type) {
    WebPPicture p = picture(&own, rgba, w, h, 1);
    p.extra_info = map;
    p.extra_info_type = type;
    p.stats = &s;
    memset(map, 200, sizeof(map));
    c.show_compressed = 1;
    CHECK(own.WebPEncode(&c, &p), "encoding without a writer failed: %d", p.error_code);
    c.show_compressed = 0;
    int large = 0, other = 0;
    for (int i = 0; i < blocks; ++i) {
      large += map[i] == 1;
      other += type == 3 && map[i] != s.segment_quant[0] && map[i] != s.segment_quant[1] &&
               map[i] != s.segment_quant[2] && map[i] != s.segment_quant[3];
      other += (type == 2 || type == 5) && map[i] > 3;
    }
    if (type == 1) CHECK(large == s.block_count[1], "%d of %d large blocks in the map", large, s.block_count[1]);
    CHECK(!other && map[blocks] == 200, "map %d is wrong", type);
    CHECK(s.block_count[0] + s.block_count[1] == blocks, "%d + %d blocks", s.block_count[0], s.block_count[1]);
    CHECK(s.segment_size[0] + s.segment_size[1] + s.segment_size[2] + s.segment_size[3] == blocks,
          "segment sizes are wrong");
    own.WebPPictureFree(&p);
  }
  for (int lossless = 0; lossless < 2; ++lossless) {
    c.lossless = lossless;
    WebPPicture p = picture(&own, rgba, w, h, 1);
    for (int stop = 1; stop <= 100; stop += 9) {
      Hook state = {.stop_at = stop};
      p.user_data = &state;
      p.progress_hook = hook;
      p.use_argb = 1;
      CHECK(!own.WebPEncode(&c, &p) && p.error_code == VP8_ENC_ERROR_USER_ABORT, "stop at %d: error %d", stop,
            p.error_code);
    }
    p.progress_hook = NULL;
    p.use_argb = 1;
    p.writer = refuse;
    CHECK(!own.WebPEncode(&c, &p) && p.error_code == VP8_ENC_ERROR_BAD_WRITE, "failed write: error %d",
          p.error_code);
    own.WebPPictureFree(&p);
  }
  /* The same errors for bad input. */
  for (int k = 0; k < 8; ++k) {
    WebPPicture p[2];
    int result[2], error[2];
    for (int i = 0; i < 2; ++i) {
      const Api *api = i ? &ref : &own;
      api->WebPConfigInitInternal(&c, 0, 75, ENC);
      p[i] = picture(api, rgba, w, h, k & 1);
      if (k == 2) p[i].width = 0;
      if (k == 3) p[i].height = 20000;
      if (k == 4) c.method = 7;
      if (k == 5) p[i].argb = NULL;
      if (k == 6) p[i].y = NULL;
      if (k == 7) c.lossless = 1, p[i].argb = NULL;
      result[i] = api->WebPEncode(k == 1 ? NULL : &c, &p[i]);
      error[i] = p[i].error_code;
      api->WebPPictureFree(&p[i]);
    }
    CHECK(result[0] == result[1] && error[0] == error[1], "bad input %d: %d e%d, expected %d e%d", k, result[0],
          error[0], result[1], error[1]);
  }
}

static void simple(const uint8_t *rgba, int w, int h) {
  current = "simple";
  typedef size_t Lossy(const uint8_t *, int, int, int, float, uint8_t **);
  typedef size_t Lossless(const uint8_t *, int, int, int, uint8_t **);
  Lossy *const a[] = {own.WebPEncodeRGB, own.WebPEncodeBGR, own.WebPEncodeRGBA, own.WebPEncodeBGRA};
  Lossy *const r[] = {ref.WebPEncodeRGB, ref.WebPEncodeBGR, ref.WebPEncodeRGBA, ref.WebPEncodeBGRA};
  Lossless *const b[] = {own.WebPEncodeLosslessRGB, own.WebPEncodeLosslessBGR, own.WebPEncodeLosslessRGBA,
                         own.WebPEncodeLosslessBGRA};
  typedef uint8_t *Decode(const uint8_t *, size_t, int *, int *);
  Decode *const d[] = {ref.WebPDecodeRGB, ref.WebPDecodeBGR, ref.WebPDecodeRGBA, ref.WebPDecodeBGRA};
  for (int i = 0; i < 4; ++i) {
    const int bytes = i < 2 ? 3 : 4, stride = w * bytes;
    uint8_t *out = NULL;
    int ww = 0, hh = 0;
    size_t size = a[i](rgba, w, h, stride, 80, &out);
    uint8_t *back = d[i](out, size, &ww, &hh);
    uint8_t *file = NULL;
    const size_t expected = r[i](rgba, w, h, stride, 80, &file);
    uint8_t *other = d[i](file, expected, NULL, NULL);
    double error = 0, limit = 0;
    for (int k = 0; back && other && k < stride * h; ++k)
      if (i < 2 || rgba[k | 3]) {
        error += (back[k] - rgba[k]) * (back[k] - rgba[k]);
        limit += (other[k] - rgba[k]) * (other[k] - rgba[k]);
      }
    CHECK(size && back && other && ww == w && hh == h && error < 1.3 * limit + stride * h,
          "lossy %d: %zu bytes, error %.1f, reference %zu, %.1f", i, size, error / (stride * h), expected,
          limit / (stride * h));
    ref.WebPFree(back);
    ref.WebPFree(other);
    ref.WebPFree(file);
    own.WebPFree(out);
    size = b[i](rgba, w, h, stride, &out);
    back = d[i](out, size, &ww, &hh);
    int wrong = !back;
    for (int k = 0; back && k < stride * h; ++k) wrong += (i < 2 || rgba[k | 3]) && back[k] != rgba[k];
    CHECK(size && !wrong, "lossless %d: %d wrong samples", i, wrong);
    ref.WebPFree(back);
    own.WebPFree(out);
    CHECK(!a[i](NULL, w, h, stride, 80, &out) && !out && !a[i](rgba, 0, h, stride, 80, &out) &&
              !b[i](rgba, w, h, stride - 1, &out) && !a[i](rgba, w, h, stride, 80, NULL),
          "bad arguments are accepted");
  }
}

int main(int argc, char **argv) {
  if (argc != 3) return 2;
  setvbuf(stdout, NULL, _IOLBF, 0);
  load_api(argv[1], &own);
  load_api(argv[2], &ref);
  static const char *const kinds[] = {"photo", "shapes", "noise", "flat", "soft alpha", "hard alpha"};
  configurations();
  small_difference();
  for (int kind = 0; kind < IMAGE_KINDS; ++kind) {
    char name[50];
    snprintf(name, sizeof(name), "picture %s", kinds[kind]);
    current = name;
    pictures(kind);
  }
  static const int sizes[][2] = {{1, 1}, {2, 3}, {16, 16}, {35, 18}, {170, 133}, {420, 300}};
  for (int s = 0; s < 6; ++s)
    for (int kind = 0; kind < IMAGE_KINDS; ++kind) {
      const int w = sizes[s][0], h = sizes[s][1];
      uint8_t *rgba = make_image(kind, w, h);
      char name[50];
      snprintf(name, sizeof(name), "%s %dx%d", kinds[kind], w, h);
      matrix(rgba, w, h, name);
      if (s == 4) {
        behavior(rgba, w, h);
        simple(rgba, w, h);
        current = name;
        if (kind != FLAT && kind != NOISE) targets(rgba, w, h);
      }
      free(rgba);
    }
  /* The means are 1.026, -0.84 and +0.09 dB. A change that makes these worse should fail. */
  tiny();
  current = "all files";
  CHECK(size_ratio / compared < log(1.035) && psnr_gain / compared > -.95 &&
            ssim_gain / compared > -.02, "larger or worse files");
  printf("encode: %d checks, %d failed. Over %d synthetic files: size %.3f of the reference, PSNR %+.2f and SSIM %+.2f dB\n",
         checks, failures, compared, exp(size_ratio / compared), psnr_gain / compared,
         ssim_gain / compared);
  return failures != 0;
}
