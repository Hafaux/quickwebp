/* SPDX-License-Identifier: Apache-2.0
 * A separate 64-bit implementation checks the vector bilinear filter.
 * Include the integers immediately on either side of quotient transitions. */
#include <fenv.h>
#include <stdio.h>
#include <stdlib.h>

#include "interpolate.h"

static uint32_t state = 0x5bb5705du;
static uint32_t next_data(void) {
  state ^= state << 13;
  state ^= state >> 17;
  state ^= state << 5;
  return state;
}

static uint32_t reference(unsigned a, unsigned b, unsigned c, unsigned d,
                          unsigned u, unsigned v) {
  const unsigned p[4] = {a, b, c, d};
  uint64_t alpha = 0, rgb[3] = {0};
  for (unsigned i = 0; i < 4; i++) {
    uint64_t x = (i & 1) ? u : 256 - u, y = (i & 2) ? v : 256 - v;
    uint64_t weight = x * y * (p[i] >> 24);
    alpha += weight;
    for (int k = 0; k < 3; k++) rgb[k] += weight * ((p[i] >> (k * 8)) & 255u);
  }
  unsigned rounded = (unsigned)((alpha + 32768u) / 65536u);
  if (!rounded) return 0;
  uint32_t out = rounded << 24;
  for (int k = 0; k < 3; k++) {
    unsigned value = (unsigned)((2 * rgb[k] + alpha) / (2 * alpha));
    out |= value << (k * 8);
  }
  return out;
}

/* Every possible positive alpha-weight sum, including those between
 * realizable pixel combinations. Compare an exact multiple, neighbors
 * and the maximum scaled color numerator for each sum. */
static __attribute__((noinline)) unsigned long long divisions(void) {
  const unsigned last = 255u * 65536u;
  unsigned long long tested = 0;
  for (unsigned first = 1; first <= last; first += 4) {
    const qs_u4 den = {first, first + 1, first + 2, first + 3};
    const qs_f4 inv = 1.0f / __builtin_convertvector(den, qs_f4);
    qs_u4 edge;
    for (unsigned i = 0; i < 4; i++) {
      const unsigned color = 1 + (next_data() % 254);
      edge[i] = color * den[i] - (den[i] >> 1);
    }
    const qs_u4 checks[4] = {edge - 1u, edge, edge + 1u, 255u * den};
    for (int k = 0; k < 4; k++) {
      const qs_u4 got = qs_filter_channel(checks[k], den, inv);
      for (int i = 0; i < 4; i++) {
        uint64_t exact = (2 * (uint64_t)checks[k][i] + den[i]) / (2 * den[i]);
        if (got[i] != exact) {
          fprintf(stderr,
                  "Filter quotient mismatch with numerator %u and weight %u\n",
                  checks[k][i], den[i]);
          abort();
        }
      }
      tested += 4;
    }
  }
  return tested;
}

static __attribute__((noinline)) unsigned long long filters(void) {
  unsigned long long tested = 0;
  for (unsigned u = 0; u <= 256; u++)
    for (unsigned v = 0; v <= 256; v++) {
      for (unsigned pattern = 0; pattern < 10; pattern++) {
        qs_u4 samples[4];
        for (int j = 0; j < 4; j++)
          for (int i = 0; i < 4; i++) {
            uint32_t word = next_data();
            if (pattern == 0) word |= 0xff000000u;
            if (pattern == 1) word &= 0x00ffffffu;
            if (pattern == 2)
              word = (word & 0x00ffffffu) | ((j % 2 ? 0u : 255u) << 24);
            if (pattern == 3)
              word = (word & 0x00ffffffu) | ((unsigned)(i + j) << 24);
            if (pattern == 4)
              word = (word & 0x00ffffffu) | ((unsigned)(255 - i - j) << 24);
            if (pattern == 5) word = 0x01000000u | (word & 0x00ffffffu);
            if (pattern == 8)
              word = (word & 0x00ffffffu) | ((unsigned)(i * 67) << 24);
            if (pattern == 9 && j) word = samples[0][i];
            samples[j][i] = word;
          }
        const qs_u4 x = {u, 256 - u, u, 256 - u}, y = {v, v, 256 - v, 256 - v};
        const qs_u4 got =
            qs_filter4(samples[0], samples[1], samples[2], samples[3], x, y);
        for (int i = 0; i < 4; i++) {
          const uint32_t want =
              reference(samples[0][i], samples[1][i], samples[2][i],
                        samples[3][i], x[i], y[i]);
          if (got[i] != want) {
            fprintf(stderr,
                    "Filter mismatch at fractions (%u,%u), %08x vs %08x\n",
                    x[i], y[i], got[i], want);
            abort();
          }
        }
        tested += 4;
      }
    }
  return tested;
}

int main(void) {
  const int modes[] = {FE_TONEAREST, FE_DOWNWARD, FE_UPWARD, FE_TOWARDZERO};
  for (int m = 0; m < 4; m++) {
    state = 0x5bb5705du;
    if (fesetround(modes[m])) return 1;
    unsigned long long q = divisions(), b = filters();
    printf(
        "Passed %llu filter quotients and %llu bilinear RGBA values in mode "
        "%d\n",
        q, b, modes[m]);
  }
  return fesetround(FE_TONEAREST) != 0;
}
