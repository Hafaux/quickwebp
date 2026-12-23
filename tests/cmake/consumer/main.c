/* Uses both libraries through their public headers, without any special
 * compiler flags. The images are large enough to start worker threads. */
#include <quickwebp/quicksprites.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <quickwebp/wll.h>

enum { WIDTH = 640, HEIGHT = 480, BYTES = WIDTH * HEIGHT * 4 };

int main(void) {
  uint8_t* rgba = malloc(BYTES);
  uint8_t* turned = calloc(1, BYTES);
  if (!rgba || !turned) return 1;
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
  const qs_webp_api api = QS_WEBP_API;
  qs_context* sprites = qs_create(0, &api);
  if (!sprites) return 3;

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
      return 4;
    uint8_t* pixels = malloc(BYTES);
    if (!pixels || wll_decoder_decode(decoder, file, size, pixels, w, h,
                                      WIDTH * 4))
      return 5;
    for (int i = 0; i < WIDTH * HEIGHT; ++i) {
      if (mode ? pixels[4 * i + 3] != rgba[4 * i + 3]
               : memcmp(pixels + 4 * i, rgba + 4 * i, 4))
        return 6;
    }
    /* The compositor decodes the same file and turns it by 180 degrees. */
    const qs_command draw = {.src = {.data = file, .length = size},
                             .flags = QS_WEBP,
                             .opacity = 255,
                             .angle = 180};
    const qs_view target = {turned, BYTES, WIDTH * 4, WIDTH, HEIGHT};
    if (qs_blit(sprites, &draw, &target)) return 7;
    for (int i = 0; i < WIDTH * HEIGHT; ++i)
      if (memcmp(pixels + 4 * i, turned + 4 * (WIDTH * HEIGHT - 1 - i), 4))
        return 8;
    printf("%s: %zu bytes\n", mode ? "lossy" : "lossless", size);
    free(pixels);
    wll_free(file);
  }
  qs_destroy(sprites);
  wll_decoder_free(decoder);
  wll_encoder_free(encoder);
  free(turned);
  free(rgba);
  puts("Verified the QuickWebP package from a separate project.");
  return 0;
}
