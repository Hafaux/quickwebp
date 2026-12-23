// SPDX-License-Identifier: Apache-2.0
/* Private one-call adapters for the language bindings and reduced builds. */
#ifndef QUICKWEBP_H
#define QUICKWEBP_H
#include "../webp/quickwebp.h"

#ifdef __cplusplus
extern "C" {
#endif

qw_status qw_encode_rgba(const uint8_t *src, int w, int h, size_t stride,
                         const qw_encode_options *options,
                         uint8_t **dst, size_t *n);
#ifndef QUICKWEBP_NO_DECODE
qw_status qw_decode_rgba(const uint8_t *data, size_t size, uint8_t **out,
                         int *width, int *height);
#endif

#ifdef __cplusplus
}
#endif
#endif
