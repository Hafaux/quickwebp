/* Three independent input rows of residuals, plus the preceding RGBA row.
 * The decoder has separate input and output buffers and nonoverlapping rows. */
#include <stdatomic.h>

extern uint64_t quickwebp_zero_rows(uint8_t* d0, uint8_t* d1, uint8_t* d2,
                                    const uint8_t* above, const uint8_t* r0,
                                    const uint8_t* r1, const uint8_t* r2,
                                    const uint8_t* permutations);

const uint8_t quickwebp_row_masks[32] = {
    2, 1,   0, 3,   6, 5,   4, 7,   10, 9,   8, 11,  14, 13,  12, 15,
    1, 255, 1, 255, 5, 255, 5, 255, 9,  255, 9, 255, 13, 255, 13, 255};

#if ROW_CASE == 3
_Atomic uint64_t quickwebp_row_blocks;
uint64_t row_blocks_reset(void) {
  return atomic_exchange_explicit(&quickwebp_row_blocks, 0,
                                  memory_order_relaxed);
}
#endif

static inline void restore_rows(uint8_t* dst, size_t stride, const uint32_t* in,
                                int w) {
#if ROW_CASE == 3
  atomic_fetch_add_explicit(&quickwebp_row_blocks, 1, memory_order_relaxed);
#endif
#if ROW_CASE == 1
  const uint8x16_t rb = vld1q_u8(quickwebp_row_masks);
  const uint8x16_t green = vld1q_u8(quickwebp_row_masks + 16);
#pragma clang loop unroll(full)
  for (int i = 0; i < 64; i += 4) {
    uint8x16_t sum = vld1q_u8(dst - stride + i * 4);
#pragma clang loop unroll(full)
    for (int j = 0; j < 3; j++) {
      const uint8x16_t p = vld1q_u8((const uint8_t*)(in + j * w + i));
      sum = vaddq_u8(sum, vaddq_u8(vqtbl1q_u8(p, rb), vqtbl1q_u8(p, green)));
      vst1q_u8(dst + stride * j + i * 4, sum);
    }
  }
#else
  quickwebp_zero_rows(dst, dst + stride, dst + stride * 2, dst - stride,
                      (const uint8_t*)in, (const uint8_t*)(in + w),
                      (const uint8_t*)(in + 2 * w), quickwebp_row_masks);
#endif
}
