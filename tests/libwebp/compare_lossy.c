/* Cross-check valid VP8 stills against the original libwebp, loaded at run time.
 * Exercise odd pitches, padding, alpha filters, cache policies, mixed
 * scheduling, and caller-owned surfaces. The reference does not use QuickWebP's
 * internals. */
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <webp/quickwebp.h>

#include "api.h"

static Api stock_api;
#define WebPMemoryWriterInit stock_api.WebPMemoryWriterInit
#define WebPMemoryWriterClear stock_api.WebPMemoryWriterClear
#define WebPDecodeRGBAInto stock_api.WebPDecodeRGBAInto

static uint32_t step(uint32_t* state) {
  *state = 1664525u * *state + 1013904223u;
  return *state;
}

static void generate(uint8_t* src, size_t stride, int w, int h, int seed) {
  uint32_t state = 17 + 97 * (uint32_t)seed;
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      uint32_t v = step(&state);
      switch (seed % 10) {
        case 0:
          v |= 0xff000000u;
          break;
        case 1:
          v &= 0xffffffu;
          break;
        case 2:
          v = 0x7f01d1ffu;
          break;
        case 3:
          v = (((x / 8) ^ (y / 5)) & 1) ? v : 0x004613a1;
          break;
        case 4:
          v = (0x329e24d1u * (v >> 30));
          break;
        case 5:
          v = ((x + 2 * y) * 0x070b0d13u);
          break;
        case 6:
          v = (v & 0x00ffffff) | (((x * y) & 255u) << 24);
          break;
        case 7:
          v = (v >> 24) * 0x010101u | 0xff000000u;
          break;
        case 8:
          v = (v & 0x00ffffff) | ((x & 255u) << 24);
          break;
      }
      memcpy(src + stride * y + x * 4, &v, 4);
    }
  }
}

static WebPMemoryWriter stock(const uint8_t* src, int w, int h, int stride,
                              int q, int mode) {
  WebPConfig c;
  WebPPicture pic;
  WebPMemoryWriter wr;
  assert(stock_api.WebPConfigInitInternal(&c, 0, 75, WEBP_ENCODER_ABI_VERSION));
  assert(stock_api.WebPPictureInitInternal(&pic, WEBP_ENCODER_ABI_VERSION));
  c.method = mode % 7;
  c.quality = (float)q;
  if (mode) {
    c.partitions = mode & 3;
    c.filter_type = (mode >> 1) & 1;
    c.filter_strength = mode % 5 ? (mode * 37) % 101 : 0;
    c.alpha_compression = (mode % 6) != 0;
    c.alpha_filtering = mode % 3;
    c.alpha_quality = mode % 9 ? 100 : 70;
    c.segments = 1 + (mode / 4) % 4;
    c.exact = (mode >> 2) & 1;
    c.use_sharp_yuv = mode % 11 == 0;
  }
  pic.width = w;
  pic.height = h;
  WebPMemoryWriterInit(&wr);
  pic.writer = stock_api.WebPMemoryWrite;
  pic.custom_ptr = &wr;
  assert(stock_api.WebPPictureImportRGBA(&pic, src, stride));
  assert(stock_api.WebPEncode(&c, &pic));
  stock_api.WebPPictureFree(&pic);
  return wr;
}

static void check_decode(qw_decoder* dec, const uint8_t* data, size_t size,
                         const uint8_t* ref, int w, int h, int seed) {
  int width, height;
  assert(!qw_get_info(data, size, &width, &height) && width == w &&
         height == h);
  const size_t row = (size_t)w * 4, pitch = row + seed % 13;
  const size_t offset = 1 + seed % 17;
  const size_t capacity = offset + (h - 1) * pitch + row;
  uint8_t* buf = malloc(capacity);
  assert(buf);
  memset(buf, 0x91, capacity);
  uint8_t* out = buf + offset;
  assert(qw_decoder_decode(dec, data, size, out, w + 1, h, pitch) ==
         QW_ERR_INVALID_ARG);
  assert(qw_decoder_decode(dec, data, size, out, w, h, row - 1) ==
         QW_ERR_INVALID_ARG);
  assert(!qw_decoder_decode(dec, data, size, out, w, h, pitch));
  for (size_t i = 0; i < offset; ++i) assert(buf[i] == 0x91);
  for (int y = 0; y < h; ++y) {
    assert(!memcmp(out + pitch * y, ref + row * y, row));
    if (y + 1 < h)
      for (size_t x = row; x < pitch; ++x) assert(out[pitch * y + x] == 0x91);
  }
  free(buf);
}

