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
/* Only source-over frames with a previous canvas need a second buffer. */
static inline int qw_needs_blend(const qw_anim_frame *f, size_t index) {
  return index && !f->replace && f->has_alpha;
}

static inline uint8_t *qw_frame_target(uint8_t *canvas, uint8_t *scratch,
                                       const qw_anim_info *a, const qw_anim_frame *f,
                                       size_t index, int *pitch) {
  const size_t stride = 4u * a->width;
  const int blend = qw_needs_blend(f, index);
  if (blend || f->width != a->width || f->height != a->height) {
    if (!index)
      memset(canvas, 0, stride * a->height);
    else if (f[-1].dispose) {
      const qw_anim_frame *prev = f - 1;
      for (int row = 0; row < prev->height; row++)
        memset(canvas + (prev->y + row) * stride + 4 * prev->x, 0, 4u * prev->width);
    }
  }
  *pitch = blend ? 4 * f->width : 4 * a->width;
  return blend ? scratch : canvas + f->y * stride + 4 * f->x;
}

static inline void qw_blend(uint8_t *canvas, int w, const qw_anim_frame *f,
                            const uint8_t *pixels, int premultiplied) {
  const qw_anim_frame *prev = f - 1;
  for (int row = 0; row < f->height; row++) {
    int y = row + f->y;
    uint8_t *d = canvas + 4u * (size_t)w * y + 4 * f->x;
    int cleared = prev->dispose && y >= prev->y && y < prev->y + prev->height;
    for (int start = 0; start < f->width; start += 16) {
      /* Transparent black preserves the canvas, including any region
       * already cleared by disposal. Hidden RGB still needs normal handling. */
      static const uint8_t zero[64] = {0};
      if (start + 16 <= f->width && !memcmp(pixels + 4 * start, zero, sizeof(zero))) continue;
      int end = start + 16 < f->width ? start + 16 : f->width;
      for (int x = start; x < end; x++) {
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
