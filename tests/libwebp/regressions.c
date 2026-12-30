/* SPDX-License-Identifier: Apache-2.0 */
/* Behavior of the libwebp interface that once was wrong. Needs no reference. */
#include <assert.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <webp/decode.h>
#include <webp/encode.h>

#include "images.h"

/* A view that replaces its source keeps owning the pixels. */
static void view_in_place(const uint8_t *rgba, int w, int h) {
  for (int argb = 0; argb < 2; ++argb) {
    WebPPicture p;
    assert(WebPPictureInit(&p));
    p.use_argb = argb;
    p.width = w;
    p.height = h;
    assert(WebPPictureImportRGBA(&p, rgba, 4 * w));
    const void *block = argb ? p.memory_argb_ : p.memory_;
    assert(block && WebPPictureView(&p, 2, 2, 32, 32, &p) && p.width == 32 && p.height == 32);
    assert(!WebPPictureIsView(&p) && block == (argb ? p.memory_argb_ : p.memory_));
    WebPPictureFree(&p);
  }
}

/* The planes returned for show_compressed are those before the loop filter. */
static void show_compressed(const uint8_t *rgba, int w, int h) {
  WebPConfig c;
  WebPPicture p;
  WebPMemoryWriter file;
  assert(WebPConfigInit(&c) && WebPPictureInit(&p));
  c.quality = 30;
  c.show_compressed = 1;
  p.use_argb = 1;
  p.width = w;
  p.height = h;
  assert(WebPPictureImportRGBA(&p, rgba, 4 * w));
  WebPMemoryWriterInit(&file);
  p.writer = WebPMemoryWrite;
  p.custom_ptr = &file;
  assert(WebPEncode(&c, &p));
  int same[2] = {1, 1};
  for (int bypass = 0; bypass < 2; ++bypass) {
    WebPDecoderConfig d;
    assert(WebPInitDecoderConfig(&d));
    d.options.bypass_filtering = bypass;
    d.output.colorspace = MODE_YUV;
    assert(WebPDecode(file.mem, file.size, &d) == VP8_STATUS_OK);
    const WebPYUVABuffer *q = &d.output.u.YUVA;
    for (int y = 0; y < h; ++y)
      same[bypass] &= !memcmp(p.y + y * p.y_stride, q->y + y * q->y_stride, w);
    for (int y = 0; y < (h + 1) / 2; ++y)
      same[bypass] &= !memcmp(p.u + y * p.uv_stride, q->u + y * q->u_stride, (w + 1) / 2) &&
                      !memcmp(p.v + y * p.uv_stride, q->v + y * q->v_stride, (w + 1) / 2);
    WebPFreeDecBuffer(&d.output);
  }
  assert(!same[0] && same[1]);
  WebPMemoryWriterClear(&file);
  WebPPictureFree(&p);
}

static void plane_distortion(void) {
  const uint8_t a[4] = {1, 2, 3, 4};
  float sum, result;
  assert(WebPPlaneDistortion(a, 2, a, 2, 2, 2, 1, 0, &sum, &result) && sum == 0);
  assert(!WebPPlaneDistortion(a, 2, a, 2, 2, 2, 0, 0, &sum, &result));
  assert(!WebPPlaneDistortion(a, 1, a, 2, 2, 2, 1, 0, &sum, &result));
  assert(!WebPPlaneDistortion(a, SIZE_MAX, a, SIZE_MAX, 2, 1, 1, 0, &sum, &result));
  assert(!WebPPlaneDistortion(a, 2, a, 2, 2, 2, SIZE_MAX / 2 + 1, 0, &sum, &result));
}

static void picture_checks(void) {
  uint32_t argb[64] = {0};
  float result[5];
  WebPPicture p, view;
  assert(WebPPictureInit(&p));
  p.use_argb = 1;
  p.argb = argb;
  p.width = p.height = p.argb_stride = 8;
  assert(WebPPictureDistortion(&p, &p, 0, result) && result[4] == 99);
  p.argb_stride = 4;
  assert(!WebPPictureDistortion(&p, &p, 0, result));
  p.argb_stride = INT_MAX;
  assert(!WebPPictureDistortion(&p, &p, 0, result));
  p.argb_stride = 8;
  p.width = p.height = 0;
  assert(!WebPPictureDistortion(&p, &p, 0, result));
  p.width = -4;
  p.height = 4;
  assert(!WebPPictureDistortion(&p, &p, 0, result));
  p.width = INT_MIN;
  assert(!WebPPictureView(&p, 1, 0, 1, 1, &view));
}

