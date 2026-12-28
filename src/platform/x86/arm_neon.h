/* SPDX-License-Identifier: Apache-2.0 */
#ifndef QUICKWEBP_X86_NEON_H
#define QUICKWEBP_X86_NEON_H
#ifdef _MSC_VER
/* Declare clang-cl intrinsics before SIMDe defines aliases such as __crc32b. */
#include <intrin.h>
#endif
#define SIMDE_ARM_NEON_A32V7_ENABLE_NATIVE_ALIASES
#define SIMDE_ARM_NEON_A32V8_ENABLE_NATIVE_ALIASES
#define SIMDE_ARM_NEON_A64V8_ENABLE_NATIVE_ALIASES
#include <simde/arm/neon.h>

/* SSE2 pavgb rounds up. Subtract the low bit of each sum to get the
 * truncating mean without widening either input or falling back to a loop. */
static inline uint8x16_t qw_x86_average(uint8x16_t a, uint8x16_t b) {
  uint8x16_t odd = vandq_u8(veorq_u8(a, b), vdupq_n_u8(1));
  return vsubq_u8(vrhaddq_u8(a, b), odd);
}
#undef vhaddq_u8
#define vhaddq_u8(a, b) qw_x86_average((a), (b))

/* Shift the unsigned interval into [-128,127], use signed saturating
 * addition, then undo the bias. SIMDe's generic mixed-signedness add
 * widens or iterates each lane; SSE2 has a saturating byte add directly. */
static inline uint8x16_t qw_x86_saturating_add(uint8x16_t a, int8x16_t b) {
  const uint8x16_t bias = vdupq_n_u8(128);
  const int8x16_t biased = vreinterpretq_s8_u8(veorq_u8(a, bias));
  return veorq_u8(vreinterpretq_u8_s8(vqaddq_s8(biased, b)), bias);
}
#undef vsqaddq_u8
#define vsqaddq_u8(a, b) qw_x86_saturating_add((a), (b))

#if defined(SIMDE_X86_SSSE3_NATIVE) && !defined(SIMDE_X86_GFNI_NATIVE)
/* SSSE3 can look up the leading-zero count for each four-bit nibble in
 * parallel. SIMDe otherwise computes CLZ separately for every byte. */
static inline uint8x16_t qw_x86_clz_u8(uint8x16_t a) {
  const __m128i nibbles = _mm_set1_epi8(15);
  const __m128i table = _mm_setr_epi8(4, 3, 2, 2, 1, 1, 1, 1,
                                     0, 0, 0, 0, 0, 0, 0, 0);
  const __m128i x = simde_uint8x16_to_m128i(a);
  const __m128i hi = _mm_and_si128(_mm_srli_epi16(x, 4), nibbles);
  const __m128i lo = _mm_and_si128(x, nibbles);
  const __m128i high = _mm_shuffle_epi8(table, hi);
  const __m128i low = _mm_add_epi8(_mm_shuffle_epi8(table, lo), _mm_set1_epi8(4));
  const __m128i zero = _mm_cmpeq_epi8(hi, _mm_setzero_si128());
  return simde_uint8x16_from_m128i(_mm_or_si128(_mm_and_si128(zero, low),
                                                _mm_andnot_si128(zero, high)));
}
#undef vclzq_u8
#define vclzq_u8(a) qw_x86_clz_u8((a))

/* Recursively combine the two byte/halfword counts. Choose the low half
 * only if the upper half has no set bits. */
static inline uint16x8_t qw_x86_clz_u16(uint16x8_t a) {
  const uint16x8_t counts = vreinterpretq_u16_u8(qw_x86_clz_u8(vreinterpretq_u8_u16(a)));
  const uint16x8_t hi = vshrq_n_u16(counts, 8);
  const uint16x8_t lo = vandq_u16(counts, vdupq_n_u16(255));
  return vbslq_u16(vceqq_u16(hi, vdupq_n_u16(8)), vaddq_u16(lo, vdupq_n_u16(8)), hi);
}
static inline uint32x4_t qw_x86_clz_u32(uint32x4_t a) {
  const uint32x4_t counts = vreinterpretq_u32_u16(qw_x86_clz_u16(vreinterpretq_u16_u32(a)));
  const uint32x4_t hi = vshrq_n_u32(counts, 16);
  const uint32x4_t lo = vandq_u32(counts, vdupq_n_u32(65535));
  return vbslq_u32(vceqq_u32(hi, vdupq_n_u32(16)), vaddq_u32(lo, vdupq_n_u32(16)), hi);
}
#undef vclzq_u16
#define vclzq_u16(a) qw_x86_clz_u16((a))
#undef vclzq_s16
#define vclzq_s16(a) vreinterpretq_s16_u16(qw_x86_clz_u16(vreinterpretq_u16_s16((a))))
#undef vclzq_u32
#define vclzq_u32(a) qw_x86_clz_u32((a))
#endif
#endif
