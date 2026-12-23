/* Interpret every test case as a recipe for a valid RGBA image. A failing
 * recipe is independent of files, randomness and previous decoder state. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wll.h"
#ifdef WITH_REFERENCE
#include <webp/decode.h>
#endif

static uint32_t step(uint32_t* state) {
  *state = 1664525u * *state + 1013904223u;
  return *state;
}

int LLVMFuzzerTestOneInput(const uint8_t* recipe, size_t size) {
  if (!size) return 0;
  uint8_t control[10];
  for (size_t i = 0; i < sizeof(control); ++i) control[i] = recipe[i % size];
  const int w = 1 + control[0] % 129, h = 1 + control[1] % 129;
  const int mode = control[2] % 4, quality = control[3] % 101;
  const size_t row = (size_t)w * 4, pitch = row + (control[4] & 15);
  const size_t stride = row + (control[5] & 15);
  const size_t start = control[6] & 15;
  const int kind = control[7] % 6;
  uint32_t state = 0;
  for (size_t i = 0; i < size; ++i) state = 31u * state + recipe[i];

  uint8_t* input = malloc(start + pitch * h);
  uint8_t* output = malloc(start + stride * h);
  assert(input && output);
  memset(input, 0x7d, start + pitch * h);
  memset(output, 0x33, start + stride * h);
  uint8_t* src = input + start;
  uint8_t* dst = output + start;
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      const uint32_t random = step(&state);
      uint32_t v = random;
      switch (kind) {
        case 0: v = 0x65697badu * control[9]; break;
        case 1: v = 0xab095e5bu * (random % (1u + control[9])); break;
        case 2: v = 0x10f13c25u * ((x >> 2) ^ (y >> 2)); break;
        case 3: v = 0x03010b21u * (y % 3) + 0x1237ac1u * x; break;
        case 4: v = 0x01050307u * (x + 3 * y); break;
        default: break;
      }
      uint8_t* p = src + y * pitch + 4 * x;
      memcpy(p, &v, 4);
      if ((control[8] & 3) == 1) p[3] = 255;
      if ((control[8] & 3) == 2) p[3] = (x > y) ? 255 : 0;
      if ((control[8] & 3) == 3) p[3] = (uint8_t)(2 * y + x);
    }
  }

  wll_encoder* enc = wll_encoder_new();
  wll_decoder* dec = wll_decoder_new();
  assert(enc && dec);
  const int threads = (control[8] & 4) ? 1 : 0;
  assert(wll_encoder_set_threads(enc, threads) == WLL_OK);
  assert(wll_decoder_set_threads(dec, threads) == WLL_OK);
  uint8_t* data = NULL;
  size_t n = 0;
  if (mode < 2) {
    assert(wll_encoder_set_level(enc, mode ? WLL_LEVEL_COMPACT : WLL_LEVEL_FAST)
           == WLL_OK);
    assert(wll_encoder_encode(enc, src, w, h, pitch, &data, &n) == WLL_OK);
  } else {
    const wll_status status =
        (mode == 2 ? wll_encoder_encode_lossy : wll_encoder_encode_lossy_compact)(
            enc, src, w, h, pitch, quality, &data, &n);
    assert(status == WLL_OK);
  }
  int width, height;
  assert(wll_get_info(data, n, &width, &height) == WLL_OK);
  assert(w == width && h == height);
  assert(wll_decoder_decode(dec, data, n, dst, w, h, stride) == WLL_OK);
  for (size_t i = 0; i < start; ++i) assert(output[i] == 0x33);
  for (int y = 0; y < h; ++y) {
    if (mode < 2) assert(!memcmp(src + y * pitch, dst + y * stride, row));
    for (size_t i = 3; i < row; i += 4)
      assert(src[y * pitch + i] == dst[y * stride + i]);
    for (size_t i = row; i < stride; ++i) assert(dst[y * stride + i] == 0x33);
  }
#ifdef WITH_REFERENCE
  uint8_t* ref = WebPDecodeRGBA(data, n, &width, &height);
  assert(ref && width == w && height == h);
  for (int y = 0; y < h; ++y)
    assert(!memcmp(dst + stride * y, ref + row * y, row));
  WebPFree(ref);
#endif
  wll_free(data);
  wll_decoder_free(dec);
  wll_encoder_free(enc);
  free(output);
  free(input);
  return 0;
}

#ifndef GUIDED
int main(void) {
  uint32_t seed = 0x145cb397u;
  for (int i = 0; i < 256; ++i) {
    uint8_t recipe[16];
    for (size_t j = 0; j < sizeof(recipe); ++j) recipe[j] = step(&seed) >> 24;
    recipe[2] = (uint8_t)i;
    LLVMFuzzerTestOneInput(recipe, sizeof(recipe));
  }
  puts("Verified 256 generated round trips.");
  return 0;
}
#endif
