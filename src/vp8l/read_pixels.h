/* SPDX-License-Identifier: Apache-2.0 */
/* From residuals to the caller's pixels. */
#ifndef QUICKWEBP_READ_PIXELS_H
#define QUICKWEBP_READ_PIXELS_H
#include "read_stream.h"
#ifdef QUICKWEBP_X86_DISPATCH
#include "platform/x86/dispatch.h"
#include "read_output.h"
#endif

typedef struct {
  Transform *transforms;
  int count, alpha, emitted;
  uint8_t *dst;
  size_t stride;
} View;

/* Single-format builds can discard the other output paths, including
 * in separately compiled parallel callbacks. */
static inline int alpha_only(const View *view) {
#if defined(QUICKWEBP_NO_LOSSY)
  (void)view;
  return 0;
#elif defined(QUICKWEBP_NO_LOSSLESS)
  (void)view;
  return 1;
#else
  return view->alpha;
#endif
}

static void output_rows(const uint32_t *p, int w, int first, int h, const View *view,
                        int green, int top) {
  uint8_t *dst = view->dst + first * view->stride;
  size_t stride = view->stride;
  int alpha = alpha_only(view);
#ifdef QUICKWEBP_X86_DISPATCH
  static QwReadPixels *const kernels[] = {qw_read_pixels_base, qw_read_pixels_sse41,
                                          qw_read_pixels_avx2};
  kernels[qw_x86_level()](p, w, h, dst, stride, alpha, green, top);
#else
  for (int y = 0; y < h; ++y) {
    uint8_t *row = dst + y * stride;
    const uint32_t *in = p + y * w;
    if (alpha) {
      for (int x = 0; x < w; ++x) row[x] = (uint8_t)(in[x] >> 8);
    } else {
      int x = 0;
      for (; x + 4 <= w; x += 4) {
        const uint8x16_t swap = {2, 1, 0, 3, 6, 5, 4, 7, 10, 9, 8, 11, 14, 13, 12, 15};
        const uint8x16_t spread = {1, 16, 1, 16, 5, 16, 5, 16, 9, 16, 9, 16, 13, 16, 13, 16};
        uint8x16_t bgra = vreinterpretq_u8_u32(vld1q_u32(in + x));
        uint8x16_t rgba = vqtbl1q_u8(bgra, swap);
        if (green) rgba = vaddq_u8(rgba, vqtbl1q_u8(bgra, spread));
        if (top && y) rgba = vaddq_u8(rgba, vld1q_u8(row + x * 4 - stride));
        vst1q_u8(row + x * 4, rgba);
      }
      for (; x < w; ++x) {
        uint32_t v = red_blue(green ? plus_green(in[x]) : in[x]);
        if (top && y) {
          uint32_t prev;
          memcpy(&prev, row + x * 4 - stride, 4);
          v = add_pixel(v, prev);
        }
        memcpy(row + 4 * x, &v, 4);
      }
    }
  }
#endif
}

/* A final indexing transform writes directly to the user stride. When
 * pixels are bundled, a byte selects a short sequence of ready colors. */
static void indexed_output(const View *view, const uint32_t *p, int h, qw_workspace *m) {
  const Transform *t = view->transforms;
  const int w = t->width, pitch = grid(w, t->scale);
  const int pack = 1 << t->scale, bits = 8 >> t->scale;
  const unsigned mask = (1u << bits) - 1;
  uint32_t *palette = t->values;
  if (!alpha_only(view))
    for (int k = 0; k < t->pitch; ++k) palette[k] = red_blue(palette[k]);
  uint32_t *table = pack > 1 && w * h >= 4096 && !alpha_only(view) && !(m && m->skip_optional)
                        ? accelerator(m, (size_t)pack * 1024)
                        : NULL;
  if (table) {
    for (int k = 0; k < 256; ++k)
      for (int j = 0; j < pack; ++j) table[k * pack + j] = palette[(k >> (j * bits)) & mask];
  }
  for (int y = 0; y < h; ++y) {
    uint8_t *row = view->dst + y * view->stride;
    const uint32_t *src = p + y * pitch;
    int x = 0;
    if (table) {
      for (; x + pack <= w; x += pack) {
        const uint32_t *q = table + (unsigned)(uint8_t)(*src++ >> 8) * pack;
        if (pack == 8)
          memcpy(row + 4 * x, q, 32);
        else if (pack == 4)
          memcpy(row + 4 * x, q, 16);
        else
          memcpy(row + 4 * x, q, 8);
      }
    } else if (pack == 1 && !alpha_only(view)) {
      for (; x < w; ++x) {
        uint32_t v = palette[(uint8_t)(src[x] >> 8)];
        memcpy(row + 4 * x, &v, 4);
      }
    }
    while (x < w) {
      unsigned indices = *src++ >> 8;
      for (int j = 0; j < pack && x < w; ++j, ++x, indices >>= bits) {
        uint32_t v = palette[indices & mask];
        if (alpha_only(view))
          row[x] = (uint8_t)(v >> 8);
        else
          memcpy(row + 4 * x, &v, 4);
      }
    }
  }
  qw_drop(m, table);
}

static void restore(const View *view, uint32_t *p, int w, int h, qw_workspace *m) {
  const Transform *transforms = view->transforms;
  int count = view->count;
  int green = count && transforms[0].type == ADD_GREEN;
  /* Top prediction and subtraction of green are both linear over
   * byte addition. Apply the deltas after converting to RGBA and use
   * the preceding output row directly. */
  if (count == green + 1 && transforms[green].type == PREDICT &&
      transforms[green].uniform == 2 && !alpha_only(view)) {
    prefix_row(p, w, 0xff000000);
    output_rows(p, w, 0, h, view, green, 1);
    return;
  }
  while (count > green) {
    const Transform *t = transforms + --count;
    int width = t->width;
    switch (t->type) {
      case PREDICT:
        prediction(p, t, 0, h);
        break;
      case CROSS_COLOR:
        cross_rows(p, t, 0, h);
        break;
      case ADD_GREEN:
        for (int i = 0; i < width * h; ++i) p[i] = plus_green(p[i]);
        break;
      case INDEX: {
        if (!count) {
          indexed_output(view, p, h, m);
          return;
        }
        /* Expansion proceeds from the end of the image to preserve all
         * remaining packed values while reusing the residual buffer. */
        const int pitch = grid(width, t->scale);
        for (int y = h - 1; y >= 0; --y) expand_indices(p + y * width, p + y * pitch, t);
        break;
      }
    }
  }
  output_rows(p, w, 0, h, view, green, 0);
}
#endif
