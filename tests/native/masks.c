/* Exercise the exact inline comparisons in each architecture build. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define COMPACT 0
#include "encoder_shared.h"

static uint32_t step(uint32_t* state) {
  *state = 1664525u * *state + 1013904223u;
  return *state;
}

int main(void) {
  uint32_t seed = 126713u;
  uint32_t a[24], b[24];
  unsigned patterns = 0;
  /* Every possible 16-lane result at all word offsets modulo 32 bytes.
   * For different lanes vary the mismatching bit across all channels. */
  for (unsigned offset = 0; offset < 8; ++offset) {
    for (unsigned mask = 0; mask <= 0xffffu; ++mask) {
      for (int i = 0; i < 16; ++i) {
        uint32_t x = step(&seed);
        a[offset + i] = x;
        if (!(mask & (1u << i))) x ^= 1u << ((i + offset + mask) & 31);
        b[7 - offset + i] = x;
      }
      unsigned got = equality16(a + offset, b + (7 - offset));
      if (got != mask) {
        fprintf(stderr, "Mask %x got %x at word offset %u\n", mask, got,
                offset);
        return 1;
      }
      ++patterns;
    }
  }
  /* Exercise every head alignment, a nonempty vectorized middle, every
   * tail length, and overlapping rows. Compare the entire output arrays,
   * including the untouched bits on either side of the requested span. */
  uint32_t pixels[512];
  unsigned ranges = 0;
  const unsigned widths[] = {1, 2, 3, 5, 16, 31, 63, 64, 65, 127};
  for (unsigned wi = 0; wi < sizeof(widths) / sizeof(*widths); ++wi) {
    const unsigned width = widths[wi];
    for (unsigned i = 0; i < 512; ++i) {
      uint32_t v = step(&seed);
      if (i && (v & 16)) v = pixels[i - 1];
      if (i >= width && (v & 64)) v = pixels[i - width];
      pixels[i] = v;
    }
    for (unsigned head = 0; head < 64; ++head) {
      for (unsigned tail = 0; tail < 64; ++tail) {
        const unsigned begin = width + head;
        const unsigned end = 320 + tail;
        uint64_t test[2][8] = {{0}}, expected[2][8] = {{0}};
        equal_masks_c(pixels, begin, end, width, expected[0], expected[1]);
        masks_neon(pixels, begin, end, width, test[0], test[1]);
        if (memcmp(test, expected, sizeof(test))) {
          fprintf(stderr, "Mismatch at width %u, span [%u, %u)\n", width, begin,
                  end);
          return 1;
        }
        ++ranges;
      }
    }
  }
  printf("Verified %u masks and %u partial ranges.\n", patterns, ranges);
  return 0;
}
