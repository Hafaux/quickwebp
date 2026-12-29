/* SPDX-License-Identifier: Apache-2.0 */
/* A contiguous span of decoded rows, and its strided destination.
 * top means row 0 is reconstructed and subsequent rows contain deltas. */
#ifndef QUICKWEBP_READ_OUTPUT_H
#define QUICKWEBP_READ_OUTPUT_H

#include <stddef.h>
#include <stdint.h>

void qw_read_pixels(const uint32_t *p, int width, int height, uint8_t *dst, size_t stride,
                    int alpha, int green, int top);

#endif
