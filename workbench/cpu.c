/* Supplement wall time with the entire process's accumulated CPU time.
 * This is a separate build. No call to the process clock in timer.c. */
#include <string.h>

#include "cpu.h"

int measure_work(const implementation* c, const uint8_t* rgba, int w, int h,
                 const uint8_t* webp, size_t bytes, uint8_t* out, int loops,
                 uint64_t* elapsed) {
  const size_t size = (size_t)w * h * 4;
  if (webp) memset(out, 0x5a, size);
  const uint64_t from = cpu_ns();
  const uint64_t start = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
  if (webp) {
    for (int i = 0; i < loops; i++)
      if (!c->decode(c->ctx, c->mode, webp, bytes, w, h, out)) return 0;
  } else {
    for (int i = 0; i < loops; i++) {
      uint8_t* encoded = NULL;
      size_t n = c->encode(c->ctx, c->mode, rgba, w, h, &encoded);
      if (!n || !encoded) return 0;
      c->release(c->mode, encoded);
      if (n != bytes) return 0;
    }
  }
  const uint64_t wall = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
  const uint64_t to = cpu_ns();
  if (from == UINT64_MAX || to == UINT64_MAX || from > to) return 0;
  elapsed[0] = wall - start;
  elapsed[1] = to - from;
  return !webp || !memcmp(rgba, out, size);
}
