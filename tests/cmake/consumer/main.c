/* Use the public header and target with no extra compiler flags. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <quickwebp/wll.h>

enum { WIDTH = 640, HEIGHT = 480, BYTES = WIDTH * HEIGHT * 4 };

int main(void) {
  uint8_t* rgba = malloc(BYTES);
  uint8_t* pixels = malloc(BYTES);
  if (!rgba || !pixels) return 1;
  for (int i = 0; i < WIDTH * HEIGHT; ++i) {
    const int x = i % WIDTH, y = i / WIDTH;
    rgba[4 * i] = (uint8_t)(x ^ y);
    rgba[4 * i + 1] = (uint8_t)(x * y / 97);
    rgba[4 * i + 2] = (uint8_t)(y / 3);
    rgba[4 * i + 3] = (uint8_t)(x / 40 * 17);
  }

  wll_encoder* encoder = wll_encoder_new();
  wll_decoder* decoder = wll_decoder_new();
  if (!encoder || !decoder || wll_encoder_set_threads(encoder, 0) ||
      wll_decoder_set_threads(decoder, 0))
    return 2;

  for (int mode = 0; mode < 2; ++mode) {
    uint8_t* file = NULL;
    size_t size = 0;
    int w = 0, h = 0;
    const wll_status status =
        mode ? wll_encoder_encode_lossy(encoder, rgba, WIDTH, HEIGHT, WIDTH * 4,
                                        75, &file, &size)
             : wll_encoder_encode(encoder, rgba, WIDTH, HEIGHT, WIDTH * 4,
                                  &file, &size);
    if (status || wll_get_info(file, size, &w, &h) || w != WIDTH || h != HEIGHT)
      return 3;
    if (wll_decoder_decode(decoder, file, size, pixels, w, h, WIDTH * 4))
      return 4;
    for (int i = 0; i < WIDTH * HEIGHT; ++i) {
      if (mode ? pixels[4 * i + 3] != rgba[4 * i + 3]
               : memcmp(pixels + 4 * i, rgba + 4 * i, 4))
        return 5;
    }
    printf("%s: %zu bytes\n", mode ? "lossy" : "lossless", size);
    wll_free(file);
  }
  wll_decoder_free(decoder);
  wll_encoder_free(encoder);
  free(pixels);
  free(rgba);
  puts("Verified the QuickWebP package from a separate project.");
  return 0;
}
