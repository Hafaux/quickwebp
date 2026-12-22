/* Check the ALPH gradient predictor on full and partial diagonal tiles,
 * with separate inputs and with the mask expanded in place. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lossy/gradient.h"

static uint32_t next(uint32_t* state) {
  *state = 1664525u * *state + 1013904223u;
  return *state;
}

static void trial(int w, int h, int mode, uint32_t* state) {
  size_t size = (size_t)w * h;
  size_t pad = next(state) % 17;
  uint8_t* src = malloc(pad + size);
  uint8_t* expected = malloc(size);
  uint8_t* buf = malloc(pad + size + 8);
  assert(src && expected && buf);
  uint8_t* p = src + pad;
  uint8_t* dst = buf + pad;
  memset(buf, 0x7d, pad + size + 8);
  // As in the decoder, row zero has already been reconstructed.
  for (int x = 0; x < w; x++) p[x] = expected[x] = (uint8_t)(next(state) >> 24);
  for (int y = 1; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      size_t i = (size_t)y * w + x;
      uint32_t v = next(state);
      switch (mode) {
        case 0:
          p[i] = 0;
          break;
        case 1:
          p[i] = (uint8_t)(v >> 24);
          break;
        case 2:
          p[i] = (uint8_t)((v >> 30) - 2);
          break;
        case 3:
          p[i] = !(v & 127) ? (uint8_t)(v >> 24) : 0;
          break;
        case 4:
          p[i] = (x + y) % 43 == 7 ? 129 : 0;
          break;
        case 5:
          p[i] = (x & y & 1) ? 255 : 1;
          break;
        case 6:
          p[i] = x < 12 || y % 19 == 0 ? (uint8_t)(v >> 24) : 0;
          break;
        default:
          p[i] = (x == y || x + y == w) ? 254 : 0;
          break;
      }
      int top = expected[i - w];
      int pred = x ? expected[i - 1] + top - expected[i - w - 1] : top;
      if (pred < 0) pred = 0;
      if (pred > 255) pred = 255;
      expected[i] = (uint8_t)(p[i] + pred);
    }
  }
  for (int in_place = 0; in_place <= 1; ++in_place) {
    memcpy(dst, p, in_place ? size : (size_t)w);
    if (!in_place) memset(dst + w, 0xaa, size - w);
    qw_gradient_rows(in_place ? dst : p, dst, w, h);
    assert(!memcmp(expected, dst, size));
    for (size_t i = 0; i < pad; i++) assert(buf[i] == 0x7d);
    for (size_t i = 0; i < 8; i++) assert(dst[size + i] == 0x7d);
  }
  free(src);
  free(expected);
  free(buf);
}

int main(void) {
  uint32_t state = 0x412c034u;
  int cases = 0;
  for (int w = 1; w <= 96; ++w)
    for (int h = 1; h <= 36; ++h)
      for (int m = 0; m < 8; ++m) {
        trial(w, h, m, &state);
        cases += 2;
      }
  for (int i = 0; i < 512; i++) {
    int w = 32 + next(&state) % 1536;
    int h = 8 + next(&state) % 96;
    trial(w, h, i % 8, &state);
    cases += 2;
  }
  printf("Verified %d gradient masks, separate and in place.\n", cases);
  return 0;
}