/* A negative stride: the rows are stored from the bottom to the top. */
static void upside_down(void) {
  uint32_t down[8 * 8], up[8 * 8], other[8 * 8];
  float a[5], b[5];
  WebPPicture p, q;
  assert(WebPPictureInit(&p) && WebPPictureInit(&q));
  for (int i = 0; i < 64; ++i) {
    down[i] = 0xff000000u | (uint32_t)(i * 0x030507);
    other[i] = down[i] ^ (uint32_t)(i & 3);
    up[8 * (7 - i / 8) + i % 8] = down[i];
  }
  p.use_argb = q.use_argb = 1;
  p.width = p.height = q.width = q.height = 8;
  p.argb = down;
  q.argb = other;
  p.argb_stride = q.argb_stride = 8;
  for (int type = 0; type < 3; ++type) {
    p.argb = down;
    p.argb_stride = 8;
    assert(WebPPictureDistortion(&p, &q, type, a));
    p.argb = up + 7 * 8;
    p.argb_stride = -8;
    assert(WebPPictureDistortion(&p, &q, type, b) && !memcmp(a, b, sizeof(a)));
  }
  p.argb_stride = -7;
  assert(!WebPPictureDistortion(&p, &q, 0, b));
  p.argb_stride = INT_MIN;
  assert(!WebPPictureDistortion(&p, &q, 0, b));
}

/* The data is checked with and without a configuration. */
static void incremental_start(void) {
  static const uint8_t bad[32] = "RIFF\x18\0\0\0WEBPVP8 ";
  WebPDecoderConfig c;
  assert(WebPInitDecoderConfig(&c));
  assert(!WebPIDecode(bad, sizeof(bad), NULL) && !WebPIDecode(bad, sizeof(bad), &c));
  WebPIDecoder *d = WebPIDecode(NULL, 0, NULL);
  assert(d);
  WebPIDelete(d);
}

static uint8_t *encode(const uint8_t *rgba, int w, int h, int lossless, int alpha_quality,
                       WebPMemoryWriter *file) {
  WebPConfig c;
  WebPPicture p;
  assert(WebPConfigInit(&c) && WebPPictureInit(&p));
  c.lossless = lossless;
  c.alpha_quality = alpha_quality;
  p.use_argb = lossless;
  p.width = w;
  p.height = h;
  WebPMemoryWriterInit(file);
  p.writer = WebPMemoryWrite;
  p.custom_ptr = file;
  assert(WebPPictureImportRGBA(&p, rgba, 4 * w) && WebPEncode(&c, &p));
  WebPPictureFree(&p);
  return file->mem;
}

/* MODE_YUV leaves an alpha pointer in the buffer alone. */
static void unused_alpha(const uint8_t *rgba, int w, int h) {
  const size_t n = (size_t)w * h;
  uint8_t *planes = malloc(4 * n);
  assert(planes);
  for (int k = 0; k < 8; ++k) {
    WebPMemoryWriter file;
    WebPDecoderConfig c;
    encode(rgba, w, h, k & 1, 100, &file);
    assert(WebPInitDecoderConfig(&c));
    c.options.flip = k >> 1 & 1;
    c.options.use_scaling = k >> 2;
    c.options.scaled_width = w / 2;
    c.options.scaled_height = h / 2;
    c.output.colorspace = MODE_YUV;
    c.output.is_external_memory = 1;
    c.output.u.YUVA = (WebPYUVABuffer){planes, planes + n, planes + 2 * n, planes + 3 * n,
                                       w, w, w, w, n, n, n, 0};
    memset(planes, 77, 4 * n);
    assert(WebPDecode(file.mem, file.size, &c) == VP8_STATUS_OK);
    for (size_t i = 0; i < n; ++i) assert(planes[3 * n + i] == 77);
    assert(c.output.u.YUVA.y == planes && c.output.u.YUVA.y_stride == w);
    WebPMemoryWriterClear(&file);
  }
  free(planes);
}

static void same_rows(const WebPDecBuffer *part, const WebPDecBuffer *whole, const uint8_t *p,
                      int stride, int bytes, int rows) {
  for (int y = 0; y < rows; ++y) {
    const uint8_t *row = p + (ptrdiff_t)y * stride;
    assert(!memcmp(row, whole->private_memory + (row - part->private_memory), bytes));
  }
}

