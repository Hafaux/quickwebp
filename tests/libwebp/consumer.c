/* SPDX-License-Identifier: Apache-2.0 */
/* A program as users of libwebp write them. It includes only the public headers
 * and needs no reference. The build runs it with the static and the shared
 * library, as C and as C++, and with the original headers if they are present. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <webp/decode.h>
#include <webp/encode.h>

static int failures;
#define EXPECT(ok)                                                    \
  do {                                                                \
    if (!(ok)) ++failures, printf("line %d: %s\n", __LINE__, #ok);    \
  } while (0)

enum { W = 197, H = 141 };
static uint8_t rgba[W * H * 4];

static void paint(void) {
  for (int y = 0; y < H; ++y)
    for (int x = 0; x < W; ++x) {
      uint8_t *p = rgba + 4 * (y * W + x);
      p[0] = (uint8_t)(128 + 90 * sin(x * .05));
      p[1] = (uint8_t)(128 + 90 * cos(y * .04 + x * .01));
      p[2] = (uint8_t)((x / 16 + y / 16) % 2 ? 200 : 60);
      p[3] = (uint8_t)(x < 20 ? 0 : x < 60 ? 6 * (x - 20) : 255);
    }
}

static void check_import(void) {
  typedef int Import(WebPPicture *, const uint8_t *, int);
  Import *const load[] = {WebPPictureImportRGB,  WebPPictureImportBGR,
                          WebPPictureImportRGBA, WebPPictureImportBGRA,
                          WebPPictureImportRGBX, WebPPictureImportBGRX};
  /* Padded rows, both directions, spanning vector and tail widths. */
  for (int k = 0; k < 6; ++k)
    for (int w = 1; w <= 35; ++w) {
      int step = k < 2 ? 3 : 4, pitch = step * w + 1;
      int stride = w & 1 ? -pitch : pitch;
      const uint8_t *first = rgba + 1 + (stride < 0 ? 2 * pitch : 0);
      WebPPicture p;
      EXPECT(WebPPictureInit(&p));
      p.use_argb = 1;
      p.width = w;
      p.height = 3;
      EXPECT(load[k](&p, first, stride) && p.argb);
      for (int y = 0; y < 3 && p.argb; ++y)
        for (int x = 0; x < w; ++x) {
          const uint8_t *v = first + stride * y + step * x;
          uint32_t alpha = k == 2 || k == 3 ? v[3] : 255;
          uint32_t argb = alpha << 24 | v[k & 1 ? 2 : 0] << 16 | v[1] << 8 | v[k & 1 ? 0 : 2];
          EXPECT(p.argb[y * p.argb_stride + x] == argb);
        }
      WebPPictureFree(&p);
    }
}

static void check_import_alpha(void) {
  /* Fully opaque rows on either side of transparent ones still need alpha
   * samples when a picture is imported a few row pairs at a time. */
  uint8_t input[sizeof(rgba)];
  memcpy(input, rgba, sizeof(input));
  for (int y = 0; y < H; ++y)
    if (y < H / 3 || y >= H * 2 / 3)
      for (int x = 0; x < W; ++x) input[4 * (y * W + x) + 3] = 255;
  WebPPicture a, b;
  EXPECT(WebPPictureInit(&a) && WebPPictureInit(&b));
  a.width = b.width = W;
  a.height = b.height = H;
  EXPECT(WebPPictureImportRGBA(&a, input, 4 * W));
  uint8_t *direct = NULL, *converted = NULL;
  const size_t size = WebPEncodeRGBA(input, W, H, 4 * W, 75, &direct);
  for (size_t i = 0; i < sizeof(input); i += 4) {
    uint8_t red = input[i];
    input[i] = input[i + 2];
    input[i + 2] = red;
  }
  EXPECT(WebPPictureImportBGRA(&b, input, 4 * W));
  const size_t other = WebPEncodeBGRA(input, W, H, 4 * W, 75, &converted);
  EXPECT(size && size == other && !memcmp(direct, converted, size));
  WebPFree(direct);
  WebPFree(converted);
  EXPECT(a.a && b.a);
  for (int y = 0; y < H && a.a && b.a; ++y) {
    EXPECT(!memcmp(a.y + y * a.y_stride, b.y + y * b.y_stride, W));
    EXPECT(!memcmp(a.a + y * a.a_stride, b.a + y * b.a_stride, W));
    if (y % 2 == 0) {
      EXPECT(!memcmp(a.u + y / 2 * a.uv_stride, b.u + y / 2 * b.uv_stride, (W + 1) / 2));
      EXPECT(!memcmp(a.v + y / 2 * a.uv_stride, b.v + y / 2 * b.uv_stride, (W + 1) / 2));
    }
  }
  WebPPictureFree(&a);
  WebPPictureFree(&b);
}

