/* SPDX-License-Identifier: Apache-2.0 */
/* A baseline CPU probe for an executable or archive with several versions
 * of its pixel kernels. No dynamic loader or auxiliary DLL is needed. */
#include "platform/x86/dispatch.h"
#include <stdatomic.h>
#include "cpu_features.h"

int qw_x86_level(void) {
  static atomic_int cached;
  int level = atomic_load_explicit(&cached, memory_order_relaxed);
  if (level) return level - 1;
  level = qw_detect_x86(QW_SSE41);
  atomic_store_explicit(&cached, 1 + level, memory_order_relaxed);
  return level;
}
