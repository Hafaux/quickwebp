/* A compressed ALPH chunk stores an unsigned mask in the green channel
 * of a headerless VP8L image. Predict only when the sample indicates a
 * smaller residual alphabet. Every prediction is exactly reversible. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "lossy/codec.h"
#include "src/enc/vp8i_enc.h"

static int concentration(const unsigned* hist) {
  // A fixed-point approximation of sum(n log2 n).
  int cost = 0;
  for (int j = 0; j < 256; j++) {
    unsigned v = hist[j];
    if (v > 0) {
      int k = 31 - __builtin_clz(v);
      cost += v * k + v - (1u << k);
    }
  }
  return cost;
}

static int choose_alpha(const uint8_t* src, int w, size_t n, int* local) {
  if (n < 256) return 0;
  int m = n < 65536 ? 128 : 512;
  int edge = 0, middle = 0;
  uint32_t seed = 0x44bc191u;
  for (int j = 0; j < m; j++) {
    seed = 1664525u * seed + 1013904223u;
    size_t i = 1 + (((n - 4) * seed) >> 32);
    for (int k = 0; k < 4; k++) {
      uint8_t v = src[i + k];
      edge += v != src[i + k - 1];
      middle += v != 0 && v != 255;
    }
  }
  // Thin antialiased edges between fully clear and opaque regions
  // favor cheap runs and vertical matches over distant copies.
  *local = edge < 2 * m && edge * 10 > middle * 9;
  if (*local || n < 4096 || middle < m || w < 2 || n <= (size_t)w) return 0;
  unsigned hist[3][256] = {{0}};
  for (int j = 0; j < m; j++) {
    seed = 1664525u * seed + 1013904223u;
    size_t i = w + (((n - w) * seed) >> 32);
    uint8_t v = src[i];
    hist[0][v]++;
    hist[1][(uint8_t)(v - src[i - 1])]++;
    hist[2][(uint8_t)(v - src[i - w])]++;
  }
  int r = concentration(hist[0]), h = concentration(hist[1]),
      v = concentration(hist[2]);
  if (h > r + m / 3 && h > v) return 1;
  if (v > r + m / 3) return 2;
  return 0;
}

int qw_alpha(VP8Encoder* enc, int threads) {
  const WebPPicture* pic = enc->pic;
  const int w = pic->width, h = pic->height;
  const size_t n = (size_t)w * h;
  if (n > 4 && pic->a_stride == w) {
    int local = 0;
    int filter = choose_alpha(pic->a, w, n, &local);
    uint8_t* tmp = filter ? malloc(n) : NULL;
    if (tmp) {
      VP8FiltersInit();
      WebPFilters[filter](pic->a, w, h, w, tmp);
    } else
      filter = 0;
    enc->alpha_data = qw_encode_mask(tmp ? tmp : pic->a, w, h, threads, local,
                                     &enc->alpha_data_size);
    free(tmp);
    if (enc->alpha_data) {
      enc->alpha_data[0] |= filter << 2;
      return 1;
    }
  }
  uint8_t* raw = malloc(n + 1);
  if (!raw) return 0;
  raw[0] = 0;
  for (int y = 0; y < h; ++y)
    memcpy(raw + 1 + y * w, pic->a + y * pic->a_stride, w);
  enc->alpha_data = raw;
  enc->alpha_data_size = (uint32_t)n + 1;
  return 1;
}
