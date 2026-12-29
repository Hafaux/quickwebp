/* SPDX-License-Identifier: Apache-2.0 */
/* Check the native AVX2 predictors against the original narrow SIMD paths. */
#include <arm_neon.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>

#if defined(SIMDE_X86_AVX2_NATIVE)
/* This header also defines file-local helpers for the full encoder. */
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#include "vp8l/write_adaptive.h"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

static uint32_t rng = 0x9e3779b9u;
static uint32_t random32(void) {
  rng ^= rng << 13;
  rng ^= rng >> 17;
  rng ^= rng << 5;
  return rng;
}

static int spatial(void) {
  enum { W = 13, H = 11 };
  for (int n = 0; n < 16384; ++n) {
    uint8_t rgba[W * H * 4];
    for (size_t i = 0; i < sizeof(rgba); ++i) rgba[i] = (uint8_t)(random32() >> 24);
    if (n & 1)
      for (int i = 3; i < W * H * 4; i += 4) rgba[i] = 255;
    if (n % 7 == 0)
      for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x)
          for (int k = 0; k < 4; ++k)
            rgba[4 * (y * W + x) + k] = (uint8_t)(x * 3 + y * 5 + k);
    for (int green = 0; green < 2; ++green) {
      for (int full = 0; full < 2; ++full) {
        Feature a, b;
        const uint8_t *src = rgba + 4 * (W + 1);
        int m1 = full ? interior_mode_narrow(src, W * 4, green, &a, 1)
                      : interior_mode_narrow(src, W * 4, green, &a, 0);
        int m2 = full ? interior_mode_wide(src, W * 4, green, &b, 1)
                      : interior_mode_wide(src, W * 4, green, &b, 0);
        if (m1 != m2 || a.red != b.red || a.green != b.green || a.blue != b.blue ||
            a.alpha != b.alpha) {
          fprintf(stderr, "prediction mismatch %d, green=%d full=%d\n", n, green, full);
          return 0;
        }
      }
    }
  }
  puts("65536 spatial predictor comparisons matched");
  return 1;
}

static int colour(void) {
  enum { W = 11, H = 8 };
  for (int n = 0; n < 100000; ++n) {
    uint32_t a[W * H], b[W * H];
    for (int i = 0; i < W * H; ++i) {
      uint32_t r = random32();
      if (n % 7 == 0) r = (r & 0xff000000u) | ((r & 31) * 0x010101u);
      a[i] = b[i] = r;
    }
    uint32_t x = colour_tile_narrow(a, W), y = colour_tile_wide(b, W);
    if (x != y || memcmp(a, b, sizeof(a))) {
      fprintf(stderr, "colour prediction mismatch %d\n", n);
      return 0;
    }
  }
  puts("100000 colour predictor tiles matched");
  return 1;
}
#endif

int main(void) {
#if defined(SIMDE_X86_AVX2_NATIVE)
  return !(spatial() && colour());
#else
  puts("AVX2 predictors unavailable in this build");
  return 77;
#endif
}
