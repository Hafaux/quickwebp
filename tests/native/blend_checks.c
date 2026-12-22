/* SPDX-License-Identifier: Apache-2.0
 * Every alpha pair and every possible signed color difference. Interpolation
 * is translation-invariant. Exercise both ends of each possible translated
 * interval and a point between them in the three channels of a single pixel.
 */
#include <fenv.h>
#include <stdio.h>
#include <stdlib.h>

#include "pixel.h"

/* Experimental single-division rule, checked alongside the shipping loop.
 * The application does not carry this helper. */
/* Round 2^24 * a / den once for all three colors. One IEEE float division
 * places the integer estimate within one unit. The residual is smaller
 * than den, so even a wrapping 32-bit product gives the exact difference.
 * Correcting that difference also covers directed floating-point rounding. */
typedef int32_t qs_i4 __attribute__((ext_vector_type(4)));
static inline qs_u4 qs_weight4(qs_u4 a, qs_u4 den) {
  const qs_u4 safe = __builtin_elementwise_max(den, (qs_u4)1u);
  const qs_f4 scale = __builtin_convertvector(safe, qs_f4) * 0x1p-24f;
  qs_u4 w =
      __builtin_convertvector(__builtin_convertvector(a, qs_f4) / scale, qs_u4);
  const qs_i4 rem = (qs_i4)((a << 24) - w * den);
  const qs_i4 half = (qs_i4)(den >> 1);
  /* A true comparison is an all-ones vector lane. */
  return w + (qs_u4)(rem < -half) - (qs_u4)(rem > half);
}

/* Interpolate d + (s-d) * w / 2^24. Since |s-d| <= 255, the error is at
 * most 127.5 units of 2^-24. For odd den, a half-integer is at least
 * 2^23 / 65025 > 129 units away. With even den, exact ties round up by
 * adding 128 units of bias. The nearest non-tie is then at least
 * 2^24 / 65025 > 258 units away, beyond both bias and error together. */
static inline qs_u4 qs_lerp_channel4(qs_u4 s, qs_u4 d, qs_u4 w, qs_u4 bias) {
  return ((d << 24) + ((s & 255u) - (d & 255u)) * w + bias) >> 24;
}

static unsigned channel(unsigned s, unsigned d, unsigned a, unsigned b) {
  if (!a) return d;
  return (2u * (a * s + b * d) + (a + b)) / (2u * (a + b));
}

static int verify(int mode) {
  if (fesetround(mode)) return 0;
  unsigned long long tested = 0;
  for (unsigned sa = 0; sa < 256; ++sa) {
    for (unsigned first = 0; first < 256; first += 4) {
      qs_u4 aa, denom, alphas;
      for (int i = 0; i < 4; i++) {
        /* A different permutation in each lane exercises mixed vectors
         * without changing coverage of the Cartesian product. */
        alphas[i] = (sa + i * 53u) & 255u;
        aa[i] = alphas[i] * 255;
        denom[i] = aa[i] + (first + i) * (255 - alphas[i]);
      }
      qs_u4 weights = qs_weight4(aa, denom);
      for (int i = 0; i < 4; i++) {
        const unsigned expected =
            denom[i] ? (unsigned)((((uint64_t)aa[i] << 24) + denom[i] / 2) /
                                  denom[i])
                     : 0;
        if (weights[i] != expected) {
          fprintf(stderr, "Wrong weight %u vs %u at %u,%u in mode %d\n",
                  weights[i], expected, alphas[i], first + i, mode);
          return 0;
        }
      }
      for (int diff = -255; diff <= 255; ++diff) {
        const unsigned s = diff > 0 ? (unsigned)diff : 0,
                       d = diff < 0 ? (unsigned)-diff : 0;
        const unsigned space = 255 - s - d;
        const unsigned step = 1 + (unsigned)((first + sa) * 71 % 255);
        const unsigned middle = (space * step + 127) / 255;
        const qs_u4 src =
            (alphas << 24) | s | ((s + space) << 8) | ((s + middle) << 16);
        const uint32_t dst = d | ((d + space) << 8) | ((d + middle) << 16);
        qs_u4 out = {dst | (first << 24), dst | ((first + 1) << 24),
                     dst | ((first + 2) << 24), dst | ((first + 3) << 24)};
        const qs_u4 bias = 0x00800000u + ((~denom & 1u) << 7);
        const qs_u4 estimate =
            (qs_div4(denom) << 24) | qs_lerp_channel4(src, out, weights, bias) |
            (qs_lerp_channel4(src >> 8, out >> 8, weights, bias) << 8) |
            (qs_lerp_channel4(src >> 16, out >> 16, weights, bias) << 16);
        qs_store4((uint8_t*)&out, src, 1, 255);
        for (int i = 0; i < 4; i++) {
          const unsigned a = alphas[i] * 255,
                         b = (first + i) * (255 - alphas[i]);
          const unsigned value = channel(s, d, a, b);
          const unsigned expected = (((a + b + 127) / 255) << 24) | value |
                                    ((value + space) << 8) |
                                    ((value + middle) << 16);
          if (out[i] != expected || estimate[i] != expected) {
            fprintf(stderr,
                    "Mismatch %08x or %08x vs %08x at %u,%u,%d in mode %d\n",
                    out[i], estimate[i], expected, alphas[i], first + i, diff,
                    mode);
            return 0;
          }
          ++tested;
        }
      }
    }
  }
  printf("Passed %llu alpha and color cases in rounding mode %d\n", tested,
         mode);
  return tested == 33488896ull;
}

int main(void) {
  int previous = fegetround();
  int ok = verify(FE_TONEAREST) && verify(FE_DOWNWARD) && verify(FE_UPWARD) &&
           verify(FE_TOWARDZERO);
  if (fesetround(previous)) return EXIT_FAILURE;
  return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
