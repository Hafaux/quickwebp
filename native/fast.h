/* Copyright 2026 Anlatan Inc.
 * Modified for QuickWebP on Apple Silicon.
 * SPDX-License-Identifier: Apache-2.0 */

/* Fast encoding mode. */
#ifndef WLL_FAST_H
#define WLL_FAST_H

#include <stdint.h>

#include "bitwriter.h"
#include "mem.h"

/* Writes the transforms and the image data of the VP8L bitstream (everything
 * after the header) for RGBA pixels with rows `stride` bytes apart. Sets
 * *alpha_used if any alpha value is below 255. Returns 0 on allocation
 * failure. */
int wll_encode_fast(wll_bw* bw, const uint8_t* rgba, size_t stride, int width,
                    int height, wll_mem* mem, int* alpha_used, int workers,
                    int solid);

int wll_encode_compact(wll_bw* bw, const uint8_t* rgba, size_t stride,
                       int width, int height, wll_mem* mem, int* alpha_used,
                       int workers);
/* Try copies in a one-channel map. Returns zero if scratch allocation fails. */
int wll_pack_meta(wll_bw* bw, const uint8_t* ids, int width, size_t count);

/* Return 1 when complete, 0 to choose a different transform, -1 on error. */
int wll_try_bytes(wll_bw* bw, const uint8_t* rgba, size_t stride, int width,
                  int height, int* alpha_used, int workers);
#endif /* WLL_FAST_H */
