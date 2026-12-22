/* Supplement wall time with the entire process's accumulated CPU time.
 * This is a separate build. No call to the process clock in timer.c. */
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

typedef size_t (*encode_fn)(void*, int, const uint8_t*, int, int, uint8_t**);
typedef void (*release_fn)(int, uint8_t*);
typedef int (*decode_fn)(void*, int, const uint8_t*, size_t, int, int,
                         uint8_t*);

typedef struct {
  encode_fn encode;
  release_fn release;
  decode_fn decode;
  void* ctx;
  int mode;
} implementation;

static uint64_t cpu_ns(void) {
  struct timespec t;
  if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t)) return UINT64_MAX;
  return (uint64_t)t.tv_sec * 1000000000ull + t.tv_nsec;
}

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
