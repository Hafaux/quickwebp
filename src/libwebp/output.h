/* SPDX-License-Identifier: Apache-2.0 */
/* From decoded rows to a WebPDecBuffer: crop, scale, convert and flip. */
#ifndef QUICKWEBP_COMPAT_OUTPUT_H
#define QUICKWEBP_COMPAT_OUTPUT_H
#include "compat.h"

typedef struct {
  WebPDecBuffer *out; /* pointers and strides are read anew for every row */
  int fancy;
  int left, top, width, height; /* source rectangle after cropping */
  int scaled, out_width, out_height;
  int taken;             /* rows of the rectangle used so far */
  int done;              /* complete rows of output */
  const uint8_t *alpha;  /* tight plane of the whole image, or NULL */
  int alpha_stride;
  uint8_t *rows;         /* two RGBA rows */
  uint32_t *samples;     /* one row of scaler input */
  uint32_t *pair;        /* the first of two ARGB rows sharing chroma. Written with the second. */
  qwc_scaler scaler[4];  /* Y, U, V, A. Only the first for ARGB. */
  int fed[4];            /* rows given to each of them */
  uint8_t *plane[4];     /* scaled planes of VP8 images. They do not grow in step. */
  int plane_stride[4];
} qwc_sink;

/* Validates the options, sets the size of `out` and allocates its memory unless
 * there is some already. */
VP8StatusCode qwc_buffer_prepare(const qwc_file *f, const WebPDecoderOptions *options,
                                 WebPDecBuffer *out);
/* Points a prepared buffer at its last row with a negative stride, or back again. */
void qwc_buffer_flip(WebPDecBuffer *b);
/* The buffer must be prepared and the alpha plane must outlive the sink. Free the
 * sink after errors, too. */
VP8StatusCode qwc_sink_init(qwc_sink *s, const qwc_file *f, const WebPDecoderOptions *options,
                            const uint8_t *alpha, WebPDecBuffer *out);
void qwc_sink_free(qwc_sink *s);
/* Takes the rows of a VP8 image that became final since the last call. */
void qwc_sink_planes(qwc_sink *s, const qwc_planes *p);
/* Takes one row of a VP8L image. A qwc_row_fn. */
void qwc_sink_argb(void *sink, int y, const uint32_t *argb);

int qwc_bytes_per_pixel(WEBP_CSP_MODE mode);
/* Straight RGBA to any packed mode. `out` may be `rgba` for 4-byte modes. */
void qwc_pack_row(WEBP_CSP_MODE mode, const uint8_t *rgba, uint8_t *out, int width);
#endif
