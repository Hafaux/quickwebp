/* SPDX-License-Identifier: Apache-2.0 */
/* Runs operations of the libwebp interface again and again, and each time a different
 * allocation fails. The result has to be right or an error, and nothing may leak.
 * Optional memory, such as for faster tables, can fail without an error. */
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <webp/decode.h>
#include <webp/demux.h>
#include <webp/mux.h>
#include <webp/encode.h>
#include <webp/quickwebp.h>

#undef malloc
#undef calloc
#undef realloc
#undef free
#include "images.h"

static atomic_long live, calls, failing;
static atomic_size_t requested; /* bytes in total */

static int denied(size_t size) {
  atomic_fetch_add(&requested, size);
  return atomic_fetch_add(&calls, 1) + 1 == atomic_load(&failing);
}

void *test_malloc(size_t size) {
  void *p = denied(size) ? NULL : malloc(size);
  if (p) atomic_fetch_add(&live, 1);
  return p;
}

void *test_calloc(size_t count, size_t size) {
  void *p = denied(count * size) ? NULL : calloc(count, size);
  if (p) atomic_fetch_add(&live, 1);
  return p;
}

void *test_realloc(void *old, size_t size) {
  void *p = denied(size) ? NULL : realloc(old, size);
  if (p && !old) atomic_fetch_add(&live, 1);
  return p;
}

void test_free(void *p) {
  if (p) atomic_fetch_sub(&live, 1);
  free(p);
}

/* Everything that a run returned to the caller. */
typedef struct {
  uint8_t bytes[1 << 20];
  size_t size, file; /* how many of the bytes are a WebP file */
} Record;

static void record(Record *r, const void *data, size_t n) {
  assert(r->size + n <= sizeof(r->bytes));
  memcpy(r->bytes + r->size, data, n);
  r->size += n;
}

enum { W = 90, H = 70 };
static uint8_t *images[IMAGE_KINDS];
static WebPMemoryWriter files[3]; /* lossy, lossy with alpha, lossless */

typedef int Operation(int variant, Record *r);

static int encode(int variant, Record *r) {
  static const int kinds[] = {PHOTO, SHAPES, SOFT_ALPHA};
  const int setting = variant / 3;
  WebPConfig c;
  WebPPicture p;
  WebPAuxStats stats;
  WebPMemoryWriter file;
  uint8_t map[((W + 15) / 16) * ((H + 15) / 16)];
  assert(WebPConfigInit(&c) && WebPPictureInit(&p));
  c.lossless = setting >= 5;
  c.method = setting == 0 ? 0 : setting == 6 ? 6 : 4;
  if (setting == 2) c.autofilter = 1, c.preprocessing = 1, c.sns_strength = 100;
  if (setting == 3) c.use_sharp_yuv = 1, c.alpha_quality = 50, c.alpha_filtering = 2;
  if (setting == 4) c.target_size = 1500, c.pass = 3, c.show_compressed = 1;
  if (setting == 7) c.near_lossless = 20;
  p.use_argb = 1;
  p.width = W;
  p.height = H;
  p.stats = &stats;
  p.extra_info = map;
  p.extra_info_type = 2;
  WebPMemoryWriterInit(&file);
  p.writer = WebPMemoryWrite;
  p.custom_ptr = &file;
  const int ok = WebPPictureImportRGBA(&p, images[kinds[variant % 3]], 4 * W) && WebPEncode(&c, &p);
  if (ok) {
    record(r, file.mem, file.size);
    r->file = file.size;
    record(r, &stats, sizeof(stats));
    record(r, map, sizeof(map));
  } else {
    assert(p.error_code != VP8_ENC_OK);
  }
  WebPPictureFree(&p);
  WebPMemoryWriterClear(&file);
  return ok;
}

