/* SPDX-License-Identifier: Apache-2.0 */
#include "cpu_features.h"

#ifdef _WIN32
#define EXPORT __declspec(dllexport)
#else
#define EXPORT __attribute__((visibility("default")))
#endif

/* 0 = SSE2, 1 = SSSE3, 2 = AVX2. */
EXPORT int qw_cpu_level(void) {
  return qw_detect_x86(QW_SSSE3);
}
