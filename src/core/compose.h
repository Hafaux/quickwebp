/* SPDX-License-Identifier: Apache-2.0 */
#ifndef QUICKWEBP_COMPOSE_H
#define QUICKWEBP_COMPOSE_H
#include "core/animation.h"

/* Match the 8-bit source-over arithmetic used by WebP animation players.
 * Premultiplied modes blend in the output color space. */
static inline void qw_over(uint8_t *d, const uint8_t *s, int premultiplied) {
  unsigned a = s[3];
  if (a == 255) {
    memcpy(d, s, 4);
    return;
  }
  if (!a) return;
  unsigned weight = 256 - a;
  if (premultiplied) {
    for (int i = 0; i < 4; i++) d[i] = s[i] + ((d[i] * weight) >> 8);
  } else {
    unsigned b = (d[3] * weight) >> 8, alpha = a + b, scale = (1u << 24) / alpha;
    for (int i = 0; i < 3; i++) d[i] = ((s[i] * a + d[i] * b) * scale) >> 24;
    d[3] = alpha;
  }
}
static inline void qw_compose(uint8_t *canvas, int w, int h, const qw_anim_frame *prev,
                              const qw_anim_frame *f, const uint8_t *pixels,
                              int premultiplied) {
  size_t stride = 4u * w;
  if (!prev)
    memset(canvas, 0, stride * h);
  else if (prev->dispose) {
    for (int row = 0; row < prev->height; row++)
      memset(canvas + (prev->y + row) * stride + 4 * prev->x, 0, 4u * prev->width);
  }
  for (int row = 0; row < f->height; row++) {
    int y = row + f->y;
    uint8_t *d = canvas + stride * y + 4 * f->x;
    if (!prev || f->replace || !f->has_alpha)
      memcpy(d, pixels, 4u * f->width);
    else {
      int cleared = prev->dispose && y >= prev->y && y < prev->y + prev->height;
      for (int x = 0; x < f->width; x++) {
        int col = x + f->x;
        if (cleared && col >= prev->x && col < prev->x + prev->width)
          memcpy(d + 4 * x, pixels + 4 * x, 4);
        else
          qw_over(d + 4 * x, pixels + 4 * x, premultiplied);
      }
    }
    pixels += 4 * f->width;
  }
}
#endif