static int decode(int variant, Record *r) {
  const WebPMemoryWriter *file = &files[variant % 3];
  const int setting = variant / 3;
  WebPDecoderConfig c;
  assert(WebPInitDecoderConfig(&c));
  c.output.colorspace = setting & 1 ? MODE_YUVA : MODE_RGBA;
  if (setting >= 2) {
    c.options.use_cropping = 1;
    c.options.crop_left = c.options.crop_top = 10;
    c.options.crop_width = c.options.crop_height = 50;
    c.options.use_scaling = 1;
    c.options.scaled_width = setting >= 4 ? 120 : 33;
    c.options.scaled_height = setting >= 4 ? 90 : 21;
    c.options.dithering_strength = 0;
  }
  const VP8StatusCode status = WebPDecode(file->mem, file->size, &c);
  if (!status && c.output.colorspace == MODE_RGBA) {
    record(r, c.output.u.RGBA.rgba, c.output.u.RGBA.size);
  } else if (!status) {
    record(r, c.output.u.YUVA.y, c.output.u.YUVA.y_size);
    record(r, c.output.u.YUVA.u, c.output.u.YUVA.u_size);
  } else {
    assert(status == VP8_STATUS_OUT_OF_MEMORY);
  }
  WebPFreeDecBuffer(&c.output);
  return !status;
}

static int step(int variant, Record *r) {
  const WebPMemoryWriter *file = &files[variant];
  WebPIDecoder *d = WebPINewRGB(MODE_BGRA, NULL, 0, 0);
  if (!d) return 0;
  VP8StatusCode status = VP8_STATUS_SUSPENDED;
  for (size_t at = 0; at < file->size && status == VP8_STATUS_SUSPENDED; at += 700)
    status = WebPIAppend(d, file->mem + at, file->size - at < 700 ? file->size - at : 700);
  int last = 0, w, h, stride;
  const uint8_t *out = WebPIDecGetRGB(d, &last, &w, &h, &stride);
  if (!status) {
    assert(out && last == H && w == W);
    record(r, out, (size_t)stride * H);
  } else {
    assert(status == VP8_STATUS_OUT_OF_MEMORY);
  }
  WebPIDelete(d);
  return !status;
}

static int animation(int variant, Record *r) {
  WebPData data = {0};
  int ok = 0;
  if (!variant) {
    qw_anim_encoder *encoder = NULL;
    qw_animation *player = NULL;
    const qw_encode_options options = {1, 75, 0};
    uint8_t *output = NULL;
    size_t size;
    ok = !qw_anim_encoder_new(W, H, 3, 0, NULL, &encoder) &&
         !qw_anim_encoder_set_chunk(encoder, "EXIF", (const uint8_t *)"abc", 3) &&
         !qw_anim_encoder_add(encoder, images[SHAPES], 4 * W, 10, &options) &&
         !qw_anim_encoder_add(encoder, images[SOFT_ALPHA], 4 * W, 20, &options) &&
         !qw_anim_encoder_assemble(encoder, &output, &size) &&
         !qw_animation_open(output, size, NULL, &player);
    for (int i = 0; ok && i < 2; i++) {
      const uint8_t *pixels;
      ok = !qw_animation_next(player, &pixels, NULL);
      if (ok) record(r, pixels, 4 * W * H);
    }
    qw_animation_free(player);
    qw_free(output);
    qw_anim_encoder_free(encoder);
  } else {
    WebPAnimEncoder *encoder = WebPAnimEncoderNew(W, H, NULL);
    WebPPicture pic;
    WebPConfig config;
    assert(WebPPictureInit(&pic) && WebPConfigInit(&config));
    pic.width = W;
    pic.height = H;
    pic.use_argb = 1;
    config.lossless = variant == 1;
    ok = encoder && WebPPictureImportRGBA(&pic, images[SHAPES], 4 * W) &&
         WebPAnimEncoderAdd(encoder, &pic, 0, &config) &&
         WebPPictureImportRGBA(&pic, images[SOFT_ALPHA], 4 * W) &&
         WebPAnimEncoderAdd(encoder, &pic, 10, &config) &&
         WebPAnimEncoderAdd(encoder, NULL, 30, NULL) &&
         WebPAnimEncoderAssemble(encoder, &data);
    WebPPictureFree(&pic);
    WebPAnimEncoderDelete(encoder);
    WebPMux *mux = ok ? WebPMuxCreate(&data, 1) : NULL;
    WebPDataClear(&data);
    WebPData tag = {(const uint8_t *)"abc", 3};
    ok = mux && WebPMuxSetChunk(mux, "EXIF", &tag, 1) == WEBP_MUX_OK &&
         WebPMuxAssemble(mux, &data) == WEBP_MUX_OK;
    WebPMuxDelete(mux);
    WebPAnimDecoder *decoder = ok ? WebPAnimDecoderNew(&data, NULL) : NULL;
    ok = decoder != NULL;
    for (int i = 0; ok && i < 2; i++) {
      uint8_t *pixels;
      int timestamp;
      ok = WebPAnimDecoderGetNext(decoder, &pixels, &timestamp);
      if (ok) record(r, pixels, 4 * W * H);
    }
    WebPAnimDecoderDelete(decoder);
    WebPDataClear(&data);
  }
  return ok;
}

