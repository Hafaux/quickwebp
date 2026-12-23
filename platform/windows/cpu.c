/* SPDX-License-Identifier: Apache-2.0
 * Compile this probe for baseline x86-64, even for an AVX2 build. A virtual
 * Windows environment can report different features than the executing CPU. */
#include <cpuid.h>
#include <immintrin.h>

#if defined(__SSE3__) || defined(__AVX__)
#error The CPU probe must run on a baseline SSE2 processor
#endif

#ifdef _WIN32
#define EXPORT __declspec(dllexport)
#else
#define EXPORT __attribute__((visibility("default")))
#endif

/* XGETBV is legal only after checking CPUID's OSXSAVE flag. */
__attribute__((target("xsave"))) static unsigned vector_state(void) {
  return (unsigned)_xgetbv(0);
}

/* 0 = base x64, 1 = SSSE3, 2 = AVX2. Check all of the extra instructions
 * compilers enable with -mssse3 or -mavx2, including POPCNT. */
EXPORT int qw_cpu_level(void) {
  unsigned eax, ebx, ecx, edx;
  if (!__get_cpuid(1, &eax, &ebx, &ecx, &edx)) return 0;
  const unsigned ssse3 = bit_SSE3 | bit_SSSE3;
  if ((ecx & ssse3) != ssse3) return 0;
  const unsigned avx =
      bit_SSE4_1 | bit_SSE4_2 | bit_POPCNT | bit_XSAVE | bit_OSXSAVE | bit_AVX;
  if ((ecx & avx) != avx) return 1;
  if (!__get_cpuid_count(7, 0, &eax, &ebx, &ecx, &edx) || !(ebx & bit_AVX2))
    return 1;
  /* The OS must preserve both XMM and YMM state. */
  return (vector_state() & 6u) == 6u ? 2 : 1;
}
