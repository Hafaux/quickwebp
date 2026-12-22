/* SPDX-License-Identifier: Apache-2.0
 * Use only public headers and functions, just as a client application would. */
#include <stdio.h>
#include <string.h>

#include "quicksprites.h"

int main(void) {
  /* Two rows of three pixels. Include color underneath zero alpha. */
  const uint8_t input[] = {81, 64, 199, 0, 4,  5,  6,  127, 24, 23, 22, 255,
                           79, 10, 11,  1, 49, 45, 37, 254, 44, 31, 2,  0};
  uint8_t output[sizeof(input)] = {0};
  const qs_view target = {output, sizeof(output), 8, 2, 3};
  const qs_webp_api api = QS_WEBP_API;
  uint8_t* bytes = NULL;
  size_t size = 0;
  if (wll_encode_rgba(input, 3, 2, 12, &bytes, &size) != WLL_OK) return 1;
  qs_context* ctx = qs_create(0, &api);
  const qs_command cmd = {.src = {.data = bytes, .length = size},
                          .flags = QS_WEBP,
                          .opacity = 255,
                          .angle = 90};
  int ok = ctx && qs_blit(ctx, &cmd, &target) == QS_OK;
  if (ctx) qs_destroy(ctx);
  wll_free(bytes);
  if (!ok) return 2;
  for (int y = 0; y < 2; ++y) {
    for (int x = 0; x < 3; ++x) {
      const int rotated = x * 2 + (1 - y);
      if (memcmp(input + 4 * (y * 3 + x), output + 4 * rotated, 4)) return 3;
    }
  }
  if (wll_encode_lossy_rgba(input, 3, 2, 12, 75, &bytes, &size) != WLL_OK)
    return 4;
  uint8_t* decoded = NULL;
  int w, h;
  if (wll_decode_rgba(bytes, size, &decoded, &w, &h) != WLL_OK ||
      w != 3 || h != 2)
    return 5;
  ctx = qs_create(0, &api);
  qs_command lossy = cmd;
  lossy.src.data = bytes;
  lossy.src.length = size;
  ok = ctx && qs_blit(ctx, &lossy, &target) == QS_OK;
  if (ctx) qs_destroy(ctx);
  wll_free(bytes);
  if (!ok) return 6;
  for (int i = 0; i < 6; ++i) {
    const int rotated = (i % 3) * 2 + 1 - i / 3;
    if (memcmp(decoded + 4 * i, output + 4 * rotated, 4) ||
        decoded[4 * i + 3] != input[4 * i + 3])
      return 7;
  }
  wll_free(decoded);
  if (wll_encode_lossy_compact_rgba(input, 3, 2, 12, 75, &bytes, &size) !=
      WLL_OK)
    return 8;
  decoded = NULL;
  if (wll_decode_rgba(bytes, size, &decoded, &w, &h) != WLL_OK || w != 3 ||
      h != 2)
    return 9;
  wll_free(bytes);
  for (int i = 0; i < 6; ++i) {
    if (decoded[4 * i + 3] != input[4 * i + 3]) return 10;
  }
  wll_free(decoded);
  puts("Verified C linkage, VP8, VP8-compact and VP8L encoding, decoding and 90-degree rotation.");
  return 0;
}