static int picture(int variant, Record *r) {
  WebPPicture p, q;
  float d[5];
  assert(WebPPictureInit(&p) && WebPPictureInit(&q));
  p.use_argb = variant & 1;
  /* The long image needs wide sums. */
  const int tall = variant >= 2, w = tall ? 4 : W, h = tall ? 1500 : H;
  p.width = w;
  p.height = h;
  int ok = WebPPictureAlloc(&p);
  if (ok && !tall) ok = WebPPictureImportRGBA(&p, images[SOFT_ALPHA], 4 * W);
  if (ok && tall) {
    if (p.use_argb) memset(p.argb, 77, 4 * (size_t)p.argb_stride * h);
    else {
      memset(p.y, 77, (size_t)p.y_stride * h);
      memset(p.u, 77, (size_t)p.uv_stride * ((h + 1) / 2));
      memset(p.v, 77, (size_t)p.uv_stride * ((h + 1) / 2));
    }
  }
  ok = ok && WebPPictureCopy(&p, &q) && WebPPictureRescale(&p, tall ? 12000 : 40, tall ? 1 : 30);
  if (ok && !tall) ok = WebPPictureCrop(&q, 4, 4, 40, 30) && WebPPictureDistortion(&p, &q, 0, d);
  if (ok && !tall) {
    record(r, d, sizeof(d));
    ok = p.use_argb ? WebPPictureARGBToYUVA(&p, WEBP_YUV420A) : WebPPictureYUVAToARGB(&p);
  }
  if (ok && !tall && p.use_argb) record(r, p.argb, 4 * p.argb_stride);
  WebPPictureFree(&p);
  WebPPictureFree(&q);
  return ok;
}

/* Without optional memory the encoder can write a larger file with the same pixels. If it
 * searches for a size, larger alpha leaves less for the colors, so only alpha is the same. */
static int same(const Record *a, const Record *b, int only_alpha) {
  if (!a->file) return a->size == b->size && !memcmp(a->bytes, b->bytes, a->size);
  int w[2], h[2];
  uint8_t *x = WebPDecodeRGBA(a->bytes, a->file, &w[0], &h[0]);
  uint8_t *y = WebPDecodeRGBA(b->bytes, b->file, &w[1], &h[1]);
  int equal = x && y && w[0] == W && w[1] == W && h[0] == H && h[1] == H;
  for (int i = 0; equal && i < 4 * W * H; ++i)
    equal = x[i] == y[i] || (only_alpha && i % 4 != 3);
  WebPFree(x);
  WebPFree(y);
  return equal;
}

static void sweep(const char *name, Operation *run, int variants) {
  static Record expected, got;
  for (int variant = 0; variant < variants; ++variant) {
    expected.size = expected.file = got.file = 0;
    atomic_store(&failing, 0);
    atomic_store(&calls, 0);
    const long before = atomic_load(&live);
    assert(run(variant, &expected) && atomic_load(&live) == before);
    const long count = atomic_load(&calls);
    int errors = 0;
    for (long n = 1; n <= count; ++n) {
      got.size = 0;
      atomic_store(&calls, 0);
      atomic_store(&failing, n);
      const int ok = run(variant, &got);
      if (atomic_load(&live) != before) {
        printf("%s %d: %ld blocks leaked after allocation %ld\n", name, variant,
               atomic_load(&live) - before, n);
        exit(1);
      }
      atomic_store(&failing, 0);
      if (ok && !same(&expected, &got, run == encode && variant / 3 == 4)) {
        printf("%s %d: other result without allocation %ld\n", name, variant, n);
        exit(1);
      }
      errors += !ok;
    }
    printf("%s %d: %ld allocations, %d needed\n", name, variant, count, errors);
    assert(errors);
  }
}

/* The start of a file that claims 16384 x 16384 pixels, or 16383 x 16383 if lossy. Every
 * decoder has to notice that the headers are damaged before it needs memory for so many. If
 * not `giant` the image is small, and only the scaled output would be large. */
