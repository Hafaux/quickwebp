/* SPDX-License-Identifier: Apache-2.0
 * Compile the CPU check at the baseline ISA in both the static dispatcher
 * and the optional shared-library selector. */
#ifndef QUICKWEBP_X86_FEATURES_H
#define QUICKWEBP_X86_FEATURES_H

#if defined(_MSC_VER)
#include <intrin.h>
#else
#include <cpuid.h>
#include <immintrin.h>
#endif

#if defined(__AVX__) || defined(__SSE3__)
#error "Compile the x86 dispatcher for baseline x86-64."
#endif

#if defined(_MSC_VER)
static unsigned qw_cpuid(int leaf, int reg) {
  int out[4];
  __cpuidex(out, leaf, 0);
  return (unsigned)out[reg];
}
static unsigned qw_xcr0(void) { return (unsigned)_xgetbv(0); }
#else
static unsigned qw_cpuid(int leaf, int reg) {
  unsigned out[4];
  __cpuid_count(leaf, 0, out[0], out[1], out[2], out[3]);
  return out[reg];
}
__attribute__((target("xsave"))) static unsigned qw_xcr0(void) {
  return (unsigned)_xgetbv(0);
}
#endif

/* The shared-library fallback uses SSSE3. In-process kernels require
 * SSE4.1. Both paths require SSE4.2 and POPCNT before entering AVX2 code. */
enum { QW_SSSE3 = (1u << 0) | (1u << 9), QW_SSE41 = QW_SSSE3 | (1u << 19) };

static inline int qw_detect_x86(unsigned middle) {
  const unsigned maximum = qw_cpuid(0, 0);
  if (!maximum) return 0;
  const unsigned ecx = qw_cpuid(1, 2);
  if ((ecx & middle) != middle) return 0;
  /* Check XSAVE, OSXSAVE, AVX and AVX2 before executing XGETBV. Both XMM
   * and YMM state must be enabled by the operating system. */
  const unsigned avx = QW_SSE41 | (1u << 20) | (1u << 23) | (7u << 26);
  if (maximum < 7 || (ecx & avx) != avx ||
      !(qw_cpuid(7, 1) & (1u << 5))) return 1;
  return (qw_xcr0() & 6u) == 6u ? 2 : 1;
}

#endif
