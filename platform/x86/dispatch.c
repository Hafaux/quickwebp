/* SPDX-License-Identifier: Apache-2.0 */
/* A baseline CPU probe for an executable or archive with several versions
 * of its pixel kernels. No dynamic loader or auxiliary DLL is needed. */
#include "platform/x86/dispatch.h"
#include <stdatomic.h>
#include <stdint.h>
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
static unsigned capabilities(int leaf, int reg) {
  int out[4];
  __cpuidex(out, leaf, 0);
  return (unsigned)out[reg];
}
static unsigned vector_state(void) { return (unsigned)_xgetbv(0); }
#else
static unsigned capabilities(int leaf, int reg) {
  unsigned out[4];
  __cpuid_count(leaf, 0, out[0], out[1], out[2], out[3]);
  return out[reg];
}
__attribute__((target("xsave"))) static unsigned vector_state(void) {
  return (unsigned)_xgetbv(0);
}
#endif

static int probe(void) {
  const unsigned maximum = capabilities(0, 0);
  if (!maximum) return 0;
  const unsigned ecx = capabilities(1, 2);
  const unsigned sse41 = (1u << 0) | (1u << 9) | (1u << 19);
  if ((ecx & sse41) != sse41) return 0;
  /* SSE4.2, POPCNT, XSAVE, OSXSAVE, AVX and AVX2. Never execute XGETBV
   * unless the OS has enabled extended register state management. */
  const unsigned avx = (1u << 20) | (1u << 23) | (7u << 26);
  if (maximum < 7 || (ecx & avx) != avx ||
      !(capabilities(7, 1) & (1u << 5))) return 1;
  return (vector_state() & 6u) == 6u ? 2 : 1;
}

int qw_x86_level(void) {
  static atomic_int cached;
  int level = atomic_load_explicit(&cached, memory_order_relaxed);
  if (level) return level - 1;
  level = probe();
  atomic_store_explicit(&cached, 1 + level, memory_order_relaxed);
  return level;
}
