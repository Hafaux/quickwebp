/* SPDX-License-Identifier: Apache-2.0 */
/* Select the whole hot codec stage once at its public-internal entry point.
 * These wrappers always compile for the baseline ISA. */
#include "core/frame.h"
#include "platform/x86/dispatch.h"

#define QW_KERNELS(name) \
  extern __typeof__(name) name##_base, name##_sse41, name##_avx2; \
  static __typeof__(name) *const name##_impl[] = { \
      name##_base, name##_sse41, name##_avx2 \
  }

#if !defined(QUICKWEBP_NO_LOSSY) && !defined(QUICKWEBP_NO_DECODE)
QW_KERNELS(qw_vp8_read);
QW_KERNELS(qw_vp8_check);

qw_status qw_vp8_read(qw_workspace *mem, int workers, const qw_frame *frame,
                      uint8_t *rgba, size_t stride, qw_alpha *alpha) {
  return qw_vp8_read_impl[qw_x86_level()](mem, workers, frame, rgba, stride, alpha);
}

qw_status qw_vp8_check(const qw_frame *frame) {
  return qw_vp8_check_impl[qw_x86_level()](frame);
}
#endif

#ifndef QUICKWEBP_NO_LOSSLESS
QW_KERNELS(qw_vp8l_write);

qw_status qw_vp8l_write(qw_workspace *mem, int workers, int level,
                        const uint8_t *rgba, int width, int height, size_t stride,
                        uint8_t **out, size_t *out_size) {
  return qw_vp8l_write_impl[qw_x86_level()](mem, workers, level, rgba, width, height,
                                          stride, out, out_size);
}
#endif

#ifndef QUICKWEBP_NO_LOSSY
QW_KERNELS(qw_encode_mask);

uint8_t *qw_encode_mask(uint8_t *alpha, int w, int h, int workers, qw_mask_search search,
                        uint32_t *bytes) {
  return qw_encode_mask_impl[qw_x86_level()](alpha, w, h, workers, search, bytes);
}
#endif

#if !defined(QUICKWEBP_NO_LOSSLESS) && !defined(QUICKWEBP_NO_DECODE)
QW_KERNELS(qw_vp8l_read);
QW_KERNELS(qw_vp8l_check);

qw_status qw_vp8l_read(qw_workspace *mem, int workers, const qw_frame *frame,
                       uint8_t *rgba, size_t stride) {
  return qw_vp8l_read_impl[qw_x86_level()](mem, workers, frame, rgba, stride);
}

qw_status qw_vp8l_check(qw_workspace *mem, const qw_frame *frame) {
  return qw_vp8l_check_impl[qw_x86_level()](mem, frame);
}
#endif

#if !defined(QUICKWEBP_NO_LOSSY) && !defined(QUICKWEBP_NO_DECODE)
QW_KERNELS(qw_vp8l_mask);

qw_status qw_vp8l_mask(qw_workspace *mem, int workers, const uint8_t *src, size_t bytes,
                       uint8_t *mask, int width, int height) {
  return qw_vp8l_mask_impl[qw_x86_level()](mem, workers, src, bytes, mask, width, height);
}
#endif
