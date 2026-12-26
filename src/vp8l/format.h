/* SPDX-License-Identifier: Apache-2.0 */
/* Parts of the VP8L format (RFC 9649) that both decoders and the encoder use. */
#ifndef QUICKWEBP_VP8L_FORMAT_H
#define QUICKWEBP_VP8L_FORMAT_H
#include <stdint.h>

/* From a distance code to pixels. The first 120 codes select offsets in a 16 by 8
 * neighborhood. High nibble is rows up, low nibble is columns left plus seven
 * (section 3.6.2.2). */
static inline unsigned qw_back_pixels(unsigned code, int width) {
  static const uint8_t offsets[] = {
      0x17, 0x08, 0x18, 0x16, 0x27, 0x09, 0x28, 0x26, 0x19, 0x15, 0x29, 0x25, 0x37, 0x0a,
      0x38, 0x36, 0x1a, 0x14, 0x39, 0x35, 0x2a, 0x24, 0x47, 0x0b, 0x48, 0x46, 0x1b, 0x13,
      0x3a, 0x34, 0x49, 0x45, 0x2b, 0x23, 0x57, 0x4a, 0x44, 0x3b, 0x33, 0x0c, 0x58, 0x56,
      0x1c, 0x12, 0x59, 0x55, 0x2c, 0x22, 0x4b, 0x43, 0x5a, 0x54, 0x3c, 0x32, 0x67, 0x0d,
      0x68, 0x66, 0x1d, 0x11, 0x69, 0x65, 0x2d, 0x21, 0x5b, 0x53, 0x4c, 0x42, 0x6a, 0x64,
      0x3d, 0x31, 0x77, 0x0e, 0x78, 0x76, 0x5c, 0x52, 0x1e, 0x10, 0x6b, 0x63, 0x4d, 0x41,
      0x79, 0x75, 0x2e, 0x20, 0x7a, 0x74, 0x3e, 0x30, 0x6c, 0x62, 0x5d, 0x51, 0x0f, 0x7b,
      0x73, 0x4e, 0x40, 0x1f, 0x2f, 0x6d, 0x61, 0x3f, 0x7c, 0x72, 0x5e, 0x50, 0x4f, 0x7d,
      0x71, 0x6e, 0x60, 0x5f, 0x7e, 0x70, 0x6f, 0x7f};
  if (code > 120) return code - 120;
  const int cell = offsets[code - 1];
  const int pixels = width * (cell >> 4) + (cell & 15) - 7;
  return pixels > 1 ? (unsigned)pixels : 1;
}

/* The opposite: the shortest code for a distance. One row of the table for each row up, zero
 * where the format has no code. */
static inline unsigned qw_near_code(int d, int width) {
  static const uint8_t codes[128] = {
      0, 0, 0, 0, 0, 0, 0, 0, 2, 6, 14, 24, 40, 56, 74, 97,
      80, 60, 44, 28, 18, 10, 4, 1, 3, 9, 17, 27, 43, 59, 79, 102,
      88, 64, 48, 34, 22, 12, 8, 5, 7, 11, 21, 33, 47, 63, 87, 103,
      92, 72, 54, 39, 30, 20, 16, 13, 15, 19, 29, 38, 53, 71, 91, 106,
      101, 84, 68, 50, 37, 32, 26, 23, 25, 31, 36, 49, 67, 83, 100, 111,
      110, 96, 78, 66, 52, 46, 42, 35, 41, 45, 51, 65, 77, 95, 109, 116,
      115, 105, 94, 82, 70, 62, 58, 55, 57, 61, 69, 81, 93, 104, 114, 119,
      118, 113, 108, 99, 90, 86, 76, 73, 75, 85, 89, 98, 107, 112, 117, 120};
  if (d == 1) return 2;
  if (d > 7 * width + 8) return (unsigned)d + 120;
  /* A narrow image can have several, so begin with the nearest row. */
  for (int up = (d + 7) / width; up >= 0; up--) {
    const int left = d - up * width;
    if (left > 8) break;
    if (up < 8 && left > -8 && codes[16 * up + left + 7]) return codes[16 * up + left + 7];
  }
  return (unsigned)d + 120;
}

/* The color cache slot of an ARGB value (section 3.6.2.3). */
static inline unsigned qw_cache_slot(uint32_t argb, int bits) {
  return (argb * 0x1e35a7bdu) >> (32 - bits);
}
#endif
