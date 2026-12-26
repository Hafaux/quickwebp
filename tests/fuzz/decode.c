/* SPDX-License-Identifier: Apache-2.0 */
/* Feeds one file to every decoder: the context decoder with one and several
 * workers, the one-call interface, the incremental interface in small and large
 * steps, and cropping with scaling. Decoders that accept a file must agree on its
 * pixels. Files whose header is damaged go to all of them, too.
 *
 * tests/native/malformed.c runs this on a fixed set of damaged files. With
 * -DQUICKWEBP_FUZZ=ON it is also a libFuzzer target. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <webp/decode.h>
#include <webp/quickwebp.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

#define REQUIRE(ok)                                            \
  do {                                                         \
    if (!(ok)) {                                               \
      fprintf(stderr, "decode.c:%d: %s\n", __LINE__, #ok);     \
      abort();                                                 \
    }                                                          \
  } while (0)

/* Enough for the parallel paths, which start at up to 512 x 512 pixels. */
enum { MOST_PIXELS = 1 << 19 };

static qw_status context_decode(const uint8_t *data, size_t size, int threads, uint8_t **out,
                                int *w, int *h) {
  qw_decoder *d = qw_decoder_new();
  *out = NULL;
  if (!d) return QW_ERR_OUT_OF_MEMORY;
  qw_decoder_set_threads(d, threads);
  REQUIRE(!qw_decoder_set_limits(d, MOST_PIXELS, 1 << 26, 1 << 27));
  const qw_status status = qw_decoder_decode_alloc(d, data, size, out, w, h);
  qw_decoder_free(d);
  return status;
}

/* Returns a copy of the pixels if the decoder has accepted the whole file. */
static uint8_t *incremental(const uint8_t *data, size_t size, size_t step, int update, int w,
                            int h) {
  uint8_t *copy = NULL;
  WebPIDecoder *d = WebPINewRGB(MODE_RGBA, NULL, 0, 0);
  if (!d) return NULL;
  VP8StatusCode status = VP8_STATUS_SUSPENDED;
  int last = 0, before = 0, width, height, stride;
  const uint8_t *rgba = NULL;
  for (size_t at = 0; at < size && status == VP8_STATUS_SUSPENDED; at += step) {
    const size_t n = size - at < step ? size - at : step;
    status = update ? WebPIUpdate(d, data, at + n) : WebPIAppend(d, data + at, n);
    rgba = WebPIDecGetRGB(d, &last, &width, &height, &stride);
    if (rgba) {
      REQUIRE(last >= before && last <= height);
      before = last;
    }
  }
  if (status == VP8_STATUS_OK) {
    REQUIRE(rgba && last == h && width == w && height == h && stride >= 4 * w);
    copy = malloc((size_t)w * h * 4);
    for (int y = 0; copy && y < h; ++y)
      memcpy(copy + (size_t)y * w * 4, rgba + (size_t)y * stride, (size_t)w * 4);
  }
  WebPIDelete(d);
  return copy;
}

static void planar(const uint8_t *data, size_t size, size_t step) {
  WebPIDecoder *d = WebPINewYUVA(NULL, 0, 0, NULL, 0, 0, NULL, 0, 0, NULL, 0, 0);
  if (!d) return;
  VP8StatusCode status = VP8_STATUS_SUSPENDED;
  for (size_t at = 0; at < size && status == VP8_STATUS_SUSPENDED; at += step) {
    int last, width, height, stride, uv_stride, a_stride;
    uint8_t *u, *v, *a;
    status = WebPIAppend(d, data + at, size - at < step ? size - at : step);
    if (WebPIDecGetYUVA(d, &last, &u, &v, &a, &width, &height, &stride, &uv_stride, &a_stride))
      REQUIRE(last >= 0 && last <= height);
  }
  WebPIDelete(d);
}

static void crop_and_scale(const uint8_t *data, size_t size, int w, int h) {
  WebPDecoderConfig c;
  REQUIRE(WebPInitDecoderConfig(&c));
  c.options.use_cropping = 1;
  c.options.crop_left = w / 3 & ~1;
  c.options.crop_top = h / 3 & ~1;
  c.options.crop_width = w - c.options.crop_left;
  c.options.crop_height = h - c.options.crop_top;
  c.options.use_scaling = 1;
  c.options.scaled_width = 1 + w / 2;
  c.options.scaled_height = 1 + h / 3;
  c.options.dithering_strength = c.options.alpha_dithering_strength = 50;
  c.options.flip = 1;
  c.output.colorspace = size & 1 ? MODE_YUVA : MODE_rgbA_4444;
  WebPDecode(data, size, &c);
  WebPFreeDecBuffer(&c.output);
}

typedef struct {
  const uint8_t *image, *alpha; /* chunks, or an image without one */
  size_t size, alpha_size;
  int lossless, bare;
} Found;