static double psnr(const uint8_t *a, const uint8_t *b) {
  double error = 0;
  int n = 0;
  for (int i = 0; i < W * H; ++i)
    for (int c = 0; a[4 * i + 3] && c < 3; ++c, ++n)
      error += (a[4 * i + c] - b[4 * i + c]) * (a[4 * i + c] - b[4 * i + c]);
  return error > 0 ? 10 * log10(255. * 255 * n / error) : 99;
}

static int calls;
static int on_progress(int percent, const WebPPicture *picture) {
  (void)picture;
  ++calls;
  return percent <= 100;
}

static int cancel_once(int percent, const WebPPicture *picture) {
  int *cancelled = (int *)picture->user_data;
  EXPECT(!*cancelled);
  if (percent <= 10 || *cancelled) return 1;
  *cancelled = 1;
  return 0;
}

static void check_cancel(int lossless) {
  WebPConfig config;
  WebPPicture picture;
  WebPMemoryWriter out;
  int cancelled = 0;
  EXPECT(WebPConfigInit(&config) && WebPPictureInit(&picture));
  WebPMemoryWriterInit(&out);
  config.lossless = picture.use_argb = lossless;
  config.autofilter = !lossless;
  picture.width = W;
  picture.height = H;
  picture.writer = WebPMemoryWrite;
  picture.custom_ptr = &out;
  picture.progress_hook = cancel_once;
  picture.user_data = &cancelled;
  EXPECT(WebPPictureImportRGBA(&picture, rgba, 4 * W));
  EXPECT(!WebPEncode(&config, &picture));
  EXPECT(cancelled && picture.error_code == VP8_ENC_ERROR_USER_ABORT);
  EXPECT(!out.size);
  WebPMemoryWriterClear(&out);
  WebPPictureFree(&picture);
}

static int to_file(const uint8_t *data, size_t size, const WebPPicture *picture) {
  return fwrite(data, 1, size, (FILE *)picture->custom_ptr) == size;
}

/* The advanced encoder with statistics. */
static WebPMemoryWriter encode(int lossless, WebPAuxStats *stats) {
  WebPConfig config;
  WebPPicture picture;
  WebPMemoryWriter out;
  WebPMemoryWriterInit(&out);
  EXPECT(WebPConfigPreset(&config, WEBP_PRESET_PHOTO, 82));
  if (lossless) {
    EXPECT(WebPConfigLosslessPreset(&config, 6));
    config.exact = 1;
  } else {
    config.segments = 3;
    config.partitions = 2;
    config.sns_strength = 70;
    config.thread_level = 1;
    config.alpha_filtering = 2;
  }
  EXPECT(WebPValidateConfig(&config));
  EXPECT(WebPPictureInit(&picture));
  picture.width = W;
  picture.height = H;
  picture.use_argb = lossless;
  picture.writer = WebPMemoryWrite;
  picture.custom_ptr = &out;
  picture.stats = stats;
  picture.progress_hook = on_progress;
  EXPECT(WebPPictureImportRGBA(&picture, rgba, 4 * W));
  EXPECT(WebPPictureHasTransparency(&picture));
  EXPECT(WebPEncode(&config, &picture));
  EXPECT(picture.error_code == VP8_ENC_OK);
  WebPPictureFree(&picture);
  return out;
}

/* A download in pieces, with the options and formats of the advanced decoder. */
/* Split each entry in the token partition directory across calls. */
static void split_directory(const uint8_t *data, size_t size, uint8_t *dst, const uint8_t *whole) {
  size_t chunk = 12;
  while (chunk + 8 <= size && memcmp(data + chunk, "VP8 ", 4)) {
    const uint8_t *p = data + chunk + 4;
    const size_t n = p[0] | p[1] << 8 | (size_t)p[2] << 16 | (size_t)p[3] << 24;
    chunk += 8 + n + (n & 1);
  }
  EXPECT(chunk + 18 <= size);
  if (chunk + 18 > size) return;
  const uint8_t *p = data + chunk + 8;
  const size_t first = chunk + 18 + ((p[0] | p[1] << 8 | p[2] << 16) >> 5);
  EXPECT(first + 9 < size);
  if (first + 9 >= size) return;
  memset(dst, 0, sizeof(rgba));
  WebPIDecoder *d = WebPINewRGB(MODE_RGBA, dst, sizeof(rgba), W * 4);
  EXPECT(d != NULL);
  if (!d) return;
  for (size_t i = 0; i <= 9; ++i)
    EXPECT(WebPIUpdate(d, data, first + i) == VP8_STATUS_SUSPENDED);
  EXPECT(WebPIUpdate(d, data, size) == VP8_STATUS_OK);
  EXPECT(!memcmp(dst, whole, sizeof(rgba)));
  WebPIDelete(d);
}

