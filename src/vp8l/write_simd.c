/* SPDX-License-Identifier: Apache-2.0 */
/* CPU-specific copies of the Fast predictor. The baseline build keeps the
 * same kernel inline with its caller. Only dispatch builds link this file. */
#if defined(QUICKWEBP_X86_DISPATCH) && !defined(QUICKWEBP_NO_LOSSLESS)
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <arm_neon.h>

#if defined(__AVX2__)
#include <simde/x86/avx2.h>
#define WRITE_WIDE
static inline int filter_wide(const uint8_t *p, const uint8_t *t, uint32_t *out, int y,
                              int width, int mode, uint32_t *seen);
#endif

#include "write_filter.h"

#ifdef WRITE_WIDE
/* Shuffle within the two 128-bit lanes. Each pixel supplies its own green. */
static inline simde__m256i wide_green(simde__m256i v) {
  const simde__m256i mask =
      simde_mm256_setr_epi8(1, -1, 1, -1, 5, -1, 5, -1, 9, -1, 9, -1, 13, -1, 13, -1, 1, -1,
                            1, -1, 5, -1, 5, -1, 9, -1, 9, -1, 13, -1, 13, -1);
  return simde_mm256_sub_epi8(v, simde_mm256_shuffle_epi8(v, mask));
}

/* Pairwise multiply-adds reduce each set of four absolute differences to
 * a 32-bit lane. Both sums are bounded by 4 * 255. */
static inline simde__m256i wide_error(simde__m256i a, simde__m256i b) {
  simde__m256i d =
      simde_mm256_sub_epi8(simde_mm256_max_epu8(a, b), simde_mm256_min_epu8(a, b));
  simde__m256i pairs = simde_mm256_maddubs_epi16(d, simde_mm256_set1_epi8(1));
  return simde_mm256_madd_epi16(pairs, simde_mm256_set1_epi16(1));
}

static inline int filter_wide(const uint8_t *p, const uint8_t *t, uint32_t *out, int y,
                              int width, int mode, uint32_t *seen) {
  if (width < 9) return 1;
  simde__m256i mask = simde_mm256_setzero_si256();
  int x = 1;
  for (; x + 8 <= width; x += 8) {
    simde__m256i c = simde_mm256_loadu_si256(p + x * 4);
    simde__m256i l = simde_mm256_loadu_si256(p + x * 4 - 4);
    simde__m256i u = simde_mm256_loadu_si256(t + x * 4);
    simde__m256i residual;
    if (!y || mode == 1 || mode == 2) {
      residual = wide_green(simde_mm256_sub_epi8(c, !y || mode == 1 ? l : u));
    } else if (mode == 7) {
      /* avg_epu8 rounds up. Subtract the low bit of each odd sum. */
      simde__m256i odd =
          simde_mm256_and_si256(simde_mm256_xor_si256(l, u), simde_mm256_set1_epi8(1));
      simde__m256i pred = simde_mm256_sub_epi8(simde_mm256_avg_epu8(l, u), odd);
      residual = wide_green(simde_mm256_sub_epi8(c, pred));
    } else {
      simde__m256i d = simde_mm256_loadu_si256(t + x * 4 - 4);
      if (mode == 11) {
        c = wide_green(c);
        l = wide_green(l);
        u = wide_green(u);
        d = wide_green(d);
      }
      simde__m256i left = simde_mm256_cmpgt_epi32(wide_error(l, d), wide_error(u, d));
      residual = simde_mm256_sub_epi8(c, simde_mm256_blendv_epi8(u, l, left));
      if (mode == SELECT_RGB) residual = wide_green(residual);
    }
    mask = simde_mm256_or_si256(mask, residual);
    simde_mm256_storeu_si256(out + x, residual);
  }
  uint32_t words[8];
  simde_mm256_storeu_si256(words, mask);
  for (int i = 0; i < 8; i++) *seen |= words[i];
  return x;
}
#endif

uint32_t QW_WRITE_PIXELS(const uint8_t *rgba, int width, size_t stride, int first, int last,
                         uint32_t *out, int mode) {
  return filter_pixels(rgba, width, stride, first, last, out, mode);
}
#endif