/* Finds the image, cut short if the file is, and its alpha plane. */
static int find(const uint8_t *data, size_t size, Found *f) {
  size_t at = size >= 12 && !memcmp(data, "RIFF", 4) ? 12 : 0;
  memset(f, 0, sizeof(*f));
  while (at < size && size - at >= 8) {
    const uint8_t *chunk = data + at;
    const uint32_t bytes = chunk[4] | chunk[5] << 8 | chunk[6] << 16 | (uint32_t)chunk[7] << 24;
    const size_t present = bytes < size - at - 8 ? bytes : size - at - 8;
    f->lossless = !memcmp(chunk, "VP8L", 4);
    if (f->lossless || !memcmp(chunk, "VP8 ", 4)) {
      f->image = chunk + 8;
      f->size = present;
      return 1;
    }
    if (!memcmp(chunk, "ALPH", 4)) {
      f->alpha = chunk + 8;
      f->alpha_size = present;
    } else if (memcmp(chunk, "VP8X", 4) && at <= 12) {
      break;
    }
    if (bytes > size - at - 8) return 0;
    at += 8 + (size_t)bytes + (bytes & 1);
  }
  f->image = data + at;
  f->size = size - at;
  f->bare = 1;
  f->lossless = size > at && data[at] == 0x2f;
  return at <= 12 && size > at;
}

static uint8_t *put_chunk(uint8_t *p, const char *tag, const uint8_t *data, size_t size) {
  memcpy(p, tag, 4);
  for (int i = 0; i < 4; ++i) p[4 + i] = (uint8_t)(size >> 8 * i);
  memcpy(p + 8, data, size);
  p[8 + size] = 0;
  return p + 8 + size + (size & 1);
}

/* A sound file around the image stream and the alpha plane. */
static uint8_t *wrap(const Found *f, int w, int h, size_t *size) {
  uint8_t head[10] = {f->alpha ? 0x10 : 0, 0, 0, 0, (uint8_t)(w - 1), (uint8_t)((w - 1) >> 8), 0,
                      (uint8_t)(h - 1), (uint8_t)((h - 1) >> 8), 0};
  uint8_t *file = malloc(12 + 18 + 9 + f->alpha_size + 9 + f->size);
  if (!file) return NULL;
  memcpy(file, "RIFF\0\0\0\0WEBP", 12);
  uint8_t *p = put_chunk(file + 12, "VP8X", head, 10);
  if (f->alpha) p = put_chunk(p, "ALPH", f->alpha, f->alpha_size);
  p = put_chunk(p, f->lossless ? "VP8L" : "VP8 ", f->image, f->size);
  *size = (size_t)(p - file);
  for (int i = 0; i < 4; ++i) file[4 + i] = (uint8_t)((*size - 8) >> 8 * i);
  return file;
}

/* The interface forgives some damage around the image that the context decoder does not,
 * such as wrong sizes in the headers. It must not forgive more in the image itself. */
static void same_image(Found f, const uint8_t *expected, int w, int h) {
  uint8_t *out;
  int width, height;
  size_t size;
  if (f.lossless) f.alpha = NULL;
  if (!f.alpha) f.alpha_size = 0;
  uint8_t *file = wrap(&f, w, h, &size);
  if (!file) return;
  const qw_status status = context_decode(file, size, 1, &out, &width, &height);
  free(file);
  REQUIRE(!status || status == QW_ERR_LIMIT || status == QW_ERR_OUT_OF_MEMORY);
  if (!status)
    REQUIRE(width == w && height == h && !memcmp(out, expected, (size_t)w * h * 4));
  qw_free(out);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  int w = 0, h = 0, w1 = 0, h1 = 0, w2 = 0, h2 = 0;
  uint8_t *one, *many;
  const qw_status a = context_decode(data, size, 1, &one, &w1, &h1);
  const qw_status b = context_decode(data, size, 4, &many, &w2, &h2);
  REQUIRE(!a == !b);
  if (!a) REQUIRE(w1 == w2 && h1 == h2 && !memcmp(one, many, (size_t)w1 * h1 * 4));
  const int known = WebPGetInfo(data, size, &w, &h);
  Found f;
  const int found = find(data, size, &f);
  if (!known || (size_t)w * h <= MOST_PIXELS) {
    const size_t bytes = (size_t)w * h * 4;
    uint8_t *simple = WebPDecodeRGBA(data, size, &w2, &h2);
    REQUIRE(known || !simple);
    /* The context decoder also reads VP8X without RIFF and a few truncated bare streams. */
    if (!a && known) REQUIRE(simple && w1 == w && h1 == h && w2 == w && h2 == h);
    if (!a && known) REQUIRE(!memcmp(one, simple, bytes));
    if (simple) REQUIRE(found);
    if (a && simple) same_image(f, simple, w, h);
    /* A bare stream does not say how long it is, so it has to come at once. */
    const size_t small = size < 2048 ? 1 + size % 7 : 1 + size / 40;
    const size_t step = found && !f.bare ? (size & 8 ? small : 1 + size / 5) : size;
    /* A separate decoder reads the steps, so a check that only one of them
     * has shows up here. */
    uint8_t *steps = incremental(data, size, step, size & 16, w, h);
    REQUIRE(!simple || steps);
    if (simple) REQUIRE(!memcmp(simple, steps, bytes));
    planar(data, size, step);
    if (known) crop_and_scale(data, size, w, h);
    free(steps);
    WebPFree(simple);
  }
  qw_free(many);
  qw_free(one);
  return 0;
}