static void check_case(qw_encoder* enc, qw_decoder* dec, int w, int h, int q,
                       int seed, int extra) {
  const size_t pitch = 4 * w + seed % 11, bytes = (size_t)w * h * 4;
  const size_t offset = 1 + seed % 19, len = offset + pitch * (h - 1) + 4 * w;
  uint8_t* buf = malloc(len);
  uint8_t* copy = malloc(len);
  uint8_t* ref = malloc(bytes);
  uint8_t* tmp = malloc(bytes);
  assert(buf && copy && ref && tmp);
  uint8_t* src = buf + offset;
  memset(buf, 0xef, len);
  generate(src, pitch, w, h, seed);
  memcpy(copy, buf, len);
  WebPMemoryWriter control = stock(src, w, h, (int)pitch, q, 0);
  assert(WebPDecodeRGBAInto(control.mem, control.size, ref, bytes, 4 * w));
  const size_t limits[] = {0, 131072, QW_DEFAULT_CACHE_LIMIT};
  assert(!qw_encoder_set_cache_limit(enc, limits[seed % 3]));
  assert(!qw_decoder_set_cache_limit(dec, limits[(seed + 1) % 3]));
  uint8_t* data = NULL;
  size_t size = 0;
  const int workers[] = {1, 0, 2 + seed % 15};
  for (int i = 0; i < 3; i++) {
    assert(!qw_encoder_set_threads(enc, workers[i]));
    assert(!qw_decoder_set_threads(dec, workers[i]));
    uint8_t* next = NULL;
    size_t n = 0;
    assert(!qw_encoder_encode(enc, src, w, h, pitch, &(qw_encode_options){0, q, 0}, &next, &n));
    if (!i) {
      data = next;
      size = n;
      assert(WebPDecodeRGBAInto(data, size, tmp, bytes, 4 * w));
      assert(!memcmp(ref, tmp, bytes));
      for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
          assert(src[y * pitch + 4 * x + 3] == tmp[4 * (y * w + x) + 3]);
    } else {
      assert(size == n && !memcmp(data, next, n));
      qw_free(next);
    }
    check_decode(dec, data, size, ref, w, h, seed + i);
    check_decode(dec, control.mem, control.size, ref, w, h, seed + i + 1);
  }
  WebPMemoryWriterClear(&control);
  qw_free(data);
  // The compact mode may change RGB. Compare the chosen pixels with an
  // independent decoder, and compare the files across scheduling choices.
  data = NULL;
  for (int i = 0; i < 3; ++i) {
    assert(!qw_encoder_set_threads(enc, workers[i]));
    assert(!qw_decoder_set_threads(dec, workers[i]));
    uint8_t* next = NULL;
    size_t n = 0;
    assert(!qw_encoder_encode(enc, src, w, h, pitch, &(qw_encode_options){0, q, 1}, &next, &n));
    if (!i) {
      data = next;
      size = n;
      assert(WebPDecodeRGBAInto(data, size, ref, bytes, 4 * w));
      for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
          assert(src[y * pitch + 4 * x + 3] == ref[4 * (y * w + x) + 3]);
    } else {
      assert(size == n && !memcmp(data, next, n));
      qw_free(next);
    }
    check_decode(dec, data, size, ref, w, h, seed + i);
  }
  qw_free(data);
  if (extra) {
    control = stock(src, w, h, (int)pitch, q, seed + 1);
    assert(WebPDecodeRGBAInto(control.mem, control.size, ref, bytes, 4 * w));
    check_decode(dec, control.mem, control.size, ref, w, h, seed);
    WebPMemoryWriterClear(&control);
  }
  assert(!memcmp(buf, copy, len));
  free(tmp);
  free(ref);
  free(copy);
  free(buf);
}

