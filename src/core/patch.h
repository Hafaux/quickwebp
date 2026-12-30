/* SPDX-License-Identifier: Apache-2.0 */
/* Shared frame differencing and lossless animation patch selection. */
#ifndef QUICKWEBP_PATCH_H
#define QUICKWEBP_PATCH_H
#include "core/animation.h"

/* Find the minimal replacement rectangle. Expand its origin to the WebP grid. */
static inline qw_anim_frame qw_difference(const uint8_t *source, ptrdiff_t stride,
                                          const uint8_t *prev, int w, int h) {
  qw_anim_frame f = {.width = w, .height = h, .replace = 1};
  if (!prev) return f;
  const size_t row = 4u * w;
  int top = 0, bottom = h;
  while (top < h && !memcmp(source + top * stride, prev + top * row, row)) top++;
  if (top == h) return (qw_anim_frame){0};
  while (bottom > top + 1 &&
         !memcmp(source + (bottom - 1) * stride, prev + (bottom - 1) * row, row))
    bottom--;

  /* Rows inside the vertical bounds can only widen the rectangle. Check
   * their margins in bulk, then locate the exact changed pixel if needed. */
  int left = w, right = 0;
  for (int y = top; y < bottom && (left || right != w); y++) {
    const uint8_t *rgba = source + y * stride;
    const uint8_t *old = prev + y * row;
    if (left && memcmp(rgba, old, 4u * left)) {
      int x = 0;
      while (x + 16 <= left && !memcmp(rgba + 4 * x, old + 4 * x, 64)) x += 16;
      while (!memcmp(rgba + 4 * x, old + 4 * x, 4)) x++;
      left = x;
    }
    if (right < w && memcmp(rgba + 4 * right, old + 4 * right, 4u * (w - right))) {
      int x = w;
      while (x - 16 >= right && !memcmp(rgba + 4 * (x - 16), old + 4 * (x - 16), 64)) x -= 16;
      while (!memcmp(rgba + 4 * (x - 1), old + 4 * (x - 1), 4)) x--;
      right = x;
    }
  }
  f.x = left & ~1;
  f.y = top & ~1;
  f.width = right - f.x;
  f.height = bottom - f.y;
  return f;
}

/* Pixels outside the difference rectangle are already in the reference.
 * The libwebp interface also accepts bottom-up pictures. */
static inline void qw_update_reference(uint8_t *prev, int width, const uint8_t *src,
                                       ptrdiff_t stride, const qw_anim_frame *r) {
  const size_t row = 4u * width;
  prev += r->y * row + 4 * r->x;
  src += r->y * stride + 4 * r->x;
  if (r->width == width && stride == (ptrdiff_t)row)
    memcpy(prev, src, row * r->height);
  else
    for (int y = 0; y < r->height; y++)
      memcpy(prev + y * row, src + y * stride, 4u * r->width);
}

/* A measured patch can predict the next decision on the same background.
 * Keep the original bounds so successive small shifts cannot accumulate.
 * Recheck the replacement when edits cover 1/8 of that rectangle, even
 * if the intervening patches all compressed well. */
typedef struct {
  int x, y, width, height, effort, remaining;
  size_t limit;
} QwPatchHint;

static inline int qw_sparse_minimum(int area) {
  return area - area / 32;
}

static inline int qw_try_patch_first(const QwPatchHint *h, const qw_anim_frame *r,
                                      int effort) {
  return h->limit && h->effort == effort &&
         32 * (abs(r->x - h->x) + abs(r->width - h->width)) <= r->width &&
         32 * (abs(r->y - h->y) + abs(r->height - h->height)) <= r->height;
}

/* Only skip the replacement after measuring at least a 16-fold saving.
 * Discount the original estimate as the background changes. */
static inline QwPatchHint qw_measure_patch(const qw_anim_frame *r, int effort,
                                           int unchanged, size_t patch, size_t full) {
  const int area = r->width * r->height;
  if (unchanged < qw_sparse_minimum(area) || patch >= full / 16) return (QwPatchHint){0};
  return (QwPatchHint){r->x, r->y, r->width, r->height, effort, area / 8, full / 16};
}

static inline int qw_reuse_patch(const QwPatchHint *h, const qw_anim_frame *r,
                                 int unchanged, size_t bytes, QwPatchHint *next) {
  const int area = r->width * r->height;
  const int changed = area - unchanged;
  if (!bytes || bytes >= h->limit || unchanged < qw_sparse_minimum(area) ||
      changed > h->remaining)
    return 0;
  *next = *h;
  next->remaining -= changed;
  next->limit -= bytes / 16;
  return 1;
}

/* Both RGBA and little-endian ARGB store alpha in byte 3. Source-over can
 * preserve unchanged pixels exactly if all the changed pixels are opaque. */
static inline int qw_blend_patch(const uint8_t *src, ptrdiff_t stride, const uint8_t *prev,
                                 size_t prev_stride, int w, int h, uint8_t *dst, int minimum) {
  int unchanged = 0;
  for (int y = 0; y < h; ++y) {
    if (unchanged + (h - y) * w < minimum) return 0;
    const uint8_t *row = src + y * stride, *old = prev + y * prev_stride;
    if (!memcmp(row, old, 4u * w)) {
      memset(dst, 0, 4u * w);
      dst += 4 * w;
      unchanged += w;
      continue;
    }
    for (int x = 0; x < w; ++x, dst += 4) {
      const uint8_t *pixel = row + 4 * x;
      if (!memcmp(pixel, old + 4 * x, 4)) {
        memset(dst, 0, 4);
        ++unchanged;
      } else if (pixel[3] == 255) {
        memcpy(dst, pixel, 4);
      } else {
        return 0;
      }
    }
  }
  return unchanged >= minimum ? unchanged : 0;
}
#endif