static void decode(const uint8_t *data, size_t size, int lossless) {
  static uint8_t whole[W * H * 4], part[W * H * 4];
  WebPBitstreamFeatures f;
  int width = 0, height = 0;
  EXPECT(WebPGetInfo(data, size, &width, &height) && width == W && height == H);
  EXPECT(WebPGetFeatures(data, size, &f) == VP8_STATUS_OK);
  EXPECT(f.width == W && f.height == H && f.has_alpha && !f.has_animation &&
         f.format == (lossless ? 2 : 1));
  EXPECT(WebPDecodeRGBAInto(data, size, whole, sizeof(whole), 4 * W) == whole);
  EXPECT(psnr(rgba, whole) > (lossless ? 98 : 25));
  if (lossless) EXPECT(!memcmp(whole, rgba, sizeof(rgba)));
  EXPECT(!WebPDecodeRGBAInto(data, size, whole, sizeof(whole) - 1, 4 * W));

  WebPIDecoder *incremental = WebPINewRGB(MODE_RGBA, part, sizeof(part), 4 * W);
  VP8StatusCode status = VP8_STATUS_SUSPENDED;
  int seen = 0;
  for (size_t at = 0; at < size; at += 700) {
    const size_t n = size - at < 700 ? size - at : 700;
    int last_y = 0;
    status = WebPIAppend(incremental, data + at, n);
    EXPECT(status == VP8_STATUS_OK || status == VP8_STATUS_SUSPENDED);
    if (WebPIDecGetRGB(incremental, &last_y, NULL, NULL, NULL)) {
      EXPECT(last_y >= seen);
      seen = last_y;
    }
  }
  EXPECT(status == VP8_STATUS_OK && seen == H);
  EXPECT(!memcmp(part, whole, sizeof(whole)));
  WebPIDelete(incremental);
  if (!lossless) split_directory(data, size, part, whole);

  WebPDecoderConfig config;
  EXPECT(WebPInitDecoderConfig(&config));
  config.options.use_cropping = 1;
  config.options.crop_left = 40;
  config.options.crop_top = 20;
  config.options.crop_width = 100;
  config.options.crop_height = 80;
  config.options.use_threads = 1;
  config.output.colorspace = MODE_BGRA;
  EXPECT(WebPValidateDecoderConfig(&config));
  EXPECT(WebPDecode(data, size, &config) == VP8_STATUS_OK);
  EXPECT(config.output.width == 100 && config.output.height == 80);
  int wrong = 0;
  /* At the edges, the smooth chroma of a crop has no neighbours. */
  for (int y = 1; y < 79; ++y)
    for (int x = 1; x < 99; ++x) {
      const uint8_t *a = config.output.u.RGBA.rgba + y * config.output.u.RGBA.stride + 4 * x;
      const uint8_t *b = whole + 4 * ((y + 20) * W + x + 40);
      wrong += a[0] != b[2] || a[1] != b[1] || a[2] != b[0] || a[3] != b[3];
    }
  EXPECT(!wrong);
  WebPFreeDecBuffer(&config.output);

  EXPECT(WebPInitDecoderConfig(&config));
  config.options.use_scaling = 1;
  config.options.scaled_width = 50; /* the height follows */
  config.output.colorspace = MODE_YUVA;
  EXPECT(WebPDecode(data, size, &config) == VP8_STATUS_OK);
  EXPECT(config.output.width == 50 && config.output.height == 36 && config.output.u.YUVA.a);
  WebPFreeDecBuffer(&config.output);

  uint8_t *u, *v;
  int stride, uv_stride;
  uint8_t *y = WebPDecodeYUV(data, size, &width, &height, &u, &v, &stride, &uv_stride);
  EXPECT(y && u && v && stride >= W && uv_stride >= (W + 1) / 2);
  WebPFree(y);
  EXPECT(!WebPDecodeRGBA(data, size / 2, &width, &height));
  EXPECT(!WebPDecodeRGBA((const uint8_t *)"RIFF....WEBPVP8 ", 16, &width, &height));
}