static void damaged_giant(const uint8_t *data, size_t size, int lossless, int giant) {
  uint8_t file[96] = "RIFF\0\0\0\0WEBPVP8 ";
  uint8_t *image = file + 20;
  size &= ~(size_t)1;
  assert(size + 20 <= sizeof(file));
  file[4] = (uint8_t)(size + 12);
  file[16] = (uint8_t)size;
  memcpy(image, data, size);
  const int side = !giant ? 16 : lossless ? 16384 : 16383;
  if (lossless) {
    const uint32_t dimensions = (uint32_t)(side - 1) * 0x4001;
    file[15] = 'L';
    for (int i = 0; i < 4; ++i) image[1 + i] = (uint8_t)(dimensions >> 8 * i);
  } else {
    /* All that is left belongs to the first partition, but for one byte. */
    const size_t first = size - 11;
    image[0] = (uint8_t)(0x10 | (first & 7) << 5);
    image[1] = (uint8_t)(first >> 3);
    image[2] = 0;
    for (int i = 0; i < 4; ++i) image[6 + i] = (uint8_t)(side >> 8 * (i & 1));
  }
  size += 20;
  static const char *names[] = {"context", "RGBA", "RGB", "YUV", "scaled", "steps"};
  for (int way = giant ? 0 : 4; way < (giant ? 6 : 5); ++way) {
    uint8_t *out = NULL, *u, *v;
    int w, h, stride, uv_stride;
    atomic_store(&requested, 0);
    if (way == 0) {
      qw_decoder *d = qw_decoder_new();
      assert(d && qw_decoder_decode_alloc(d, file, size, &out, &w, &h));
      qw_decoder_free(d);
    } else if (way < 4) {
      out = way == 1   ? WebPDecodeRGBA(file, size, &w, &h)
            : way == 2 ? WebPDecodeRGB(file, size, &w, &h)
                       : WebPDecodeYUV(file, size, &w, &h, &u, &v, &stride, &uv_stride);
    } else if (way == 4) {
      WebPDecoderConfig c;
      assert(WebPInitDecoderConfig(&c));
      c.options.use_scaling = 1;
      c.options.scaled_width = c.options.scaled_height = 16000;
      assert(WebPDecode(file, size, &c));
    } else {
      WebPIDecoder *d = WebPINewDecoder(NULL);
      assert(d);
      for (size_t at = 0; at < size; ++at) WebPIAppend(d, file + at, 1);
      WebPIDelete(d);
    }
    if (out || atomic_load(&requested) > 1 << 20) {
      printf("%s, %zu bytes, lossless %d: %zu bytes requested\n", names[way], size, lossless,
             (size_t)atomic_load(&requested));
      exit(1);
    }
  }
}

int main(void) {
  static const int kinds[3] = {PHOTO, SOFT_ALPHA, SHAPES};
  for (int i = 0; i < IMAGE_KINDS; ++i) {
    images[i] = make_image(i, W, H);
    assert(images[i]);
  }
  for (int i = 0; i < 3; ++i) {
    WebPConfig c;
    WebPPicture p;
    assert(WebPConfigInit(&c) && WebPPictureInit(&p));
    c.lossless = i == 2;
    p.use_argb = 1;
    p.width = W;
    p.height = H;
    WebPMemoryWriterInit(&files[i]);
    p.writer = WebPMemoryWrite;
    p.custom_ptr = &files[i];
    assert(WebPPictureImportRGBA(&p, images[kinds[i]], 4 * W) && WebPEncode(&c, &p));
    WebPPictureFree(&p);
  }
  sweep("encode", encode, 24);
  sweep("decode", decode, 18);
  sweep("incremental", step, 3);
  sweep("animation", animation, 3);
  sweep("picture", picture, 4);
  for (size_t size = 12; size <= 60; size += 2) {
    damaged_giant(files[0].mem + 20, size, 0, 1);
    damaged_giant(files[2].mem + 20, size, 1, 1);
    damaged_giant(files[2].mem + 20, size, 1, 0);
  }
  for (int i = 0; i < 3; ++i) WebPMemoryWriterClear(&files[i]);
  for (int i = 0; i < IMAGE_KINDS; ++i) free(images[i]);
  assert(!atomic_load(&live));
  return 0;
}
