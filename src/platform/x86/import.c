/* SPDX-License-Identifier: Apache-2.0 */
/* Dispatch at image boundaries to keep processor checks outside the loops. */
#include "platform/x86/dispatch.h"
#include "vp8/analyze.h"
#include "vp8/convert.h"

#define QW_KERNELS(name) \
  extern __typeof__(name) name##_base, name##_sse41, name##_avx2; \
  static __typeof__(name) *const name##_impl[] = { \
    name##_base, name##_sse41, name##_avx2 \
  }

QW_KERNELS(qw_import);
QW_KERNELS(qw_import_mapped);
QW_KERNELS(qw_analyze);

int qw_import(const uint8_t *rgba, size_t stride, int width, int height,
              int workers, uint8_t *y, uint8_t *u, uint8_t *v, uint8_t *a) {
  return qw_import_impl[qw_x86_level()](rgba, stride, width, height, workers,
                                         y, u, v, a);
}

int qw_import_mapped(const uint8_t *rgba, size_t stride, int width, int height,
                     int workers, uint8_t *y, uint8_t *u, uint8_t *v, uint8_t *a,
                     const uint8_t *table) {
  return qw_import_mapped_impl[qw_x86_level()](rgba, stride, width, height, workers,
                                                y, u, v, a, table);
}

qw_status qw_analyze(qw_workspace *mem, int workers, const uint8_t *y,
                      const uint8_t *u, const uint8_t *v, int width, int height,
                      int quality, qw_settings *settings, qw_choice *blocks) {
  return qw_analyze_impl[qw_x86_level()](mem, workers, y, u, v, width, height,
                                         quality, settings, blocks);
}
