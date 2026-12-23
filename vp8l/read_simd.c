/* SPDX-License-Identifier: Apache-2.0 */
/* Compiled once per x86 tier. QW_READ_PIXELS is the symbol of this tier. */
#include "read_output.h"

#ifdef QUICKWEBP_X86_DISPATCH
#include <immintrin.h>

#ifndef QUICKWEBP_NO_LOSSY
/* Narrow the green byte of each BGRA word to a contiguous mask. */
static inline void mask_row(const uint32_t *src, uint8_t *dst, int w) {
  int x = 0;
#if defined(__AVX2__)
  const __m256i gather =
      _mm256_setr_epi8(1, 5, 9, 13, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 1, 5, 9,
                       13, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1);
  for (; x + 8 <= w; x += 8) {
    __m256i p = _mm256_loadu_si256((const __m256i *)(src + x));
    __m256i g = _mm256_shuffle_epi8(p, gather);
    __m128i mask =
        _mm_unpacklo_epi32(_mm256_castsi256_si128(g), _mm256_extracti128_si256(g, 1));
    _mm_storel_epi64((__m128i *)(dst + x), mask);
  }
#elif defined(__SSE4_1__)
  const __m128i gather =
      _mm_setr_epi8(1, 5, 9, 13, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1);
  for (; x + 8 <= w; x += 8) {
    __m128i lo = _mm_loadu_si128((const __m128i *)(src + x));
    __m128i hi = _mm_loadu_si128((const __m128i *)(src + x + 4));
    __m128i mask =
        _mm_unpacklo_epi32(_mm_shuffle_epi8(lo, gather), _mm_shuffle_epi8(hi, gather));
    _mm_storel_epi64((__m128i *)(dst + x), mask);
  }
#else
  for (; x + 8 <= w; x += 8) {
    __m128i lo = _mm_loadu_si128((const __m128i *)(src + x));
    __m128i hi = _mm_loadu_si128((const __m128i *)(src + x + 4));
    lo = _mm_and_si128(_mm_srli_epi32(lo, 8), _mm_set1_epi32(255));
    hi = _mm_and_si128(_mm_srli_epi32(hi, 8), _mm_set1_epi32(255));
    __m128i g = _mm_packs_epi32(lo, hi);
    _mm_storel_epi64((__m128i *)(dst + x), _mm_packus_epi16(g, g));
  }
#endif
  for (; x < w; ++x) dst[x] = (uint8_t)(src[x] >> 8);
}
#endif

#ifndef QUICKWEBP_NO_LOSSLESS
static inline void color_row(const uint32_t *src, uint8_t *dst, const uint8_t *above, int w,
                             int green) {
  int x = 0;
#if defined(__AVX2__)
  const __m256i swap = _mm256_setr_epi8(2, 1, 0, 3, 6, 5, 4, 7, 10, 9, 8, 11, 14, 13, 12, 15,
                                        2, 1, 0, 3, 6, 5, 4, 7, 10, 9, 8, 11, 14, 13, 12, 15);
  const __m256i spread =
      _mm256_setr_epi8(1, -1, 1, -1, 5, -1, 5, -1, 9, -1, 9, -1, 13, -1, 13, -1, 1, -1, 1, -1,
                       5, -1, 5, -1, 9, -1, 9, -1, 13, -1, 13, -1);
  for (; x + 8 <= w; x += 8) {
    __m256i p = _mm256_loadu_si256((const __m256i *)(src + x));
    __m256i out = _mm256_shuffle_epi8(p, swap);
    if (green) out = _mm256_add_epi8(out, _mm256_shuffle_epi8(p, spread));
    if (above)
      out = _mm256_add_epi8(out, _mm256_loadu_si256((const __m256i *)(above + 4 * x)));
    _mm256_storeu_si256((__m256i *)(dst + 4 * x), out);
  }
#else
  for (; x + 4 <= w; x += 4) {
    __m128i p = _mm_loadu_si128((const __m128i *)(src + x));
#if defined(__SSE4_1__)
    const __m128i swap = _mm_setr_epi8(2, 1, 0, 3, 6, 5, 4, 7, 10, 9, 8, 11, 14, 13, 12, 15);
    const __m128i spread =
        _mm_setr_epi8(1, -1, 1, -1, 5, -1, 5, -1, 9, -1, 9, -1, 13, -1, 13, -1);
    __m128i out = _mm_shuffle_epi8(p, swap);
    if (green) out = _mm_add_epi8(out, _mm_shuffle_epi8(p, spread));
#else
    const __m128i low = _mm_set1_epi32(255);
    __m128i out = _mm_and_si128(p, _mm_set1_epi32(-16711936)); /* 0xff00ff00 */
    out = _mm_or_si128(out, _mm_slli_epi32(_mm_and_si128(p, low), 16));
    out = _mm_or_si128(out, _mm_and_si128(_mm_srli_epi32(p, 16), low));
    if (green) {
      __m128i g = _mm_and_si128(_mm_srli_epi32(p, 8), low);
      out = _mm_add_epi8(out, _mm_or_si128(g, _mm_slli_epi32(g, 16)));
    }
#endif
    if (above) out = _mm_add_epi8(out, _mm_loadu_si128((const __m128i *)(above + 4 * x)));
    _mm_storeu_si128((__m128i *)(dst + 4 * x), out);
  }
#endif
  for (; x < w; ++x) {
    uint32_t p = src[x];
    unsigned g = green ? (uint8_t)(p >> 8) : 0;
    dst[4 * x] = (uint8_t)((p >> 16) + g);
    dst[4 * x + 1] = (uint8_t)(p >> 8);
    dst[4 * x + 2] = (uint8_t)(p + g);
    dst[4 * x + 3] = (uint8_t)(p >> 24);
    if (above)
      for (int j = 0; j < 4; ++j) dst[4 * x + j] += above[4 * x + j];
  }
}
#endif

void QW_READ_PIXELS(const uint32_t *p, int width, int height, uint8_t *dst, size_t stride,
                    int alpha, int green, int top) {
#ifdef QUICKWEBP_NO_LOSSY
  (void)alpha;
#elif defined(QUICKWEBP_NO_LOSSLESS)
  (void)alpha;
  (void)green;
  (void)top;
#endif
  for (int y = 0; y < height; ++y) {
    const uint32_t *src = p + y * width;
    uint8_t *row = dst + y * stride;
#ifndef QUICKWEBP_NO_LOSSY
#ifndef QUICKWEBP_NO_LOSSLESS
    if (alpha)
#endif
    {
      mask_row(src, row, width);
      continue;
    }
#endif
#ifndef QUICKWEBP_NO_LOSSLESS
    color_row(src, row, top && y ? row - stride : NULL, width, green);
#endif
  }
}
#endif