// A sample used to choose the ALPH representation can miss a rare value.
// Check every palette bit width, the first unrepresentable count, and a
// single outlier at the end of a packed row with an odd width.
static void check_masks(void) {
  enum { w = 517, h = 257, n = w * h };
  static uint8_t src[n * 4], ref[n * 4];
  uint32_t seed = 0xff4131u;
  qw_encoder* enc = qw_encoder_new();
  qw_decoder* dec = qw_decoder_new();
  assert(enc && dec);
  assert(!qw_decoder_set_threads(dec, 0));
  int filters = 0;
  for (int k = 1; k <= 31; ++k) {
    for (int i = 0; i < n; ++i) {
      uint32_t v = step(&seed) >> 8;
      unsigned a = ((v % k) * 13 + 19) & 255;
      if (k == 18 || k == 19) {
        a = (i & 1) * 255;
        if (k == 19 && i == n - 1) a = 109;
      }
      if (k == 20) a = (i % w * 17 + i / w) & 255;
      // Linear ramps tie in both directions. Vary the row differences
      // so this case specifically favors horizontal prediction.
      if (k == 21) a = ((i / w) * (i / w)) & 255;
      if (k == 22) a = (i % w) & 255;
      if (k == 23) a = v >> 16;
      if (k >= 24) {
        // A sparse feathered edge shifts -3..+4 pixels between rows.
        // The odd width and the strip boundary split some of the runs.
        const int x = (i % w + 2 * w - (i / w) * (k - 27)) % w;
        a = x < 80 ? (unsigned)(x + 1) : 0;
      }
      src[4 * i + 3] = a;
    }
    uint8_t *one = NULL, *many = NULL;
    size_t s, t;
    const int compact = k >= 24;
    const qw_encode_options options = {0, 75, compact};
    assert(!qw_encoder_set_threads(enc, 1));
    assert(!qw_encoder_encode(enc, src, w, h, w * 4, &options, &one, &s));
    assert(!qw_encoder_set_threads(enc, 0));
    assert(!qw_encoder_encode(enc, src, w, h, w * 4, &options, &many, &t));
    assert(s == t && !memcmp(one, many, s));
    assert(s > 38 && !memcmp(one + 30, "ALPH", 4));
    uint32_t bytes;
    memcpy(&bytes, one + 34, 4);
    assert(bytes && bytes <= n + 1);
    if (!compact) filters |= 1 << (one[38] & 15);
    assert(WebPDecodeRGBAInto(one, s, ref, sizeof(ref), 4 * w));
    for (int i = 3; i < 4 * n; i += 4) assert(src[i] == ref[i]);
    check_decode(dec, many, t, ref, w, h, k);
    qw_free(one);
    qw_free(many);
  }
  // Raw, compressed without filtering, horizontal and gradient.
  assert(filters == ((1 << 0) | (1 << 1) | (1 << 5) | (1 << 13)));
  qw_encoder_free(enc);
  qw_decoder_free(dec);
  puts("Verified 31 masks, including rare values, packed row tails and shifted edges.");
}

// A single token partition can share a pipeline worker with the mask.
// Exercise the exact row, block and pixel boundaries, with a different
// stride and worker limit for every reuse of the decoder.
static void check_mask_schedule(void) {
  const int sizes[][2] = {{16, 176}, {16, 177}, {49, 32},  {49, 33},
                          {35, 67},  {72, 72},  {128, 128}, {128, 129}};
  const int workers[] = {2, 1, 0, 3, 16, 2};
  qw_decoder* dec = qw_decoder_new();
  assert(dec);
  for (int i = 0; i < (int)(sizeof(sizes) / sizeof(*sizes)); ++i) {
    const int w = sizes[i][0], h = sizes[i][1];
    const size_t bytes = (size_t)w * h * 4;
    uint8_t* src = malloc(bytes);
    uint8_t* ref = malloc(bytes);
    assert(src && ref);
    generate(src, 4 * w, w, h, i);
    for (int y = 0; y < h; ++y)
      for (int x = 0; x < w; ++x)
        src[(y * w + x) * 4 + 3] = (uint8_t)(x + y * 5);
    for (int mode = 0; mode <= 4; mode += 4) {
      WebPMemoryWriter wr = stock(src, w, h, 4 * w, 75, mode);
      assert(WebPDecodeRGBAInto(wr.mem, wr.size, ref, bytes, 4 * w));
      for (int j = 0; j < (int)(sizeof(workers) / sizeof(*workers)); ++j) {
        assert(!qw_decoder_set_threads(dec, workers[j]));
        check_decode(dec, wr.mem, wr.size, ref, w, h, 7 * i + j);
      }
      WebPMemoryWriterClear(&wr);
    }
    free(ref);
    free(src);
  }
  qw_decoder_free(dec);
  puts("Verified 96 padded decodes across mask scheduling boundaries.");
}

