/* SPDX-License-Identifier: Apache-2.0 */
/* Stay at baseline x86-64 until both CPU and OS support are known.
 * All the per-row and per-block calls stay within the selected tier. */
#include <stdatomic.h>
#include "cpu_features.h"
#include "core/frame.h"
#ifndef QUICKWEBP_NO_LOSSY
#include "vp8/convert.h"
#include "vp8/write_planes.h"
#endif

static inline int qw_x86_level(void) {
  static atomic_int cached;
  int level = atomic_load_explicit(&cached, memory_order_relaxed);
  if (level) return level - 1;
  level = qw_detect_x86(QW_SSE41);
  atomic_store_explicit(&cached, 1 + level, memory_order_relaxed);
  return level;
}

#define QW_KERNELS(name)                                          \
  extern __typeof__(name) name##_base, name##_sse41, name##_avx2; \
  static __typeof__(name) *const name##_impl[] = {name##_base, name##_sse41, name##_avx2}

#ifndef QUICKWEBP_NO_LOSSY
QW_KERNELS(qw_import);
QW_KERNELS(qw_analyze);

int qw_import(const uint8_t *rgba, size_t stride, int width, int height, int workers,
              uint8_t *y, uint8_t *u, uint8_t *v, uint8_t *a) {
  return qw_import_impl[qw_x86_level()](rgba, stride, width, height, workers, y, u, v, a);
}

qw_status qw_analyze(qw_workspace *mem, int workers, const uint8_t *y, const uint8_t *u,
                     const uint8_t *v, int width, int height, int quality,
                     qw_settings *settings, qw_choice *blocks) {
  return qw_analyze_impl[qw_x86_level()](mem, workers, y, u, v, width, height, quality,
                                         settings, blocks);
}

QW_KERNELS(qw_encode_mask);

uint8_t *qw_encode_mask(const uint8_t *alpha, int w, int h, int workers, qw_mask_search search,
                        uint32_t limit, uint32_t *bytes) {
  return qw_encode_mask_impl[qw_x86_level()](alpha, w, h, workers, search, limit, bytes);
}

QW_KERNELS(qw_vp8_write);
QW_KERNELS(qw_vp8_write_from);
QW_KERNELS(qw_vp8_hide);
QW_KERNELS(qw_vp8_write_planes);

qw_status qw_vp8_write(qw_workspace *mem, int workers, int dense, const uint8_t *rgba,
                       int width, int height, size_t stride, int quality,
                       const uint8_t *alpha_lut, uint8_t **out, size_t *out_size) {
  return qw_vp8_write_impl[qw_x86_level()](mem, workers, dense, rgba, width, height, stride,
                                           quality, alpha_lut, out, out_size);
}

qw_status qw_vp8_write_from(qw_workspace *mem, int workers, int dense, const void *source,
                            qw_vp8_import *load, int width, int height, int quality,
                            uint8_t **out, size_t *out_size) {
  return qw_vp8_write_from_impl[qw_x86_level()](mem, workers, dense, source, load, width,
                                                height, quality, out, out_size);
}

void qw_vp8_hide(uint8_t *y, uint8_t *u, uint8_t *v, const uint8_t *alpha, int width,
                 int height, int workers, uint8_t *coverage) {
  qw_vp8_hide_impl[qw_x86_level()](y, u, v, alpha, width, height, workers, coverage);
}

qw_planes_result qw_vp8_write_planes(int workers, const qw_vp8_planes *planes, uint8_t **out,
                                     size_t *out_size, qw_status *status) {
  return qw_vp8_write_planes_impl[qw_x86_level()](workers, planes, out, out_size, status);
}
#endif

#if !defined(QUICKWEBP_NO_LOSSY) && !defined(QUICKWEBP_NO_DECODE)
QW_KERNELS(qw_vp8l_mask);

qw_status qw_vp8l_mask(qw_workspace *mem, int workers, const uint8_t *src, size_t bytes,
                       uint8_t *mask, int width, int height) {
  return qw_vp8l_mask_impl[qw_x86_level()](mem, workers, src, bytes, mask, width, height);
}

QW_KERNELS(qw_vp8_read);
QW_KERNELS(qw_vp8_check);

qw_status qw_vp8_read(qw_workspace *mem, int workers, const qw_frame *frame, uint8_t *rgba,
                      size_t stride, qw_alpha *alpha) {
  return qw_vp8_read_impl[qw_x86_level()](mem, workers, frame, rgba, stride, alpha);
}

qw_status qw_vp8_check(const qw_frame *frame) {
  return qw_vp8_check_impl[qw_x86_level()](frame);
}
#endif

#ifndef QUICKWEBP_NO_LOSSLESS
QW_KERNELS(qw_vp8l_write);

qw_status qw_vp8l_write(qw_workspace *mem, int workers, int level, const uint8_t *rgba,
                        int width, int height, size_t stride, uint8_t **out,
                        size_t *out_size) {
  return qw_vp8l_write_impl[qw_x86_level()](mem, workers, level, rgba, width, height, stride,
                                            out, out_size);
}
#endif

#if !defined(QUICKWEBP_NO_LOSSLESS) && !defined(QUICKWEBP_NO_DECODE)
QW_KERNELS(qw_vp8l_read);
QW_KERNELS(qw_vp8l_check);

qw_status qw_vp8l_read(qw_workspace *mem, int workers, const qw_frame *frame, uint8_t *rgba,
                       size_t stride) {
  return qw_vp8l_read_impl[qw_x86_level()](mem, workers, frame, rgba, stride);
}

qw_status qw_vp8l_check(qw_workspace *mem, const qw_frame *frame) {
  return qw_vp8l_check_impl[qw_x86_level()](mem, frame);
}
#endif