/* Rows reported while a file arrives are final, in every mode. */
static void early_rows(const uint8_t *rgba, int w, int h) {
  for (int k = 0; k < 16 * MODE_LAST; ++k) {
    const int mode = k / 16, lossless = k & 1;
    WebPMemoryWriter file;
    WebPDecoderConfig part, whole;
    encode(rgba, w, h, lossless, 100, &file);
    assert(WebPInitDecoderConfig(&part) && WebPInitDecoderConfig(&whole));
    WebPDecoderOptions *o = &part.options;
    o->flip = k >> 1 & 1;
    o->use_cropping = k >> 2 & 1;
    o->crop_left = 4;
    o->crop_top = 6;
    o->crop_width = w - 7;
    o->crop_height = h - 9;
    o->use_scaling = k >> 3 & 1;
    o->scaled_width = w + 20 * (mode & 1 ? 1 : -1);
    o->scaled_height = h + 21 * (mode & 1 ? 1 : -1);
    whole.options = *o;
    part.output.colorspace = whole.output.colorspace = mode;
    assert(WebPDecode(file.mem, file.size, &whole) == VP8_STATUS_OK);
    WebPIDecoder *d = WebPIDecode(NULL, 0, &part);
    assert(d);
    const size_t step = file.size / 60 + 1;
    int early = 0, last = 0;
    for (size_t at = 0; at < file.size; at += step) {
      const size_t n = file.size - at < step ? file.size - at : step;
      const VP8StatusCode status = WebPIAppend(d, file.mem + at, n);
      assert(status == VP8_STATUS_OK || status == VP8_STATUS_SUSPENDED);
      int width, height, stride, uv_stride, a_stride;
      uint8_t *u, *v, *a;
      last = 0;
      if (mode < MODE_YUV) {
        const uint8_t *p = WebPIDecGetRGB(d, &last, &width, &height, &stride);
        const int bytes = whole.output.u.RGBA.stride;
        if (p) same_rows(&part.output, &whole.output, p, stride, bytes, last);
      } else {
        const uint8_t *p = WebPIDecGetYUVA(d, &last, &u, &v, &a, &width, &height, &stride,
                                           &uv_stride, &a_stride);
        if (p) {
          same_rows(&part.output, &whole.output, p, stride, width, last);
          same_rows(&part.output, &whole.output, u, uv_stride, (width + 1) / 2, (last + 1) / 2);
          same_rows(&part.output, &whole.output, v, uv_stride, (width + 1) / 2, (last + 1) / 2);
          if (a) same_rows(&part.output, &whole.output, a, a_stride, width, last);
        }
      }
      early += last > 0 && last < whole.output.height;
    }
    assert(early > 0 && last == whole.output.height);
    WebPIDelete(d);
    if (mode < MODE_YUV) assert(part.output.u.RGBA.rgba == part.output.private_memory);
    else assert(part.output.u.YUVA.y == part.output.private_memory);
    WebPFreeDecBuffer(&part.output);
    WebPFreeDecBuffer(&whole.output);
    WebPMemoryWriterClear(&file);
  }
}

/* Alpha dithering is for planes whose levels the encoder has reduced. */
static void exact_alpha(void) {
  enum { N = 64 };
  static uint8_t rgba[N * N * 4];
  for (int i = 0; i < N * N; ++i) {
    rgba[4 * i] = rgba[4 * i + 1] = rgba[4 * i + 2] = 100;
    rgba[4 * i + 3] = (i % N ^ i / N) & 1 ? 64 + i / N : 192;
  }
  for (int reduced = 0; reduced < 2; ++reduced) {
    WebPMemoryWriter file;
    encode(rgba, N, N, 0, reduced ? 20 : 100, &file);
    uint8_t *alpha[2];
    WebPDecoderConfig c[2];
    for (int i = 0; i < 2; ++i) {
      assert(WebPInitDecoderConfig(&c[i]));
      c[i].options.alpha_dithering_strength = 100 * i;
      c[i].output.colorspace = MODE_YUVA;
      assert(WebPDecode(file.mem, file.size, &c[i]) == VP8_STATUS_OK);
      alpha[i] = c[i].output.u.YUVA.a;
    }
    assert(!memcmp(alpha[0], alpha[1], N * N) == !reduced);
    if (!reduced)
      for (int i = 0; i < N * N; ++i) assert(alpha[0][i] == rgba[4 * i + 3]);
    WebPFreeDecBuffer(&c[0].output);
    WebPFreeDecBuffer(&c[1].output);
    WebPMemoryWriterClear(&file);
  }
}

