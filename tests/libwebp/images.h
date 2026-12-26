/* SPDX-License-Identifier: Apache-2.0 */
/* Synthetic RGBA images with a known seed. */
#ifndef COMPAT_TEST_IMAGES_H
#define COMPAT_TEST_IMAGES_H
#include <math.h>
#include <stdint.h>
#include <stdlib.h>

enum { PHOTO, SHAPES, NOISE, FLAT, SOFT_ALPHA, HARD_ALPHA, IMAGE_KINDS };

static uint32_t test_state = 1;
static uint32_t test_random(void) {
  test_state = test_state * 1664525u + 1013904223u;
  return test_state >> 8;
}

static uint8_t *make_image(int kind, int w, int h) {
  uint8_t *rgba = malloc((size_t)w * h * 4), *p = rgba;
  static const uint8_t palette[7][3] = {{250, 250, 250}, {20, 20, 30}, {220, 30, 40},
                                        {30, 90, 200},   {250, 200, 0}, {0, 140, 90},
                                        {128, 128, 128}};
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x, p += 4) {
      const double wave = sin(x * .07) * cos(y * .05) + .5 * sin((x + 2 * y) * .019);
      const int grain = (int)(test_random() % 9) - 4;
      int r = 128 + (int)(70 * wave) + grain, g = 120 + (int)(55 * cos(x * .03 - y * .06)) + grain;
      int b = 90 + 100 * y / h + grain, a = 255;
      const int cell = (x / 11 + 3 * (y / 9)) % 7;
      if (kind == SHAPES || kind == HARD_ALPHA) {
        r = palette[cell][0], g = palette[cell][1], b = palette[cell][2];
      } else if (kind == NOISE) {
        r = test_random() & 255, g = test_random() & 255, b = test_random() & 255;
      } else if (kind == FLAT) {
        r = 30, g = 180, b = 90;
      }
      const double dx = (x - w / 2.) / (w / 2. + 1), dy = (y - h / 2.) / (h / 2. + 1);
      const double d = dx * dx + dy * dy;
      if (kind == SOFT_ALPHA) a = d > 1 ? 0 : (int)(255 * (1 - d));
      if (kind == HARD_ALPHA) a = d > .8 ? 0 : 255;
      p[0] = (uint8_t)(r < 0 ? 0 : r > 255 ? 255 : r);
      p[1] = (uint8_t)(g < 0 ? 0 : g > 255 ? 255 : g);
      p[2] = (uint8_t)(b < 0 ? 0 : b > 255 ? 255 : b);
      p[3] = (uint8_t)a;
    }
  return rgba;
}
#endif
