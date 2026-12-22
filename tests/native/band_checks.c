/* Force copies to cross the boundaries between independently encoded bands.
 * Generate valid input by undoing the Fast predictor on a chosen sequence
 * of residuals. The one-worker encoder is the unpartitioned byte oracle.
 * A separate check against WLL Fast covers the external corpus. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wll.h"

static uint32_t mix32(uint32_t x) {
  x ^= x >> 16;
  x *= 0x7feb352du;
  x ^= x >> 15;
  return x;
}

static uint32_t residual(unsigned x, unsigned y, unsigned width, unsigned kind,
                         unsigned offset) {
  unsigned n = y * width + x;
  unsigned pos = (n + offset) % (width * 32);
  unsigned band = (n + offset) / (width * 32);
  const uint32_t noise = mix32(n + 1337);
  switch (kind) {
    /* A long solid span and several partial groups on either side. */
    case 0:
      return band % 4 == 2 ? noise : 0;
    case 1:
      return band % 5 == 3 ? noise & 0x0000ff00 : 0;
    /* Not every strip has the same alpha or monochrome classification. */
    case 2:
      return band % 3 == 2 ? noise : (band % 3 == 0 ? noise & 0xff00 : 0);
    case 3:
      return (x < 15 || x + 17 >= width) ? 0 : noise;
    /* Max-length copies with and without a short remainder. */
    case 4:
      return (n + offset) % 4099 < 4 ? noise : 0;
    case 5:
      return (n + offset) % 4095 == 0 ? noise : 0x00fff07f;
    /* Identical row and constant runs can both be candidates. */
    case 6:
      return pos < 31 || pos + 83 >= 32 * width ? mix32(x / 4) : noise;
    case 7:
      return (y & 31) == 1 ? noise : mix32(x / (3 + offset % 4));
    case 8:
      return pos <= 3 || pos + 3 >= 32 * width ? 0 : noise & 0xffffffu;
    /* Every alpha tile belongs to the nonzero class. */
    case 9:
      return pos < 2048 ? 0x01000000u : noise | 0x01000000u;
    case 10:
      return pos < 12 ? noise : ((n / 256) & 1 ? 0x1234ffff : 0);
    default:
      return band % 3 ? mix32(x) : noise;
  }
}

static int difference(const uint8_t* a, const uint8_t* b) {
  int sum = 0;
  for (int c = 0; c < 4; ++c) sum += abs(a[c] - b[c]);
  return sum;
}

static void build(uint8_t* image, size_t stride, int w, int h, unsigned kind,
                  unsigned offset) {
  const uint8_t base[4] = {0, 0, 0, 255};
  uint8_t* temp = calloc((size_t)w, 8);
  assert(temp);
  for (int y = 0; y < h; ++y) {
    uint8_t* cur = temp + (y & 1) * w * 4;
    const uint8_t* prev = temp + (1 - (y & 1)) * w * 4;
    for (int x = 0; x < w; ++x) {
      const uint8_t* pred;
      if (!y)
        pred = x ? cur + 4 * (x - 1) : base;
      else if (!x)
        pred = prev;
      else {
        const uint8_t* left = cur + 4 * (x - 1);
        const uint8_t* top = prev + 4 * x;
        pred =
            difference(left, top - 4) <= difference(top, top - 4) ? top : left;
      }
      uint32_t v = residual(x, y, w, kind, offset);
      uint8_t* p = cur + 4 * x;
      for (int c = 0; c < 4; ++c) p[c] = (uint8_t)(pred[c] + (v >> (8 * c)));
      uint8_t* dst = image + stride * y + 4 * x;
      dst[0] = (uint8_t)(p[0] + p[1]);
      dst[1] = p[1];
      dst[2] = (uint8_t)(p[2] + p[1]);
      dst[3] = p[3];
    }
  }
  free(temp);
}

static unsigned checks, images;
static void check(wll_encoder* enc, wll_decoder* dec, int w, int h,
                  unsigned kind, unsigned offset) {
  const size_t row = 4u * w, stride = row + offset % 31, lead = offset % 13 + 1;
  uint8_t* scratch = malloc(lead + (h - 1) * stride + row);
  uint8_t* pixels = malloc(h * row);
  assert(scratch && pixels);
  uint8_t* input = scratch + lead;
  build(input, stride, w, h, kind, offset);
  const int threads[] = {1, 2, 3, 16, 0};
  uint8_t* first = NULL;
  size_t len = 0;
  for (unsigned i = 0; i < sizeof(threads) / sizeof(threads[0]); ++i) {
    uint8_t* file = NULL;
    size_t size = 0;
    assert(!wll_encoder_set_threads(enc, threads[i]));
    assert(!wll_encoder_encode(enc, input, w, h, stride, &file, &size));
    if (!i) {
      first = file;
      len = size;
    } else {
      if (len != size || memcmp(first, file, size)) {
        fprintf(stderr, "Mismatch at %dx%d, kind %u, offset %u, workers %d\n",
                w, h, kind, offset, threads[i]);
        abort();
      }
      wll_free(file);
      ++checks;
    }
  }
  assert(!wll_decoder_decode(dec, first, len, pixels, w, h, row));
  for (int y = 0; y < h; ++y)
    assert(!memcmp(input + stride * y, pixels + row * y, row));
  wll_free(first);
  free(scratch);
  free(pixels);
  ++images;
}

int main(void) {
  wll_encoder* enc = wll_encoder_new();
  wll_decoder* dec = wll_decoder_new();
  assert(enc && dec);
  assert(!wll_encoder_set_level(enc, WLL_LEVEL_FAST));
  for (unsigned offset = 0; offset < 64; ++offset) {
    check(enc, dec, 256, 511 + offset % 3, offset % 12, offset);
    check(enc, dec, 257, 383 + offset % 3, (offset + 4) % 12, offset);
    check(enc, dec, 512, 321 + (offset & 1), (offset + 8) % 12, offset);
  }
  const int widths[] = {63,  64,  65,   127,  129,  255,  511,
                        513, 923, 1024, 1025, 2049, 4096, 16384};
  for (unsigned i = 0; i < sizeof(widths) / sizeof(widths[0]); ++i) {
    int h = (196608 / widths[i] + 31) / 32 * 32;
    if (h < 64) h = 64;
    for (unsigned t = 0; t < 3; ++t)
      check(enc, dec, widths[i], h - 1 + t, (i + 3 * t) % 12, 63 - t);
  }
  for (unsigned kind = 0; kind < 12; ++kind)
    check(enc, dec, 1024, 1025, kind, kind * 7);
  printf(
      "Verified %u constructed residual images and %u multi-worker byte "
      "comparisons.\n",
      images, checks);
  wll_decoder_free(dec);
  wll_encoder_free(enc);
  return 0;
}