/* One color stays that color at any ratio. libwebp 1.6 overflows in these cases. */
static void scale_constant(void) {
  static const int sizes[][4] = {{1, 1, 2, 2},       {1, 1, 1, 2},       {1, 4, 1, 6},
                                 {5000, 4000, 1, 1}, {8192, 4096, 1, 1}, {16383, 2100, 3, 2},
                                 {1, 16383, 2, 1},   {9000, 9000, 5, 1}};
  static const uint8_t color[4] = {255, 136, 51, 255};
  for (size_t k = 0; k < 2 * sizeof(sizes) / sizeof(*sizes); ++k) {
    const int *s = sizes[k / 2], n = s[0] * s[1];
    uint8_t *rgba = malloc((size_t)n * 4);
    assert(rgba);
    for (int i = 0; i < n; ++i) memcpy(rgba + 4 * (size_t)i, color, 4);
    WebPMemoryWriter file;
    WebPDecoderConfig c;
    encode(rgba, s[0], s[1], k & 1, 100, &file);
    assert(WebPInitDecoderConfig(&c));
    c.options.use_scaling = 1;
    c.options.scaled_width = s[2];
    c.options.scaled_height = s[3];
    c.output.colorspace = MODE_RGBA;
    assert(WebPDecode(file.mem, file.size, &c) == VP8_STATUS_OK);
    const int slack = k & 1 ? 0 : 4; /* lossy color */
    for (int i = 0; i < 4 * s[2] * s[3]; ++i)
      assert(abs(c.output.private_memory[i] - color[i % 4]) <= slack);
    WebPFreeDecBuffer(&c.output);
    WebPMemoryWriterClear(&file);
    free(rgba);
  }
}

/* Premultiplied output modes keep scaled color when a plane is one sample wide
 * and grows in height, where libwebp 1.6's zero fy_scale turns it black. */
static void scale_premultiplied(void) {
  static const uint8_t rgba[8] = {255, 255, 255, 61, 255, 255, 255, 200};
  static const uint8_t alpha_rows[3] = {61, 131, 200}; /* midpoint rounds up */
  static const int modes[] = {MODE_rgbA, MODE_bgrA, MODE_Argb, MODE_rgbA_4444};
  for (size_t m = 0; m < sizeof(modes) / sizeof(*modes); ++m) {
    WebPMemoryWriter file;
    WebPDecoderConfig c;
    encode(rgba, 1, 2, 1, 100, &file);
    assert(WebPInitDecoderConfig(&c));
    c.options.use_scaling = 1;
    c.options.scaled_width = 2;
    c.options.scaled_height = 3;
    c.output.colorspace = modes[m];
    assert(WebPDecode(file.mem, file.size, &c) == VP8_STATUS_OK);
    const int bytes = modes[m] == MODE_rgbA_4444 ? 2 : 4;
    for (int y = 0; y < 3; ++y) {
      const uint8_t a = alpha_rows[y];
      const uint8_t packed = (uint8_t)((a >> 4) * 0x11);
      for (int x = 0; x < 2; ++x) {
        const uint8_t *p = c.output.u.RGBA.rgba + y * c.output.u.RGBA.stride + x * bytes;
        for (int k = 0; k < bytes; ++k)
          assert(p[k] == (modes[m] == MODE_rgbA_4444 ? packed : a));
      }
    }
    WebPFreeDecBuffer(&c.output);
    WebPMemoryWriterClear(&file);
  }
}

/* Validation and decoding agree on crops at odd positions. */
static void odd_crop(const uint8_t *rgba, int w, int h) {
  for (int lossless = 0; lossless < 2; ++lossless) {
    WebPMemoryWriter file;
    WebPDecoderConfig c;
    encode(rgba, w, h, lossless, 100, &file);
    assert(WebPInitDecoderConfig(&c));
    assert(WebPGetFeatures(file.mem, file.size, &c.input) == VP8_STATUS_OK);
    c.options.use_cropping = 1;
    c.options.crop_left = 1;
    c.options.crop_width = w;
    c.options.crop_height = h;
    const int valid = WebPValidateDecoderConfig(&c);
    assert(valid == !lossless);
    assert((WebPDecode(file.mem, file.size, &c) == VP8_STATUS_OK) == valid);
    WebPFreeDecBuffer(&c.output);
    WebPMemoryWriterClear(&file);
  }
}

/* The statistics agree with the map of each block, and with an image of which one
 * half is flat and the other noise. */
