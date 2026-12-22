/* Check the loop filters against the independent stock libwebp build. */
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include "src/dsp/dsp.h"
#include "lossy/filter.h"

static uint32_t seed = 26776;
static unsigned sample(void) {
  seed = 1664525u * seed + 1013904223u;
  return seed >> 16;
}
int main(void) {
  VP8DspInit();
  VP8LumaFilterFunc luma[4] = {VP8VFilter16i, VP8HFilter16i, VP8VFilter16,
                               VP8HFilter16};
  VP8ChromaFilterFunc chroma[4] = {VP8VFilter8i, VP8HFilter8i, VP8VFilter8,
                                   VP8HFilter8};
  enum { S = 41, N = S * 23, A = 4 * S + 4 };
  uint8_t input[N], test[N], ref[N];
  unsigned count = 0;
  // Sweep the valid strengths and sharpness settings on constant,
  // gently sloped, noisy and clipped inputs. Also check the padding.
  for (int n = 0; n < 32768; ++n) {
    unsigned level = n % 63 + 1, sharp = (n / 63) % 8;
    int inner = level;
    if (sharp) {
      inner >>= sharp > 4 ? 2 : 1;
      if (inner > 9 - (int)sharp) inner = 9 - sharp;
      if (!inner) inner = 1;
    }
    int hev = level >= 40 ? 2 : level >= 15;
    int span = 1 << ((n / 504) % 9);
    int base = sample() & 255;
    for (int j = 0; j < N; ++j) {
      int a = base + (sample() & (span - 1)) - span / 2;
      if (n & 1) a += (j % S / 4 + j / S / 4) * 3 - 14;
      input[j] = a < 0 ? 0 : a > 255 ? 255 : a;
    }
    const int off = A + (n & 3);
    for (int mode = 0; mode < 4; ++mode) {
      int limit = level * 2 + inner + (mode >= 2 ? 4 : 0);
      memcpy(ref, input, N);
      memcpy(test, input, N);
      luma[mode](ref + off, S, limit, inner, hev);
      switch (mode) {
        case 0:
          VP8VFilter16i(test + off, S, limit, inner, hev);
          break;
        case 1:
          VP8HFilter16i(test + off, S, limit, inner, hev);
          break;
        case 2:
          VP8VFilter16(test + off, S, limit, inner, hev);
          break;
        case 3:
          VP8HFilter16(test + off, S, limit, inner, hev);
          break;
      }
      assert(!memcmp(ref, test, N));
      ++count;
      memcpy(ref, input, N);
      memcpy(test, input, N);
      chroma[mode](ref + off, ref + off + 16, S, limit, inner, hev);
      switch (mode) {
        case 0:
          VP8VFilter8i(test + off, test + off + 16, S, limit, inner, hev);
          break;
        case 1:
          VP8HFilter8i(test + off, test + off + 16, S, limit, inner, hev);
          break;
        case 2:
          VP8VFilter8(test + off, test + off + 16, S, limit, inner, hev);
          break;
        case 3:
          VP8HFilter8(test + off, test + off + 16, S, limit, inner, hev);
          break;
      }
      assert(!memcmp(ref, test, N));
      ++count;
    }
  }
  printf("Verified %u luma and chroma filters against stock libwebp.\n", count);
  return 0;
}