// Low-detail images can finish their filter on the reconstruction worker.
// Check the samples held back across one and two wraps of the 12-row ring.
static void check_filter_overlap(void) {
  enum { w = 513 };
  const int heights[] = {175, 177, 191, 192, 193, 199, 384, 385, 393};
  const int workers[] = {0, 3, 4, 2, 1, 8};
  qw_encoder* enc = qw_encoder_new();
  qw_decoder* dec = qw_decoder_new();
  assert(enc && dec);
  for (int i = 0; i < (int)(sizeof(heights) / sizeof(*heights)); ++i) {
    const int h = heights[i], pitch = 4 * w + 9;
    const size_t bytes = (size_t)w * h * 4;
    uint8_t* src = malloc((size_t)pitch * h);
    uint8_t* ref = malloc(bytes);
    assert(src && ref);
    for (int y = 0; y < h; ++y)
      for (int x = 0; x < w; ++x) {
        uint8_t* p = src + pitch * y + x * 4;
        p[0] = (uint8_t)(x / 8 + y / 3);
        p[1] = (uint8_t)(x / 5 + y / 4);
        p[2] = (uint8_t)(y / 2);
        p[3] = 255;
      }
    if (i & 1) src[pitch * (h - 1) + 4 * (w - 2) + 3] = 11;
    WebPMemoryWriter wr = stock(src, w, h, pitch, 52, 0);
    assert(wr.size * 16 < (size_t)w * h);
    assert(WebPDecodeRGBAInto(wr.mem, wr.size, ref, bytes, 4 * w));
    uint8_t* data = NULL;
    size_t size = 0;
    assert(!qw_encoder_encode(enc, src, w, h, pitch, &(qw_encode_options){0, 52, 0}, &data, &size));
    for (int j = 0; j < (int)(sizeof(workers) / sizeof(*workers)); ++j) {
      assert(!qw_decoder_set_threads(dec, workers[j]));
      check_decode(dec, wr.mem, wr.size, ref, w, h, i + j);
      check_decode(dec, data, size, ref, w, h, i + j);
    }
    qw_free(data);
    WebPMemoryWriterClear(&wr);
    free(ref);
    free(src);
  }
  qw_encoder_free(enc);
  qw_decoder_free(dec);
  puts("Verified 108 padded decodes across filter overlap boundaries.");
}

static void batch(int k) {
  qw_encoder* enc = qw_encoder_new();
  qw_decoder* dec = qw_decoder_new();
  assert(enc && dec);
  uint8_t p[4] = {1, 2, 3, 4};
  uint8_t* data = p;
  size_t size = 4;
  assert(qw_encoder_encode(enc, p, 1, 1, 4, &(qw_encode_options){0, 101, 0}, &data, &size) ==
         QW_ERR_INVALID_ARG);
  assert(!data && !size);
  assert(qw_encoder_encode(enc, p, 1, 1, 3, &(qw_encode_options){0, 75, 0}, &data, &size) ==
         QW_ERR_INVALID_ARG);
  assert(qw_encoder_encode(enc, p, 1, 16384, 4, &(qw_encode_options){0, 75, 0}, &data, &size) ==
         QW_ERR_DIMENSIONS);
  assert(qw_encoder_encode(enc, p, 1, 1, 4, &(qw_encode_options){0, -1, 0}, &data, &size) ==
         QW_ERR_INVALID_ARG);
  const int widths[] = {1,   2,   3,   4,   7,   8,   9,  15,  16,
                        17,  31,  32,  33,  63,  64,  65, 123, 128,
                        129, 255, 256, 257, 353, 401, 512};
  const int count = (int)(sizeof(widths) / sizeof(widths[0]));
  for (int j = 0; j < 110; ++j) {
    const int seed = k * 110 + j;
    int w = widths[seed % count],
        h = widths[((seed * 17) + (seed / count) * 7) % count];
    if (j == 7) {
      w = 16383;
      h = k + 1;
    }
    if (j == 8) {
      h = 16383;
      w = k + 1;
    }
    if (j == 9) {
      w = 387;
      h = 349;
    }
    check_case(enc, dec, w, h, seed % 101, seed, 1);
  }
  qw_encoder_free(enc);
  qw_decoder_free(dec);
}

static void *batch_entry(void *k) {
  batch((int)(size_t)k);
  return NULL;
}

int main(int argc, char** argv) {
  assert(argc > 1);
  load_api(argv[1], &stock_api);
  pthread_t callers[3];
  for (size_t k = 0; k < 3; ++k) assert(!pthread_create(callers + k, NULL, batch_entry, (void *)k));
  for (int k = 0; k < 3; ++k) assert(!pthread_join(callers[k], NULL));
  puts(
      "Verified 1980 lossy encodes and 3300 padded decodes across three "
      "concurrent callers.");
  check_masks();
  check_mask_schedule();
  check_filter_overlap();
  if (argc > 2 && !strcmp(argv[2], "--large")) {
    qw_encoder* enc = qw_encoder_new();
    qw_decoder* dec = qw_decoder_new();
    check_case(enc, dec, 2881, 2049, 99, 8, 0);
    check_case(enc, dec, 4097, 1031, 91, 5, 0);
    qw_encoder_free(enc);
    qw_decoder_free(dec);
    puts("Verified two additional large images.");
  }
  return 0;
}
