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
#endif
