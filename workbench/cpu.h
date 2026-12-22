/* Native timing ABI shared by the per-image and sequence runners. */
#ifndef QUICKWEBP_WORKBENCH_CPU_H
#define QUICKWEBP_WORKBENCH_CPU_H
#include <stddef.h>
#include <stdint.h>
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

#endif
