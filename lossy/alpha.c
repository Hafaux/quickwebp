/* A compressed ALPH chunk stores an unsigned mask in the green channel
 * of a headerless VP8L image. Let the same compact lossless encoder pick
 * its own predictors and palette. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "native/wll.h"
#include "src/enc/vp8i_enc.h"

static size_t read32le(const uint8_t* src) {
  return src[0] | ((uint32_t)src[1] << 8) | ((uint32_t)src[2] << 16) |
         ((uint32_t)src[3] << 24);
}

int qw_alpha(VP8Encoder* enc, int threads) {
  const WebPPicture* pic = enc->pic;
  const int w = pic->width, h = pic->height;
  const size_t n = (size_t)w * h;
  uint8_t* packet = NULL;
  size_t len = 0;
  if (n > 4) {
    wll_encoder* codec = wll_encoder_new();
    uint32_t* green = malloc(n * sizeof(*green));
    if (green && codec) {
      wll_encoder_set_threads(codec, threads);
      wll_encoder_set_level(codec, WLL_LEVEL_COMPACT);
      for (int y = 0; y < h; ++y) {
        const uint8_t* row = pic->a + y * pic->a_stride;
        for (int x = 0; x < w; ++x)
          green[w * y + x] = 0xff000000U | ((unsigned)row[x] << 8);
      }
      wll_encoder_encode(codec, (const uint8_t*)green, w, h, 4 * w, &packet,
                         &len);
    }
    free(green);
    wll_encoder_free(codec);
  }
  if (packet && len > 25) {
    const size_t payload = read32le(packet + 16);
    if (payload > 5 && payload <= len - 20 && payload - 5 < n) {
      memmove(packet + 1, packet + 25, payload - 5);
      packet[0] = 1;
      enc->alpha_data = packet;
      enc->alpha_data_size = (uint32_t)payload - 4;
      return 1;
    }
  }
  wll_free(packet);
  uint8_t* raw = malloc(n + 1);
  if (!raw) return 0;
  raw[0] = 0;
  for (int y = 0; y < h; ++y)
    memcpy(raw + 1 + y * w, pic->a + y * pic->a_stride, w);
  enc->alpha_data = raw;
  enc->alpha_data_size = (uint32_t)n + 1;
  return 1;
}