static void statistics(void) {
  enum { W = 256, H = 256, BLOCKS = 256 };
  uint8_t *rgba = make_image(NOISE, W, H);
  assert(rgba);
  for (int y = 0; y < H; ++y)
    for (int x = 0; x < W; ++x) {
      rgba[4 * (y * W + x) + 3] = 255;
      if (y < H / 2) memset(rgba + 4 * (y * W + x), 128, 3);
    }
  for (int type = 1; type <= 3; ++type) {
    uint8_t map[BLOCKS];
    WebPAuxStats s;
    WebPConfig c;
    WebPPicture p;
    WebPMemoryWriter file;
    assert(WebPConfigInit(&c) && WebPPictureInit(&p));
    c.quality = 90;
    c.sns_strength = 100;
    p.width = W;
    p.height = H;
    p.stats = &s;
    p.extra_info = map;
    p.extra_info_type = type;
    assert(WebPPictureImportRGBA(&p, rgba, 4 * W));
    WebPMemoryWriterInit(&file);
    p.writer = WebPMemoryWrite;
    p.custom_ptr = &file;
    assert(WebPEncode(&c, &p));
    int count[256] = {0};
    for (int i = 0; i < BLOCKS; ++i) ++count[map[i]];
    if (type == 1) assert(count[0] == s.block_count[0] && count[1] == s.block_count[1]);
    if (type == 2)
      for (int i = 0; i < 4; ++i) assert(count[i] == s.segment_size[i]);
    if (type == 3)
      for (int i = 0; i < BLOCKS; ++i) {
        int known = 0;
        for (int k = 0; k < 4; ++k) known |= s.segment_size[k] && map[i] == s.segment_quant[k];
        assert(known);
      }
    assert(s.block_count[0] + s.block_count[1] == BLOCKS);
    /* Flat blocks have nothing to code. Only those at the edges may differ. */
    assert(s.block_count[2] >= BLOCKS / 2 - 32 && s.block_count[2] <= BLOCKS / 2);
    assert(s.coded_size == (int)file.size);
    WebPPictureFree(&p);
    WebPMemoryWriterClear(&file);
  }
  free(rgba);
}

/* Alpha changes what the fields for lossless images say, and nothing about the color. */
static void alpha_statistics(void) {
  enum { W = 160, H = 96 };
  uint8_t *rgba = make_image(PHOTO, W, H);
  WebPAuxStats s[3];
  assert(rgba);
  for (int i = 0; i < W * H; ++i) rgba[4 * i + 3] = 254;
  for (int kind = 0; kind < 3; ++kind) { /* opaque, raw alpha, compressed alpha */
    WebPConfig c;
    WebPPicture p;
    assert(WebPConfigInit(&c) && WebPPictureInit(&p));
    c.alpha_compression = kind == 2;
    c.exact = 1;
    p.width = W;
    p.height = H;
    p.stats = s + kind;
    assert(WebPPictureImportRGBA(&p, rgba, 4 * W) && p.a);
    for (int i = 0; i < W * H; ++i)
      p.a[i / W * p.a_stride + i % W] = (uint8_t)(kind ? 255 - i % W : 255);
    assert(WebPEncode(&c, &p));
    WebPPictureFree(&p);
    assert(s[kind].header_bytes[0] > 0 && s[kind].header_bytes[0] < 200);
    assert(s[kind].header_bytes[1] > 0 && s[kind].header_bytes[1] < 60 * 24);
    assert(!memcmp(s[kind].header_bytes, s[0].header_bytes, sizeof(s->header_bytes)));
    assert(!memcmp(s[kind].residual_bytes, s[0].residual_bytes, sizeof(s->residual_bytes)));
  }
  assert(!s[0].alpha_data_size && !s[0].lossless_size);
  assert(s[1].alpha_data_size == W * H + 1 && !s[1].lossless_size && !s[1].lossless_data_size);
  assert(s[2].alpha_data_size > 1 && s[2].lossless_size == s[2].alpha_data_size - 1);
  assert(s[2].lossless_hdr_size > 0 && s[2].lossless_data_size >= 0 &&
         s[2].lossless_hdr_size + s[2].lossless_data_size == s[2].lossless_size);
  free(rgba);
}

/* Counts the blocks whose segment none of the eight around them has. */
static int lonely_blocks(const uint8_t *rgba, int w, int h, int preprocessing) {
  const int cols = (w + 15) / 16, rows = (h + 15) / 16;
  uint8_t *map = malloc((size_t)cols * rows);
  WebPConfig c;
  WebPPicture p;
  assert(map && WebPConfigInit(&c) && WebPPictureInit(&p));
  c.quality = 90;
  c.sns_strength = 100;
  c.preprocessing = preprocessing;
  p.width = w;
  p.height = h;
  p.extra_info = map;
  p.extra_info_type = 2;
  assert(WebPPictureImportRGBA(&p, rgba, 4 * w) && WebPEncode(&c, &p));
  WebPPictureFree(&p);
  int lonely = 0;
  for (int y = 1; y + 1 < rows; ++y)
    for (int x = 1; x + 1 < cols; ++x) {
      int same = -1;
      for (int i = 0; i < 9; ++i)
        same += map[(y + i / 3 - 1) * cols + x + i % 3 - 1] == map[y * cols + x];
      lonely += !same;
    }
  free(map);
  return lonely;
}

static void smooth_segments(void) {
  enum { W = 512, H = 512 };
  uint8_t *rgba = make_image(NOISE, W, H);
  assert(rgba);
  /* Noise in one of nine blocks. */
  for (int i = 0; i < W * H; ++i) {
    if (i % W / 16 % 3 != 1 || i / W / 16 % 3 != 1) memset(rgba + 4 * i, (i % W + i / W) / 8, 3);
    rgba[4 * i + 3] = 255;
  }
  assert(lonely_blocks(rgba, W, H, 0) >= 50 && !lonely_blocks(rgba, W, H, 1));
  free(rgba);
}

