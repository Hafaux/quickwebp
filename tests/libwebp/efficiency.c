/* SPDX-License-Identifier: Apache-2.0 */
/* Sizes and quality of generated images and of the files in images/, so that a change cannot
 * quietly make files larger or worse. `efficiency images --print` writes a new table. Replace the old one if a change is
 * meant to move these numbers, and measure more images first (see benchmarks). */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <webp/decode.h>
#include <webp/encode.h>

#include "images.h"

typedef struct {
  int size;
  float psnr, ssim;
} Result;

static const char *const files[] = {"portrait", "coffee", "cat", "page", "icon"};
/* Drawings without noise, where a choice in the lossless encoder can change sizes by factors. */
enum { GRADIENT = IMAGE_KINDS, RADIAL, SPRITES, SHADOW, DRAWN };
enum { FILES = sizeof(files) / sizeof(*files), IMAGES = DRAWN + FILES, SETTINGS = 9 };
static const struct {
  int lossless, method;
  float quality;
} settings[SETTINGS] = {{0, 0, 40}, {0, 0, 75}, {0, 0, 90}, {0, 4, 40}, {0, 4, 75},
                        {0, 4, 90}, {1, 0, 75}, {1, 4, 75}, {1, 6, 100}};

static const Result expected[IMAGES][SETTINGS] = {
#include "efficiency.inc"
};

static uint8_t *draw(int kind, int w, int h) {
  uint8_t *rgba = malloc((size_t)w * h * 4), *p = rgba;
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x, p += 4) {
      const double dx = x - w / 2, dy = y - h / 2, distance = sqrt(dx * dx + dy * dy) / w;
      p[0] = (uint8_t)(255 * x / w);
      p[1] = (uint8_t)(255 * y / h);
      p[2] = (uint8_t)(255 * (x + y) / (w + h));
      p[3] = 255;
      if (kind == RADIAL) {
        p[0] = (uint8_t)(250 - 200 * distance);
        p[1] = (uint8_t)(190 - 120 * distance);
        p[2] = (uint8_t)(70 + 150 * distance);
      } else if (kind == SPRITES) {
        /* Twelve discs with a band, in a grid without order. */
        const int id = (x / 30 * 7 + y / 30 * 5 + (x / 30) * (y / 30)) % 12;
        const int u = x % 30 - 15, v = y % 30 - 15, band = abs(v - id % 7 + 3) < 4;
        const int inside = u * u + v * v < 196;
        p[0] = (uint8_t)(inside ? band ? 255 : 20 * id : 0);
        p[1] = (uint8_t)(inside ? band ? 21 * id : 255 - 17 * id : 0);
        p[2] = (uint8_t)(inside ? 40 + 13 * (id * 5 % 12) : 0);
        p[3] = (uint8_t)(inside ? 255 : 0);
      } else if (kind == SHADOW) {
        p[0] = p[1] = p[2] = 0;
        p[3] = (uint8_t)(distance > .5 ? 0 : 200 * (.5 - distance));
      }
    }
  return rgba;
}

static uint8_t *read_image(const char *folder, const char *name, int *w, int *h) {
  char path[1024];
  static uint8_t data[1 << 18];
  snprintf(path, sizeof(path), "%s/%s.webp", folder, name);
  FILE *f = fopen(path, "rb");
  if (!f) return NULL;
  const size_t size = fread(data, 1, sizeof(data), f);
  fclose(f);
  return WebPDecodeRGBA(data, size, w, h);
}

static Result measure(const uint8_t *rgba, int width, int height, int k) {
  WebPConfig c;
  WebPPicture p;
  WebPMemoryWriter file;
  assert(WebPConfigInit(&c) && WebPPictureInit(&p));
  c.lossless = settings[k].lossless;
  c.method = settings[k].method;
  c.quality = settings[k].quality;
  c.exact = 1;
  p.use_argb = 1;
  p.width = width;
  p.height = height;
  WebPMemoryWriterInit(&file);
  p.writer = WebPMemoryWrite;
  p.custom_ptr = &file;
  assert(WebPPictureImportRGBA(&p, rgba, 4 * width) && WebPEncode(&c, &p));
  WebPPictureFree(&p);
  int w, h;
  uint8_t *out = WebPDecodeRGBA(file.mem, file.size, &w, &h);
  assert(out && w == width && h == height);
  Result r = {(int)file.size, 99, 99};
  if (c.lossless) {
    assert(!memcmp(out, rgba, (size_t)4 * width * height));
  } else {
    WebPPicture a, b;
    float result[5];
    assert(WebPPictureInit(&a) && WebPPictureInit(&b));
    a.use_argb = b.use_argb = 1;
    a.width = b.width = width;
    a.height = b.height = height;
    assert(WebPPictureImportRGBA(&a, rgba, 4 * width) && WebPPictureImportRGBA(&b, out, 4 * width));
    assert(WebPPictureDistortion(&a, &b, 0, result));
    r.psnr = result[4];
    assert(WebPPictureDistortion(&a, &b, 1, result));
    r.ssim = result[4];
    WebPPictureFree(&a);
    WebPPictureFree(&b);
  }
  WebPFree(out);
  WebPMemoryWriterClear(&file);
  return r;
}

int main(int argc, char **argv) {
  const int print = argc > 2 && !strcmp(argv[2], "--print");
  if (argc < 2) return printf("usage: efficiency IMAGES [--print]\n"), 2;
  int failures = 0;
  for (int kind = 0; kind < IMAGES; ++kind) {
    int w = 420, h = 300;
    const char *name = kind < DRAWN ? "generated" : files[kind - DRAWN];
    uint8_t *rgba = kind < IMAGE_KINDS ? make_image(kind, w, h)
                    : kind < DRAWN     ? draw(kind, w, h)
                                       : read_image(argv[1], name, &w, &h);
    if (!rgba) return printf("%s: cannot read image\n", name), 2;
    if (print) printf("{\n");
    for (int k = 0; k < SETTINGS; ++k) {
      const Result r = measure(rgba, w, h, k), e = expected[kind][k];
      if (print) {
        printf("    {%d, %.2ff, %.2ff},\n", r.size, r.psnr, r.ssim);
      } else if (r.size > e.size * 1.01 + 8 || r.psnr < e.psnr - .1f || r.ssim < e.ssim - .1f) {
        ++failures;
        printf("%s image %d, setting %d: %d bytes, %.2f and %.2f dB. Expected %d, %.2f and %.2f\n",
               name, kind, k, r.size, r.psnr, r.ssim, e.size, e.psnr, e.ssim);
      }
    }
    if (print) printf("},\n");
    kind < DRAWN ? free(rgba) : WebPFree(rgba);
  }
  return failures != 0;
}
