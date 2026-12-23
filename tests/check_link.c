/* SPDX-License-Identifier: Apache-2.0
 * Use only public headers and functions, just as a client application would. */
#include <webp/quickwebp.h>

#include <stdio.h>
#include <string.h>

/* Two rows of three pixels. Include color underneath zero alpha. */
static const uint8_t input[] = {
    81, 64, 199, 0, 4, 5, 6, 127, 24, 23, 22, 255,
    79, 10, 11, 1, 49, 45, 37, 254, 44, 31, 2, 0,
};

static int round_trip(int lossless, int effort) {
  uint8_t *file = NULL, *pixels = NULL;
  size_t size = 0;
  int w = 0, h = 0;
  const qw_encode_options options = {lossless, 100, effort};
  qw_encoder *encoder = qw_encoder_new();
  qw_decoder *decoder = qw_decoder_new();
  qw_status status = qw_encoder_encode(encoder, input, 3, 2, 12, &options, &file, &size);
  if (status == QW_OK)
    status = qw_decoder_decode_alloc(decoder, file, size, &pixels, &w, &h);
  qw_encoder_free(encoder);
  qw_decoder_free(decoder);
  qw_free(file);
  if (status != QW_OK) {
    fprintf(stderr, "%s\n", qw_status_str(status));
    return 0;
  }
  int ok = w == 3 && h == 2;
  if (ok && lossless) ok = memcmp(input, pixels, sizeof(input)) == 0;
  for (size_t i = 3; ok && i < sizeof(input); i += 4)
    ok = pixels[i] == input[i];
  qw_free(pixels);
  return ok;
}

int main(void) {
  for (int lossless = 0; lossless <= 1; ++lossless)
    for (int effort = 0; effort <= 1 + lossless; ++effort)
      if (!round_trip(lossless, effort)) return 1;
  puts("Verified C linkage, lossless RGBA and exact lossy alpha.");
  return 0;
}
