/* Compare the dot product fallback with plain integer arithmetic. */
#undef __ARM_FEATURE_DOTPROD
#include <arm_neon.h>
#include <assert.h>
#include <stdio.h>

int main(void) {
  uint32_t seed = 71;
  for (int round = 0; round < 100000; ++round) {
    uint8_t a[16], b[16];
    uint32_t sum[4], wide[4], narrow[2];
    for (int i = 0; i < 16; ++i) {
      seed = seed * 1664525u + 1013904223u;
      /* Include the largest products in every position. */
      a[i] = round < 4 ? 255 : (uint8_t)(seed >> 24);
      b[i] = round < 4 ? 255 : (uint8_t)(seed >> 16);
      sum[i & 3] = seed;
    }
    vst1q_u32(wide, vdotq_u32(vld1q_u32(sum), vld1q_u8(a), vld1q_u8(b)));
    vst1_u32(narrow, vdot_u32(vld1_u32(sum), vld1_u8(a), vld1_u8(b)));
    for (int i = 0; i < 4; ++i) {
      uint32_t expected = sum[i];
      for (int k = 4 * i; k < 4 * i + 4; ++k) expected += (uint32_t)a[k] * b[k];
      assert(wide[i] == expected);
      if (i < 2) assert(narrow[i] == expected);
    }
  }
  puts("Verified dot products.");
  return 0;
}
