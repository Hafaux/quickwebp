/* Time the complete native call, including native output release on encode.
 * All codecs go through the same indirect call from warmed caller contexts.
 * Input loading, the Python runtime and pixel comparisons stay outside. */
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
typedef size_t (*encode_fn)(void*, int, const uint8_t*, int, int, uint8_t**);
typedef void (*release_fn)(int, uint8_t*);
typedef int (*decode_fn)(void*, int, const uint8_t*, size_t, int, int,
                         uint8_t*);

uint64_t time_encode(encode_fn encode, release_fn release, void* ctx, int mode,
                     const uint8_t* rgba, int w, int h, size_t expected,
                     int count) {
  const uint64_t start = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
  for (int i = 0; i < count; ++i) {
    uint8_t* ptr = NULL;
    const size_t size = encode(ctx, mode, rgba, w, h, &ptr);
    if (!size || !ptr) return UINT64_MAX;
    release(mode, ptr);
    if (size != expected) return UINT64_MAX;
  }
  return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - start;
}
uint64_t time_decode(decode_fn decode, void* ctx, int mode,
                     const uint8_t* payload, size_t len, int w, int h,
                     uint8_t* out, const uint8_t* rgba, int count) {
  const size_t size = (size_t)w * h * 4;
  memset(out, 0xa5, size);
  const uint64_t start = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
  for (int i = 0; i < count; ++i) {
    if (!decode(ctx, mode, payload, len, w, h, out)) return UINT64_MAX;
  }
  const uint64_t duration = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - start;
  if (memcmp(out, rgba, size)) return UINT64_MAX;
  return duration;
}
