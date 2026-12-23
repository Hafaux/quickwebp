/* Only the color kernel is instantiated at each x86 instruction set. */
#if defined(QW_COLOR_ROWS) && (defined(__x86_64__) || defined(_M_X64))
#define QW_X86_COLOR 1
#include <immintrin.h>
#endif
#include "vp8/read_rgba.h"

#ifdef QW_X86_COLOR
#if defined(__AVX2__)
typedef __m256i ColorLane;
#define QW_COLOR(name) _mm256_##name
#else
typedef __m128i ColorLane;
#define QW_COLOR(name) _mm_##name
#endif

/* With each input byte in the high half of a word, multiply-high gives
 * floor(sample * coefficient / 256). All sums fit unsigned 16 bits. */
static inline ColorLane product(ColorLane x, int k) {
  return QW_COLOR(mulhi_epu16)(x, QW_COLOR(set1_epi16)((int16_t)k));
}

static inline ColorLane interleave(ColorLane x, ColorLane y) {
  ColorLane packed = QW_COLOR(packus_epi16)(x, y);
#if defined(__SSSE3__) || defined(__AVX2__)
  __m128i pairs = _mm_setr_epi8(0, 8, 1, 9, 2, 10, 3, 11, 4, 12, 5, 13, 6, 14, 7, 15);
#if defined(__AVX2__)
  return _mm256_shuffle_epi8(packed, _mm256_broadcastsi128_si256(pairs));
#else
  return _mm_shuffle_epi8(packed, pairs);
#endif
#else
  return _mm_unpacklo_epi8(packed, _mm_srli_si128(packed, 8));
#endif
}

static inline ColorLane channel(ColorLane a, ColorLane b, ColorLane bias) {
  ColorLane positive = QW_COLOR(subs_epu16)(QW_COLOR(add_epi16)(a, b), bias);
  return QW_COLOR(srli_epi16)(positive, 6);
}

static inline void store_color(uint8_t *out, ColorLane y, ColorLane u, ColorLane v, ColorLane a) {
  ColorLane luma = product(y, 19077);
  ColorLane r = channel(luma, product(v, 26149), QW_COLOR(set1_epi16)(14234));
  ColorLane g = channel(luma, QW_COLOR(set1_epi16)(8708),
                        QW_COLOR(add_epi16)(product(u, 6419), product(v, 13320)));
  ColorLane b = channel(luma, product(u, 33050), QW_COLOR(set1_epi16)(17685));
  ColorLane rg = interleave(r, g);
  ColorLane ba = interleave(b, a);
  ColorLane first = QW_COLOR(unpacklo_epi16)(rg, ba);
  ColorLane second = QW_COLOR(unpackhi_epi16)(rg, ba);
#if defined(__AVX2__)
  ColorLane low = _mm256_permute2x128_si256(first, second, 0x20);
  ColorLane high = _mm256_permute2x128_si256(first, second, 0x31);
  memcpy(out, &low, 32);
  memcpy(out + 32, &high, 32);
#else
  memcpy(out, &first, 16);
  memcpy(out + 16, &second, 16);
#endif
}
#undef QW_COLOR

static inline void color16(uint8_t *dest, const uint8_t *y, uint8x16_t u,
                           uint8x16_t v, int n, const uint8_t *alpha) {
  uint8_t tail[64];
  uint8_t *out = n >= 16 ? dest : tail;
  __m128i yy, uu, vv, aa = _mm_set1_epi8(-1);
  if (alpha) {
    if (n >= 16) memcpy(&aa, alpha, 16);
    else memcpy(&aa, alpha, (size_t)n);
  }
  memcpy(&yy, y, 16);
  memcpy(&uu, &u, 16);
  memcpy(&vv, &v, 16);
#if defined(__AVX2__)
  store_color(out, _mm256_slli_epi16(_mm256_cvtepu8_epi16(yy), 8),
              _mm256_slli_epi16(_mm256_cvtepu8_epi16(uu), 8),
              _mm256_slli_epi16(_mm256_cvtepu8_epi16(vv), 8), _mm256_cvtepu8_epi16(aa));
#else
  __m128i zero = _mm_setzero_si128();
  store_color(out, _mm_unpacklo_epi8(zero, yy), _mm_unpacklo_epi8(zero, uu),
              _mm_unpacklo_epi8(zero, vv), _mm_unpacklo_epi8(aa, zero));
  store_color(out + 32, _mm_unpackhi_epi8(zero, yy), _mm_unpackhi_epi8(zero, uu),
              _mm_unpackhi_epi8(zero, vv), _mm_unpackhi_epi8(aa, zero));
#endif
  if (n < 16) memcpy(dest, tail, n * 4);
}
#endif

#ifdef QW_COLOR_ROWS
void QW_COLOR_ROWS(Planes p, int pitch, uint8_t *out, size_t stride, int width,
                   int height, int start, const uint8_t *alpha) {
  color_rows(p, pitch, out, stride, width, height, start, alpha);
}
#endif
