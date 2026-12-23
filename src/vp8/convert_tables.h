/* Transfer curves for convert.c, checked against their definitions by
 * tests/native/convert.c.
 *
 * linear(x) = round(4095 * (x / 255) ^ 0.8) is split into 32 runs of eight
 * inputs. With k = x >> 3 and all sums inside parentheses taken modulo 256,
 *
 *   linear(x) = 16 * coarse[k] + (offset[k] + slope[k] * x)
 *             + ripple[(x + phase[k])]
 *
 * where ripple is zero past its 64 entries. Removing a whole slope leaves only
 * the rounding pattern of each run. Those patterns overlap well enough that one
 * short string contains all of them, so no 256-entry lookup is needed. The
 * tables came from an annealed search for a short common string. */
#ifndef QUICKWEBP_CONVERT_TABLES_H
#define QUICKWEBP_CONVERT_TABLES_H
#include <stdint.h>

static const uint8_t qw_coarse[32] = {
    0,   12,  24,  35,  45,  54,  64,  72,  81,  90,  101, 105, 113, 121, 128, 140,
    144, 151, 159, 165, 172, 180, 187, 193, 200, 207, 214, 220, 230, 237, 243, 247};
static const uint8_t qw_offset[32] = {
    0, 82,  239, 8,  128, 156, 71,  22,  132, 244, 4,  52, 5,   203, 13,  248,
    1, 141, 5,   32, 170, 232, 140, 244, 205, 87,  223, 54, 172, 61,  221, 112};
static const uint8_t qw_slope[32] = {30, 23, 19, 21, 20, 16, 15, 18, 18, 18, 16,
                                     17, 16, 13, 16, 15, 16, 16, 16, 15, 15, 11,
                                     11, 14, 15, 15, 15, 14, 13, 13, 13, 10};
static const uint8_t qw_phase[32] = {
    2,   14,  253, 12,  4,   231, 220, 234, 232, 232, 48, 207, 190, 169, 179, 195,
    169, 166, 161, 139, 132, 97,  90,  99,  108, 104, 99, 74,  26,  152, 144, 17};
static const uint8_t qw_ripple[64] = {
    1,  1,  0,  19, 25, 27, 27, 26, 24, 21, 24, 27, 30, 32, 35, 38,
    41, 43, 46, 48, 50, 52, 55, 57, 59, 60, 61, 62, 62, 62, 61, 61,
    60, 60, 60, 59, 58, 58, 57, 56, 55, 54, 53, 52, 50, 49, 48, 46,
    45, 43, 42, 40, 39, 37, 35, 34, 32, 30, 29, 1,  1,  0,  0,  0};

/* The way back is piecewise linear in 32 steps of the 14-bit sum of four
 * linear values: knot[i] = round(255 * (128 * i / 4095) ^ 1.25), and
 * rise[i] = knot[i + 1] - knot[i]. */
static const uint8_t qw_knot[32] = {
    0, 3, 8, 13, 19, 25, 31, 38, 45, 52, 60, 67, 75, 83, 91, 99,
    107, 116, 124, 133, 142, 151, 160, 169, 178, 187, 197, 206, 216, 226, 235, 245};
static const uint8_t qw_rise[32] = {
    3, 5, 5, 6, 6, 6, 7, 7, 7, 8, 7, 8, 8, 8, 8, 8,
    9, 8, 9, 9, 9, 9, 9, 9, 9, 10, 9, 10, 10, 9, 10, 10};
#endif