/* Exercise both the vector and tail pixels of a padded, bottom-up picture. */
static void hidden_rgb(void) {
  enum { W = 7, H = 5, STRIDE = 9 };
  uint32_t src[STRIDE * H] = {0};
  for (int i = 0; i < W * H; ++i) {
    uint32_t alpha = i % 3 == 0 ? 0 : i % 3 == 1 ? 1 : 255;
    src[(H - 1 - i / W) * STRIDE + i % W] = (alpha << 24) | (i + 1) * 0x020503u;
  }
  for (int exact = 0; exact <= 1; ++exact) {
    WebPConfig c;
    WebPPicture p;
    WebPMemoryWriter file;
    assert(WebPConfigInit(&c) && WebPPictureInit(&p));
    c.lossless = 1;
    c.exact = exact;
    p.use_argb = 1;
    p.width = W;
    p.height = H;
    p.argb = src + (H - 1) * STRIDE;
    p.argb_stride = -STRIDE;
    WebPMemoryWriterInit(&file);
    p.writer = WebPMemoryWrite;
    p.custom_ptr = &file;
    assert(WebPEncode(&c, &p));
    int w, h;
    uint8_t *out = WebPDecodeBGRA(file.mem, file.size, &w, &h);
    assert(out && w == W && h == H);
    for (int i = 0; i < W * H; ++i) {
      uint32_t expected = src[(H - 1 - i / W) * STRIDE + i % W];
      if (!exact && !(expected >> 24)) expected = 0;
      assert(!memcmp(out + 4 * i, &expected, 4));
    }
    WebPFree(out);
    WebPMemoryWriterClear(&file);
    WebPPictureFree(&p);
  }
}

/* `exact` keeps hidden colors also when visible ones may change. */
static void exact_near_lossless(void) {
  enum { W = 128, H = 128 };
  uint8_t *rgba = make_image(PHOTO, W, H);
  assert(rgba);
  for (int i = 0; i < W * H; ++i)
    if (i % W < W / 4) rgba[4 * i + 3] = 0;
  int changed = 0;
  for (int level = 0; level < 100; level += 20) {
    WebPConfig c;
    WebPPicture p;
    WebPMemoryWriter file;
    int w, h;
    assert(WebPConfigInit(&c) && WebPPictureInit(&p));
    c.lossless = c.exact = 1;
    c.near_lossless = level;
    p.use_argb = 1;
    p.width = W;
    p.height = H;
    WebPMemoryWriterInit(&file);
    p.writer = WebPMemoryWrite;
    p.custom_ptr = &file;
    assert(WebPPictureImportRGBA(&p, rgba, 4 * W) && WebPEncode(&c, &p));
    uint8_t *out = WebPDecodeRGBA(file.mem, file.size, &w, &h);
    assert(out);
    for (int i = 0; i < W * H; ++i) {
      const int differs = memcmp(out + 4 * i, rgba + 4 * i, 4) != 0;
      assert(rgba[4 * i + 3] || !differs);
      changed += differs;
    }
    WebPFree(out);
    WebPMemoryWriterClear(&file);
    WebPPictureFree(&p);
  }
  assert(changed); /* or this tests nothing */
  free(rgba);
}

/* The size that keeps the aspect ratio does not matter if both sides are given. */
static void extreme_scale(void) {
  for (int argb = 0; argb < 2; ++argb) {
    WebPPicture p;
    assert(WebPPictureInit(&p));
    p.use_argb = argb;
    p.width = 1;
    p.height = 16383;
    assert(WebPPictureAlloc(&p));
    if (argb) {
      memset(p.argb, 90, 4 * (size_t)p.argb_stride * p.height);
    } else {
      memset(p.y, 90, (size_t)p.y_stride * p.height);
      memset(p.u, 90, (size_t)p.uv_stride * ((p.height + 1) / 2));
      memset(p.v, 90, (size_t)p.uv_stride * ((p.height + 1) / 2));
    }
    assert(WebPPictureRescale(&p, 131081, 1) && p.width == 131081 && p.height == 1);
    WebPPictureFree(&p);
  }
}

typedef struct {
  uint8_t *data[4];
  int stride[4], width[4], height[4];
} Room;

