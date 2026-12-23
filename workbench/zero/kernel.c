#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#include "compare.h"
/* Stand-alone 16-pixel control for the two 64-pixel experiments. */
static inline uint16_t equality16(const uint32_t* a, const uint32_t* b) {
  return vaddvq_u16(sixteen_flags(a, b));
}

#define LEAF(name, body)                                                     \
  __attribute__((noinline)) uint64_t name(const void* data, size_t len) {    \
    if (len < 256) return 0;                                                 \
    const uint32_t* a = data;                                                \
    const uint32_t* b = (const uint32_t*)((const uint8_t*)data + len - 256); \
    return (body);                                                           \
  }

LEAF(intrinsics, flags64(a, b))
LEAF(pairwise, pair64(a, b))
LEAF(current, (uint64_t)equality16(a, b) |
                  ((uint64_t)equality16(a + 16, b + 16) << 16) |
                  ((uint64_t)equality16(a + 32, b + 32) << 32) |
                  ((uint64_t)equality16(a + 48, b + 48) << 48))

typedef uint64_t (*mask_fn)(const void*, size_t);
uint64_t measure(mask_fn fn, const uint8_t* src, size_t span, size_t step,
                 int count, int reps, uint64_t* result) {
  uint64_t sum = 0;
  uint64_t start = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
  for (int j = 0; j < reps; j++) {
    for (int k = 0; k < count; k++) sum += fn(src + step * k, span);
  }
  uint64_t dt = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - start;
  *result = sum;
  return dt;
}

#define DUAL(name, method)                                         \
  __attribute__((noinline)) NeighborMasks name(const void* data,   \
                                               const void* top) {  \
    const uint32_t* left = data;                                   \
    const uint32_t* p = left + 1;                                  \
    const NeighborMasks masks = {method(p, left),                  \
                                 method(p, (const uint32_t*)top)}; \
    return masks;                                                  \
  }

static inline uint64_t original64(const uint32_t* a, const uint32_t* b) {
  return (uint64_t)equality16(a, b) |
         ((uint64_t)equality16(a + 16, b + 16) << 16) |
         ((uint64_t)equality16(a + 32, b + 32) << 32) |
         ((uint64_t)equality16(a + 48, b + 48) << 48);
}

DUAL(dual_current, original64)
DUAL(dual_intrinsics, flags64)
DUAL(dual_pairwise, pair64)

typedef NeighborMasks (*dual_fn)(const void*, const void*);
uint64_t measure_dual(dual_fn fn, const uint8_t* src, size_t width, size_t step,
                      int count, int reps, NeighborMasks* result) {
  NeighborMasks sum = {0, 0};
  uint64_t start = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
  for (int j = 0; j < reps; j++) {
    for (int k = 0; k < count; k++) {
      const uint8_t* top = src + step * k;
      NeighborMasks masks = fn(top + width * 4 - 4, top);
      sum.left += masks.left;
      sum.top += masks.top;
    }
  }
  uint64_t dt = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - start;
  *result = sum;
  return dt;
}
