/* SPDX-License-Identifier: Apache-2.0 */
/* QuickWebP lossless reader. RFC 9649, sections 2.7.1.2 and 3.
 *
 * The same image grammar covers the residuals, the auxiliary maps and
 * the compressed payload of an ALPH chunk. Only the outer image can
 * contain transforms or an entropy map. The general decoder preserves
 * full ARGB for cache lookups. ALPH can often use green-only history.
 */
#include "read_bytes.h"
#include "read_jump.h"
#include "read_pipeline.h"
#ifndef QUICKWEBP_NO_LOSSY
#include "read_mask.h"
#endif

/* The image itself. Its size may be a lie, so memory for it comes after the codes. */
static qw_status image(Bits *b, qw_workspace *m, int workers, int width, int height,
                        View *view) {
  Stream stream = {.width = width, .height = height};
  QwPixel *pixels = NULL;
  int direct = 0;
  int full_width = view->count ? view->transforms->width : width;
  int pitch = view->count && view->transforms->type == INDEX ? width : full_width;
  size_t bytes = (size_t)pitch * height * 4;
  qw_status rc = parse_stream(b, m, &stream, 1);
  if (rc != QW_OK || !view->dst) goto done; /* or only the headers are wanted */
#ifndef QUICKWEBP_NO_LOSSY
  if (alpha_only(view)) {
    /* Usually decodes into the caller's single-channel buffer, without full colors. */
    rc = read_mask(b, m, &stream, view);
    if (rc != QW_ERR_UNSUPPORTED) goto done;
  }
#endif
  /* Lossless pixels can use aligned contiguous output for scratch. */
  direct = !alpha_only(view) && view->stride == (size_t)full_width * 4 &&
           (uintptr_t)view->dst % _Alignof(QwPixel) == 0;
  /* Right-align bundled indices. Each word consumed produces at least
   * one pixel, so forward palette expansion cannot overtake the input. */
  pixels = direct ? (QwPixel *)view->dst + (full_width - pitch) * height
                  : qw_scratch(m, bytes);
  if (!pixels) {
    rc = QW_ERR_OUT_OF_MEMORY;
    goto done;
  }
  for (int j = view->count - 1; j >= 0; --j) {
    Transform *t = view->transforms + j;
    if (t->type == ADD_GREEN) continue;
    if (t->type != PREDICT) break;
    t->separable = 1;
    for (int k = 0; k < stream.count; ++k) {
      const Code *c = stream.groups[k].tree;
      if (c[RED].table[0] || c[BLUE].table[0] || c[ALPHA].table[0]) {
        t->separable = 0;
        break;
      }
    }
    break;
  }
  if (stream.count == 1 && width * height >= 1024) {
    rc = byte_image(b, &stream, pixels, view, workers);
    if (rc != QW_ERR_UNSUPPORTED) goto done;
  }
  prepare(&stream, m, workers, b->end - b->bit);
  int done = 0;
  rc = stream.storage ? decode_accel(b, &stream, pixels, view, m, workers)
                      : unpack(b, &stream, pixels, &done);
done:
  stream_free(m, &stream);
  if (pixels) {
    if (rc == QW_OK && !view->emitted) restore(view, pixels, full_width, height, m);
    if (!direct) qw_drop(m, pixels);
  }
  return rc;
}

/* Without `dst` it only checks the headers. */
static qw_status read_body(qw_workspace *mem, int workers, const uint8_t *src, size_t size,
                            uint8_t *dst, int w, int h, size_t stride, int alpha) {
  workers = qw_workers(workers, QW_MAX_WORKERS, 1);
  if (!src || !size || size > UINT32_MAX || size > SIZE_MAX / 8 - 16 || w < 1 ||
      h < 1 || w > QW_MAX_DIMENSION || h > QW_MAX_DIMENSION ||
      stride > SIZE_MAX / (size_t)h)
    return QW_ERR_INVALID_DATA;
  Bits b = start_bits(src, size);
  Transform transforms[4] = {0};
  int count = 0, width = w;
  qw_status rc = read_transforms(&b, mem, transforms, &count, &width, h);
  if (rc == QW_OK) {
    View view = {transforms, count, alpha, 0, dst, stride};
    rc = image(&b, mem, workers, width, h, &view);
  }
  for (int j = 0; j < count; ++j) qw_drop(mem, transforms[j].values);
  return rc == QW_ERR_OUT_OF_MEMORY && mem && mem->exceeded ? QW_ERR_LIMIT : rc;
}

#ifndef QUICKWEBP_NO_LOSSLESS
qw_status qw_vp8l_read(qw_workspace *mem, int workers, const qw_frame *frame, uint8_t *rgba,
                        size_t stride) {
  if (!frame || !frame->image || frame->size < 6 || frame->image[0] != 0x2f ||
      (frame->image[4] & 0xe0) || stride < (size_t)frame->width * 4)
    return QW_ERR_INVALID_DATA;
  return read_body(mem, workers, frame->image + 5, frame->size - 5, rgba, frame->width,
                   frame->height, stride, 0);
}

qw_status qw_vp8l_check(qw_workspace *mem, const qw_frame *frame) {
  return qw_vp8l_read(mem, 1, frame, NULL, (size_t)frame->width * 4);
}
#endif

#ifndef QUICKWEBP_NO_LOSSY
qw_status qw_vp8l_mask(qw_workspace *mem, int workers, const uint8_t *src, size_t bytes,
                        uint8_t *mask, int width, int height) {
  return read_body(mem, workers, src, bytes, mask, width, height, (size_t)width, 1);
}
#endif
