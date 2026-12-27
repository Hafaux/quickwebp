/* Use the public header and target with no extra compiler flags. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <webp/encode.h>
#include <webp/decode.h>
#include <webp/mux.h>
#include <webp/demux.h>
#include <webp/quickwebp.h>

enum { WIDTH = 640, HEIGHT = 480, BYTES = WIDTH * HEIGHT * 4 };

int main(void) {
  if (WebPGetMuxVersion() != 0x010600 || WebPGetDemuxVersion() != 0x010600) return 7;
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

  uint8_t *encoded = NULL;
  size_t bytes = WebPEncodeLosslessRGBA(rgba, WIDTH, HEIGHT, WIDTH * 4, &encoded);
  if (!bytes || !WebPDecodeRGBAInto(encoded, bytes, pixels, BYTES, WIDTH * 4) ||
      memcmp(pixels, rgba, BYTES)) return 6;
  WebPFree(encoded);

  qw_encoder* encoder = qw_encoder_new();
  qw_decoder* decoder = qw_decoder_new();
  if (!encoder || !decoder || qw_encoder_set_threads(encoder, 0) ||
      qw_decoder_set_threads(decoder, 0))
    return 2;

  for (int mode = 0; mode < 2; ++mode) {
    uint8_t* file = NULL;
    size_t size = 0;
    int w = 0, h = 0;
    const qw_encode_options options = {!mode, 75, 0};
    const qw_status status = qw_encoder_encode(
        encoder, rgba, WIDTH, HEIGHT, WIDTH * 4, &options, &file, &size);
    if (status || qw_get_info(file, size, &w, &h) || w != WIDTH || h != HEIGHT)
      return 3;
    if (qw_decoder_decode(decoder, file, size, pixels, w, h, WIDTH * 4))
      return 4;
    for (int i = 0; i < WIDTH * HEIGHT; ++i) {
      if (mode ? pixels[4 * i + 3] != rgba[4 * i + 3]
               : memcmp(pixels + 4 * i, rgba + 4 * i, 4))
        return 5;
    }
    printf("%s: %zu bytes\n", mode ? "lossy" : "lossless", size);
    qw_free(file);
  }
  qw_decoder_free(decoder);
  qw_encoder_free(encoder);
  free(pixels);
  free(rgba);
  puts("Verified the QuickWebP package from a separate project.");
  return 0;
}
