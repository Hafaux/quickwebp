#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
static inline uint64_t ticks_ns(void) {
  LARGE_INTEGER ticks, freq;
  QueryPerformanceFrequency(&freq);
  QueryPerformanceCounter(&ticks);
  const uint64_t t = (uint64_t)ticks.QuadPart;
  const uint64_t f = (uint64_t)freq.QuadPart;
  return (t / f) * 1000000000 + (t % f) * 1000000000 / f;
}
#define clock_gettime_nsec_np(id) ticks_ns()
#include "../timer.c"
#include "../../bridge.c"
