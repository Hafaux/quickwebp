/* SPDX-License-Identifier: Apache-2.0 */
/* Results shared by the pixel kernels and the token writer. */
#ifndef QUICKWEBP_WRITE_TYPES_H
#define QUICKWEBP_WRITE_TYPES_H
#include <stdint.h>

typedef struct {
  uint8_t seg, y, uv, skip; /* y=4 selects 16 small predictors */
  uint8_t small[16];
} Prediction;

typedef struct {
  int16_t v[25][16]; /* scanning order, block 24 is the second-order plane */
  uint32_t nonempty;
} Levels;

typedef struct {
  uint8_t y[4], uv[4], second;
} Presence;

#endif
