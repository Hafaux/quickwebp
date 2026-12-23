/* SPDX-License-Identifier: Apache-2.0 */
/* A fully clear macroblock can still tint visible pixels during 4:2:0
 * upsampling. Check the sides and all four corners of an opaque sprite. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "wll.h"

enum { W = 81, H = 79, N = W * H * 4 };

static void square(wll_encoder *e, int left, int top, const uint8_t rgb[3],
                   int quality) {
  uint8_t src[N], *data = NULL;
  size_t size = 0;
  for (int pass = 0; pass < 2; ++pass) {
    for (int y = 0; y < H; ++y) {
      for (int x = 0; x < W; ++x) {
        uint8_t *p = src + 4 * (y * W + x);
        if ((unsigned)(x - left) < 32 && (unsigned)(y - top) < 32) {
          memcpy(p, rgb, 3);
          p[3] = 255;
        } else {
          p[0] = pass ? (uint8_t)(x * 99) : 0;
          p[1] = pass ? (uint8_t)(y * 17) : 255;
          p[2] = pass ? (uint8_t)(x ^ y) : 0;
          p[3] = 0;
        }
      }
    }
    assert(!wll_encoder_set_threads(e, pass));
    uint8_t *out;
    size_t n;
    assert(!wll_encoder_encode_lossy_compact(e, src, W, H, 4 * W, quality, &out, &n));
    if (pass) {
      /* RGB under A=0 and the thread count must not affect this preset. */
      assert(n == size && !memcmp(data, out, n));
      wll_free(out);
    } else {
      data = out;
      size = n;
    }
  }
  int w, h;
  uint8_t *pixels;
  assert(!wll_decode_rgba(data, size, &pixels, &w, &h));
  assert(w == W && h == H);
  for (int i = 0; i < N; i += 4) {
    assert(pixels[i + 3] == src[i + 3]);
    if (pixels[i + 3]) {
      for (int j = 0; j < 3; ++j) {
        int error = abs(pixels[i + j] - src[i + j]);
        assert(error <= (quality == 100 ? 3 : 15));
      }
    }
  }
  wll_free(pixels);
  wll_free(data);
}

int main(void) {
  wll_encoder *e = wll_encoder_new();
  assert(e);
  static const uint8_t colors[][3] = {{230, 20, 20}, {90, 177, 243}};
  for (int start = 8; start < 24; ++start) {
    for (int q = 80; q <= 100; q += 10) {
      for (int k = 0; k < 2; ++k)
        square(e, start, start, colors[k], q);
    }
  }
  square(e, 0, 0, colors[0], 90);
  square(e, W - 32, H - 32, colors[1], 90);
  wll_encoder_free(e);
  puts("Compact VP8 sprite edges and hidden RGB passed.");
  return 0;
}
