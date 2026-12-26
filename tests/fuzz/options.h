/* SPDX-License-Identifier: Apache-2.0 */
/* Shared entry point of the option-driven libwebp decoder fuzzer. */
#ifndef QUICKWEBP_FUZZ_OPTIONS_H
#define QUICKWEBP_FUZZ_OPTIONS_H
#include <stddef.h>
#include <stdint.h>

enum { QUICKWEBP_OPTIONS_HEADER = 12 };

/* The first QUICKWEBP_OPTIONS_HEADER bytes choose the options and the rest
 * is one WebP file. */
int QuickWebPOptionsFuzz(const uint8_t *data, size_t size);

#endif