/* Memory for an output of this size, full of a value that is not in it by accident. */
static Room make_room(WebPDecBuffer *b, int w, int h, int extra) {
  static const int bytes[MODE_YUV] = {3, 4, 3, 4, 4, 2, 2, 4, 4, 4, 2};
  Room r = {{NULL}, {0}, {0}, {0}};
  const int packed = b->colorspace < MODE_YUV;
  for (int i = 0; i < (packed ? 1 : b->colorspace == MODE_YUVA ? 4 : 3); ++i) {
    const int half = i == 1 || i == 2;
    r.width[i] = packed ? w * bytes[b->colorspace] : half ? (w + 1) / 2 : w;
    r.height[i] = half ? (h + 1) / 2 : h;
    r.stride[i] = r.width[i] + extra;
    r.data[i] = malloc((size_t)r.stride[i] * r.height[i]);
    assert(r.data[i]);
    memset(r.data[i], 0xa5, (size_t)r.stride[i] * r.height[i]);
  }
  b->is_external_memory = 1;
  if (packed) {
    b->u.RGBA = (WebPRGBABuffer){r.data[0], r.stride[0], (size_t)r.stride[0] * h};
  } else {
    b->u.YUVA = (WebPYUVABuffer){r.data[0], r.data[1], r.data[2], r.data[3], r.stride[0],
                                 r.stride[1], r.stride[2], r.stride[3],
                                 (size_t)r.stride[0] * r.height[0],
                                 (size_t)r.stride[1] * r.height[1],
                                 (size_t)r.stride[2] * r.height[2],
                                 (size_t)r.stride[3] * r.height[3]};
  }
  return r;
}

/* The caller may move the output between calls. It can only copy the rows that it was told of,
 * so nothing else may be in the old memory. */
static void moving_output(const uint8_t *rgba, int w, int h) {
  for (int k = 0; k < 8 * MODE_LAST; ++k) {
    const int mode = k / 8, lossless = k & 1;
    WebPMemoryWriter file;
    WebPDecoderConfig part, whole;
    encode(rgba, w, h, lossless, 100, &file);
    assert(WebPInitDecoderConfig(&part) && WebPInitDecoderConfig(&whole));
    part.options.use_scaling = k >> 1 & 1;
    part.options.scaled_width = k >> 2 & 1 ? w + 21 : w - 30;
    part.options.scaled_height = k >> 2 & 1 ? 2 * h + 3 : h - 20;
    whole.options = part.options;
    whole.output.colorspace = part.output.colorspace = mode;
    const int to_w = part.options.use_scaling ? part.options.scaled_width : w;
    const int to_h = part.options.use_scaling ? part.options.scaled_height : h;
    const Room expected = make_room(&whole.output, to_w, to_h, 0);
    Room now = make_room(&part.output, to_w, to_h, 3);
    assert(WebPDecode(file.mem, file.size, &whole) == VP8_STATUS_OK);
    WebPIDecoder *d = WebPIDecode(NULL, 0, &part);
    assert(d);
    const size_t step = file.size / 90 + 1;
    int rows = 0, moves = 0;
    for (size_t at = 0; at < file.size; at += step) {
      const size_t n = file.size - at < step ? file.size - at : step;
      const VP8StatusCode status = WebPIAppend(d, file.mem + at, n);
      assert(status == VP8_STATUS_OK || status == VP8_STATUS_SUSPENDED);
      int last = 0;
      WebPIDecodedArea(d, NULL, NULL, NULL, &last);
      if (last == rows || last == to_h) continue;
      rows = last;
      const Room next = make_room(&part.output, to_w, to_h, 3 + ++moves % 5);
      for (int i = 0; i < 4 && now.data[i]; ++i) {
        const int ready = i == 1 || i == 2 ? (last + 1) / 2 : last;
        for (int y = 0; y < ready; ++y)
          memcpy(next.data[i] + y * next.stride[i], now.data[i] + y * now.stride[i], now.width[i]);
        free(now.data[i]);
      }
      now = next;
    }
    assert(moves > 3);
    for (int i = 0; i < 4 && now.data[i]; ++i) {
      for (int y = 0; y < now.height[i]; ++y)
        assert(!memcmp(now.data[i] + y * now.stride[i], expected.data[i] + y * expected.stride[i],
                       now.width[i]));
      free(now.data[i]);
      free(expected.data[i]);
    }
    WebPIDelete(d);
    WebPMemoryWriterClear(&file);
  }
}

/* 255 times this width does not fit 32 bits, so the sums would wrap around. */
static void widest_scale(void) {
  WebPPicture p;
  assert(WebPPictureInit(&p));
  p.use_argb = 1;
  p.width = 2;
  p.height = 1;
  assert(WebPPictureAlloc(&p));
  p.argb[0] = 0xff204060;
  p.argb[1] = 0xff80a0c0;
  assert(!WebPPictureRescale(&p, 20000000, 1) && p.width == 2);
  const int most = (int)(UINT32_MAX / 255);
  assert(WebPPictureRescale(&p, most, 1) && p.width == most);
  assert(p.argb[0] == 0xff204060 && p.argb[most - 1] == 0xff80a0c0);
  WebPPictureFree(&p);
}

