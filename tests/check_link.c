/* SPDX-License-Identifier: Apache-2.0
 * Use only public headers and functions, just as a client application would. */
#include "wll.h"

#include <stdio.h>
#include <string.h>

/* Two rows of three pixels. Include color underneath zero alpha. */
static const uint8_t input[] = {
    81, 64, 199, 0, 4, 5, 6, 127, 24, 23, 22, 255,
    79, 10, 11, 1, 49, 45, 37, 254, 44, 31, 2, 0,
};

static int round_trip(wll_mode mode) {
  uint8_t *file = NULL, *pixels = NULL;
  size_t size = 0;
  int w = 0, h = 0;
  wll_status status;
  if (mode == WLL_MODE_LOSSLESS)
    status = wll_encode_rgba(input, 3, 2, 12, &file, &size);
  else if (mode == WLL_MODE_LOSSY)
    status = wll_encode_lossy_rgba(input, 3, 2, 12, 75, &file, &size);
  else
    status = wll_encode_lossy_compact_rgba(input, 3, 2, 12, 75, &file, &size);
  if (status == WLL_OK)
    status = wll_decode_rgba(file, size, &pixels, &w, &h);
  wll_free(file);
  if (status != WLL_OK) {
    fprintf(stderr, "%s\n", wll_status_str(status));
    return 0;
  }
  int ok = w == 3 && h == 2;
  if (ok && mode == WLL_MODE_LOSSLESS)
    ok = memcmp(input, pixels, sizeof(input)) == 0;
  for (size_t i = 3; ok && i < sizeof(input); i += 4)
    ok = pixels[i] == input[i];
  wll_free(pixels);
  return ok;
}

int main(void) {
  if (!round_trip(WLL_MODE_LOSSLESS) || !round_trip(WLL_MODE_LOSSY) ||
      !round_trip(WLL_MODE_LOSSY_COMPACT))
    return 1;
  puts("Verified C linkage, lossless RGBA and exact alpha in both lossy modes.");
  return 0;
}