static void edit(void) {
  WebPPicture a, b, view;
  float result[5];
  EXPECT(WebPPictureInit(&a) && WebPPictureInit(&b) && WebPPictureInit(&view));
  a.width = W;
  a.height = H;
  a.use_argb = 1;
  EXPECT(WebPPictureImportRGBA(&a, rgba, 4 * W));
  EXPECT(WebPPictureCopy(&a, &b));
  EXPECT(WebPPictureDistortion(&a, &b, 0, result) && result[4] > 98);
  EXPECT(WebPPictureView(&a, 8, 8, 64, 48, &view) && WebPPictureIsView(&view));
  EXPECT(view.argb[0] == a.argb[8 * a.argb_stride + 8]);
  WebPPictureFree(&view);
  EXPECT(WebPPictureCrop(&b, 30, 30, 100, 60) && b.width == 100 && b.height == 60);
  EXPECT(WebPPictureRescale(&b, 50, 0) && b.width == 50 && b.height == 30);
  WebPBlendAlpha(&b, 0xffffff);
  EXPECT(!WebPPictureHasTransparency(&b));
  EXPECT(WebPPictureSharpARGBToYUVA(&b) && !b.use_argb && b.y);
  EXPECT(WebPPictureYUVAToARGB(&b) && b.use_argb);
  WebPCleanupTransparentArea(&a);
  EXPECT(WebPPictureARGBToYUVADithered(&a, WEBP_YUV420, .5f) && a.a);
  WebPPictureFree(&a);
  WebPPictureFree(&b);
}

/* Byte-level checks for two rounding steps that are easy to miss. */
static void check_rescale(void) {
  WebPPicture p;
  EXPECT(WebPPictureInit(&p));
  p.width = 2;
  p.height = 1;
  p.use_argb = 1;
  if (!WebPPictureAlloc(&p)) {
    EXPECT(0);
    return;
  }
  p.argb[0] = 0x0b0606edu;
  p.argb[1] = 0x7c828c0fu;
  EXPECT(WebPPictureRescale(&p, 1, 1) && p.argb[0] == 0x44788022u);
  WebPPictureFree(&p);

  EXPECT(WebPPictureInit(&p));
  p.width = 7;
  p.height = 5;
  if (!WebPPictureAlloc(&p)) {
    EXPECT(0);
    return;
  }
  for (int y = 0; y < 5; ++y) {
    for (int x = 0; x < 7; ++x) p.y[y * p.y_stride + x] = (uint8_t)(37 + (7 * y + x) * 39);
  }
  for (int y = 0; y < 3; ++y) {
    memset(p.u + y * p.uv_stride, 128, 4);
    memset(p.v + y * p.uv_stride, 128, 4);
  }
  static const uint8_t expected[3][4] = {{61, 127, 194, 115}, {88, 155, 192, 54},
                                          {115, 182, 124, 59}};
  EXPECT(WebPPictureRescale(&p, 4, 3));
  for (int y = 0; y < 3; ++y) EXPECT(!memcmp(p.y + y * p.y_stride, expected[y], 4));
  WebPPictureFree(&p);
}

int main(void) {
  check_rescale();
  EXPECT(WebPGetEncoderVersion() == 0x010600 && WebPGetDecoderVersion() == 0x010600);
  paint();
  check_import();
  check_import_alpha();
  for (int lossless = 0; lossless < 2; ++lossless) {
    check_cancel(lossless);
    WebPAuxStats stats;
    WebPMemoryWriter out = encode(lossless, &stats);
    EXPECT(out.size > 100 && stats.coded_size == (int)out.size);
    if (out.mem) decode(out.mem, out.size, lossless);
    WebPMemoryWriterClear(&out);
  }
  EXPECT(calls > 6);
  edit();

  /* Through a callback that writes a file. */
  FILE *file = tmpfile();
  if (file) {
    WebPConfig config;
    WebPPicture picture;
    EXPECT(WebPConfigInit(&config) && WebPPictureInit(&picture));
    picture.width = W;
    picture.height = H;
    picture.writer = to_file;
    picture.custom_ptr = file;
    EXPECT(WebPPictureImportRGBX(&picture, rgba, 4 * W) && WebPEncode(&config, &picture));
    WebPPictureFree(&picture);
    EXPECT(ftell(file) > 100);
    fclose(file);
  }

  uint8_t *data = NULL;
  int width, height;
  size_t size = WebPEncodeRGBA(rgba, W, H, 4 * W, 75, &data);
  uint8_t *back = WebPDecodeRGBA(data, size, &width, &height);
  EXPECT(size && back && width == W && height == H);
  WebPFree(back);
  WebPFree(data);
  size = WebPEncodeLosslessBGRA(rgba, W, H, 4 * W, &data);
  back = WebPDecodeBGRA(data, size, &width, &height);
  EXPECT(size && back && !memcmp(back + 4 * 70, rgba + 4 * 70, 4 * 100));
  WebPFree(back);
  WebPFree(data);
  printf("consumer: %s\n", failures ? "FAILED" : "ok");
  return failures != 0;
}
