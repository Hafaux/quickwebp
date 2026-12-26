/* SPDX-License-Identifier: Apache-2.0 */
/* The size of a baseline JPEG file with 4:2:0 chroma, the example quantization and
 * Huffman tables of ITU-T T.81 (annex K) and the usual quality scale. */
#include <math.h>
#include <stdlib.h>

#include "compat.h"

static const uint8_t luma_steps[64] = {
    16, 11, 10, 16, 24, 40, 51, 61, 12, 12, 14, 19, 26, 58, 60, 55, 14, 13, 16, 24, 40, 57,
    69, 56, 14, 17, 22, 29, 51, 87, 80, 62, 18, 22, 37, 56, 68, 109, 103, 77, 24, 35, 55, 64,
    81, 104, 113, 92, 49, 64, 78, 87, 103, 121, 120, 101, 72, 92, 95, 98, 112, 100, 103, 99};
static const uint8_t chroma_steps[64] = {
    17, 18, 24, 47, 99, 99, 99, 99, 18, 21, 26, 66, 99, 99, 99, 99, 24, 26, 56, 99, 99, 99,
    99, 99, 47, 66, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99};

/* Code lengths of the differences between DC values, by their size in bits. */
static const uint8_t dc_length[2][12] = {{2, 3, 3, 3, 3, 3, 4, 5, 6, 7, 8, 9},
                                         {2, 2, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11}};
/* The codes shorter than 16 bits for the other coefficients, in order of length.
 * Each symbol is a run of zeros (high half) and a size. */
static const uint8_t ac_count[2][16] = {{0, 0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1},
                                        {0, 0, 2, 1, 2, 4, 4, 3, 4, 7, 5, 4, 4, 0, 1, 2}};
static const uint8_t ac_symbol[2][43] = {
    {0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13,
     0x51, 0x61, 0x07, 0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xa1, 0x08, 0x23, 0x42,
     0xb1, 0xc1, 0x15, 0x52, 0xd1, 0xf0, 0x24, 0x33, 0x62, 0x72, 0x82},
    {0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61,
     0x71, 0x13, 0x22, 0x32, 0x81, 0x08, 0x14, 0x42, 0x91, 0xa1, 0xb1, 0xc1, 0x09, 0x23, 0x33,
     0x52, 0xf0, 0x15, 0x62, 0x72, 0xd1, 0x0a, 0x16, 0x24, 0x34, 0xe1, 0x25, 0xf1}};

static void fill_lengths(uint8_t length[256], int chroma) {
  const uint8_t *symbol = ac_symbol[chroma];
  for (int i = 0; i < 256; ++i) length[i] = 16;
  for (int bits = 0; bits < 16; ++bits)
    for (int i = 0; i < ac_count[chroma][bits]; ++i) length[*symbol++] = (uint8_t)bits;
}

static int bit_length(int v) { return v ? 32 - __builtin_clz((unsigned)v) : 0; }

/* Bits for the coefficients of all 8x8 blocks of a plane. */
static double plane_bits(const uint8_t *p, int stride, int width, int height,
                         int chroma, int quality) {
  const uint8_t *steps = chroma ? chroma_steps : luma_steps;
  const int scale = quality < 50 ? 5000 / qwc_max(quality, 1) : 200 - 2 * quality;
  float inverse[64], wave[8][8];
  uint8_t length[256];
  fill_lengths(length, chroma);
  for (int i = 0; i < 64; ++i)
    inverse[i] = 1.f / (float)qwc_clamp((steps[i] * scale + 50) / 100, 1, 255);
  for (int k = 0; k < 8; ++k)
    for (int x = 0; x < 8; ++x)
      wave[k][x] =
          (float)(cos((2 * x + 1) * k * 3.14159265358979 / 16) * (k ? .5 : .35355339059327));
  double bits = 0;
  int before = 0;
  for (int by = 0; by < height; by += 8)
    for (int bx = 0; bx < width; bx += 8) {
      float rows[8][8] = {{0}}, block[8][8] = {{0}};
      for (int y = 0; y < 8; ++y) {
        const uint8_t *row = p + (ptrdiff_t)qwc_min(by + y, height - 1) * stride;
        for (int x = 0; x < 8; ++x) {
          const float v = (float)row[qwc_min(bx + x, width - 1)] - 128;
          for (int k = 0; k < 8; ++k) rows[y][k] += v * wave[k][x];
        }
      }
      for (int k = 0; k < 8; ++k)
        for (int y = 0; y < 8; ++y)
          for (int x = 0; x < 8; ++x) block[k][x] += rows[y][x] * wave[k][y];
      /* Diagonal order, counting the zeros before each coefficient. */
      int run = 0;
      for (int d = 0; d < 15; ++d)
        for (int i = qwc_max(0, d - 7); i <= qwc_min(d, 7); ++i) {
          const int y = d & 1 ? i : d - i, x = d - y;
          const int level = (int)lrintf(block[y][x] * inverse[8 * y + x]);
          if (!d) {
            const int size = qwc_min(bit_length(abs(level - before)), 11);
            bits += size + dc_length[chroma][size];
            before = level;
          } else if (level) {
            const int size = bit_length(abs(level));
            for (; run > 15; run -= 16) bits += length[0xf0];
            bits += size + length[run << 4 | size];
            run = 0;
          } else {
            ++run;
          }
        }
      if (run) bits += length[0];
    }
  return bits;
}

int qwc_jpeg_size(const qwc_source *src, int quality) {
  const int half = (src->width + 1) / 2, rows = (src->height + 1) / 2;
  const double bits =
      plane_bits(src->y, src->y_stride, src->width, src->height, 0, quality) +
      plane_bits(src->u, src->uv_stride, half, rows, 1, quality) +
      plane_bits(src->v, src->uv_stride, half, rows, 1, quality);
  return 623 + (int)fmin(bits / 8, INT32_MAX / 2); /* and the headers */
}
