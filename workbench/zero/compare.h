#include <arm_neon.h>
#include <stddef.h>

/* Compare 64 32-bit pixels. The two ranges can overlap. */
extern uint64_t quickwebp_zero_equal64(const void* bytes, size_t span);

static inline uint16x8_t sixteen_flags(const uint32_t* a, const uint32_t* b) {
  const uint32x4_t e0 = vceqq_u32(vld1q_u32(a), vld1q_u32(b));
  const uint32x4_t e1 = vceqq_u32(vld1q_u32(a + 4), vld1q_u32(b + 4));
  const uint32x4_t e2 = vceqq_u32(vld1q_u32(a + 8), vld1q_u32(b + 8));
  const uint32x4_t e3 = vceqq_u32(vld1q_u32(a + 12), vld1q_u32(b + 12));
  const uint16x8_t lo =
      vuzp1q_u16(vreinterpretq_u16_u32(e0), vreinterpretq_u16_u32(e1));
  const uint16x8_t hi =
      vuzp1q_u16(vreinterpretq_u16_u32(e2), vreinterpretq_u16_u32(e3));
  const uint16x8_t weights = {0x0101, 0x0202, 0x0404, 0x0808,
                              0x1010, 0x2020, 0x4040, 0x8080};
  const uint8x16_t both =
      vtrn1q_u8(vreinterpretq_u8_u16(lo), vreinterpretq_u8_u16(hi));
  return vandq_u16(vreinterpretq_u16_u8(both), weights);
}

static inline uint64_t flags64(const uint32_t* a, const uint32_t* b) {
  uint16x4_t v = vdup_n_u16(0);
  v = vset_lane_u16(vaddvq_u16(sixteen_flags(a, b)), v, 0);
  v = vset_lane_u16(vaddvq_u16(sixteen_flags(a + 16, b + 16)), v, 1);
  v = vset_lane_u16(vaddvq_u16(sixteen_flags(a + 32, b + 32)), v, 2);
  v = vset_lane_u16(vaddvq_u16(sixteen_flags(a + 48, b + 48)), v, 3);
  return vget_lane_u64(vreinterpret_u64_u16(v), 0);
}

/* This alternative uses pairwise sums. Zero 0.14.2's NEON verifier
 * rejects the ADDP instruction, so it remains a separate C candidate. */
static inline uint8x16_t byte_flags(const uint32_t* a, const uint32_t* b) {
  const uint32x4_t e0 = vceqq_u32(vld1q_u32(a), vld1q_u32(b));
  const uint32x4_t e1 = vceqq_u32(vld1q_u32(a + 4), vld1q_u32(b + 4));
  const uint32x4_t e2 = vceqq_u32(vld1q_u32(a + 8), vld1q_u32(b + 8));
  const uint32x4_t e3 = vceqq_u32(vld1q_u32(a + 12), vld1q_u32(b + 12));
  const uint16x8_t lo =
      vuzp1q_u16(vreinterpretq_u16_u32(e0), vreinterpretq_u16_u32(e1));
  const uint16x8_t hi =
      vuzp1q_u16(vreinterpretq_u16_u32(e2), vreinterpretq_u16_u32(e3));
  const uint8x16_t weights = {1, 2, 4, 8, 16, 32, 64, 128,
                              1, 2, 4, 8, 16, 32, 64, 128};
  return vandq_u8(vuzp1q_u8(vreinterpretq_u8_u16(lo), vreinterpretq_u8_u16(hi)),
                  weights);
}
static inline uint64_t pair64(const uint32_t* a, const uint32_t* b) {
  uint8x16_t lo = vpaddq_u8(byte_flags(a, b), byte_flags(a + 16, b + 16));
  uint8x16_t hi =
      vpaddq_u8(byte_flags(a + 32, b + 32), byte_flags(a + 48, b + 48));
  uint8x16_t both = vpaddq_u8(lo, hi);
  both = vpaddq_u8(both, both);
  return vgetq_lane_u64(vreinterpretq_u64_u8(both), 0);
}

typedef struct {
  uint64_t left;
  uint64_t top;
} NeighborMasks;
extern NeighborMasks quickwebp_zero_neighbors(const void* left,
                                              const void* top);

/* Original implementation on Apple Silicon. */
static inline uint64_t baseline64(const uint32_t* a, const uint32_t* b) {
  uint64_t mask = 0;
#pragma clang loop unroll(full)
  for (int j = 0; j < 64; j += 16) {
    const uint32x4_t weights = {1, 2, 4, 8};
    uint32x4_t bits = vdupq_n_u32(0);
    for (int i = 0; i < 16; i += 4) {
      const uint32x4_t equal =
          vceqq_u32(vld1q_u32(a + j + i), vld1q_u32(b + j + i));
      bits =
          vorrq_u32(bits, vandq_u32(equal, vshlq_u32(weights, vdupq_n_s32(i))));
    }
    mask |= (uint64_t)vaddvq_u32(bits) << j;
  }
  return mask;
}
