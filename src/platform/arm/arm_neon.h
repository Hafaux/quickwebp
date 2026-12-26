/* SPDX-License-Identifier: Apache-2.0
 * The codec uses the dot product instructions, which are optional before
 * Armv8.4. Provide them for baseline Armv8 processors such as Cortex-A72.
 * Build with a QUICKWEBP_CPU that has the instructions to use them. */
#ifndef QUICKWEBP_LINUX_ARM_NEON_H
#define QUICKWEBP_LINUX_ARM_NEON_H

#include_next <arm_neon.h>

#ifndef __ARM_FEATURE_DOTPROD
static inline uint32x4_t quick_vdotq_u32(uint32x4_t sum, uint8x16_t a,
                                         uint8x16_t b) {
  const uint16x8_t low = vmull_u8(vget_low_u8(a), vget_low_u8(b));
  const uint16x8_t high = vmull_high_u8(a, b);
  return vaddq_u32(sum, vpaddq_u32(vpaddlq_u16(low), vpaddlq_u16(high)));
}
static inline uint32x2_t quick_vdot_u32(uint32x2_t sum, uint8x8_t a,
                                        uint8x8_t b) {
  const uint32x4_t pairs = vpaddlq_u16(vmull_u8(a, b));
  return vadd_u32(sum, vpadd_u32(vget_low_u32(pairs), vget_high_u32(pairs)));
}
#undef vdotq_u32 /* Some headers define them as macros. */
#undef vdot_u32
#define vdotq_u32 quick_vdotq_u32
#define vdot_u32 quick_vdot_u32
#endif

#endif