/* Patterns that repeat at some distance cost little more than one copy, also as alpha. */
static void textures(void) {
  enum { N = 512 };
  uint8_t tile[41][37][4];
  uint8_t *rgba = malloc(4 * N * N);
  assert(rgba);
  for (int kind = 0; kind < 4; ++kind) { /* two levels, all colors, and both as alpha */
    for (int i = 0; i < 41 * 37; ++i)
      for (int c = 0; c < 4; ++c) {
        const uint8_t v = (uint8_t)(test_random() >> 9);
        tile[i / 37][i % 37][c] = c == 3 && kind < 2 ? 255 : kind & 1 ? v : v & 1 ? 255 : 0;
      }
    for (int y = 0; y < N; ++y)
      for (int x = 0; x < N; ++x) {
        /* Every row of tiles is shifted, like bricks. */
        const uint8_t *q = tile[y % 41][(x + y / 41 * 17) % 37];
        const uint8_t hidden[4] = {90, 90, 90, q[3]};
        memcpy(rgba + 4 * (y * N + x), kind < 2 ? q : hidden, 4);
      }
    for (int method = 0; method <= 6; method += 2) {
      WebPConfig c;
      WebPPicture p;
      WebPMemoryWriter file;
      WebPAuxStats s;
      assert(WebPConfigInit(&c) && WebPPictureInit(&p));
      c.lossless = kind < 2;
      c.method = method;
      p.use_argb = 1;
      p.width = p.height = N;
      p.stats = &s;
      WebPMemoryWriterInit(&file);
      p.writer = WebPMemoryWrite;
      p.custom_ptr = &file;
      assert(WebPPictureImportRGBA(&p, rgba, 4 * N) && WebPEncode(&c, &p));
      const size_t size = kind < 2 ? file.size : (size_t)s.alpha_data_size;
      assert(size < 7600); /* of 33 to 786 kB */
      WebPMemoryWriterClear(&file);
      WebPPictureFree(&p);
    }
  }
  free(rgba);
}

/* Gradients repeat only after prediction. Each took 2.7 to 115 kB at some effort. */
static void gradients(void) {
  enum { N = 512 };
  uint8_t *rgba = malloc(4 * N * N);
  assert(rgba);
  for (int kind = 0; kind < 3; ++kind) {
    for (int y = 0; y < N; ++y)
      for (int x = 0; x < N; ++x) {
        const int sum = (x + y) & 255;
        const uint8_t colors[3][4] = {{(uint8_t)(x / 2), (uint8_t)(y / 2), (uint8_t)((x + y) / 4), 255},
                                      {(uint8_t)sum, (uint8_t)sum, 0, 255},
                                      {(uint8_t)(x / 2), (uint8_t)(x / 2), (uint8_t)(y / 2), 255}};
        memcpy(rgba + 4 * (y * N + x), colors[kind], 4);
      }
    for (int method = 0; method <= 6; method += 2) {
      WebPConfig c;
      WebPPicture p;
      WebPMemoryWriter file;
      assert(WebPConfigInit(&c) && WebPPictureInit(&p));
      c.lossless = 1;
      c.method = method;
      p.use_argb = 1;
      p.width = p.height = N;
      WebPMemoryWriterInit(&file);
      p.writer = WebPMemoryWrite;
      p.custom_ptr = &file;
      assert(WebPPictureImportRGBA(&p, rgba, 4 * N) && WebPEncode(&c, &p));
      assert(file.size < 1024);
      WebPMemoryWriterClear(&file);
      WebPPictureFree(&p);
    }
  }
  free(rgba);
}

int main(void) {
  enum { W = 133, H = 77 };
  uint8_t *rgba = make_image(PHOTO, W, H);
  assert(rgba);
  view_in_place(rgba, W, H);
  show_compressed(rgba, W, H);
  plane_distortion();
  picture_checks();
  upside_down();
  incremental_start();
  unused_alpha(rgba, W, H);
  odd_crop(rgba, W, H);
  early_rows(rgba, W, H);
  free(rgba);
  rgba = make_image(SOFT_ALPHA, W, H);
  assert(rgba);
  early_rows(rgba, W, H);
  moving_output(rgba, W, H);
  free(rgba);
  exact_alpha();
  scale_constant();
  scale_premultiplied();
  statistics();
  alpha_statistics();
  smooth_segments();
  hidden_rgb();
  exact_near_lossless();
  extreme_scale();
  widest_scale();
  gradients();
  textures();
  return 0;
}
