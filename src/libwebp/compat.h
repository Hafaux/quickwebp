/* SPDX-License-Identifier: Apache-2.0 */
/* Private declarations of the libwebp-compatible layer. Everything here is
 * hidden. Only the functions in include/webp are exported. */
#ifndef QUICKWEBP_COMPAT_H
#define QUICKWEBP_COMPAT_H

#include <stddef.h>
#include <stdint.h>

#include "core/frame.h"
#include "webp/decode.h"
#include "webp/encode.h"

#if defined(QUICKWEBP_NO_LOSSY) || defined(QUICKWEBP_NO_LOSSLESS) || \
    defined(QUICKWEBP_NO_DECODE)
#error "The libwebp interface needs the complete codec"
#endif

enum { QWC_VERSION = 0x010600 };

static inline int qwc_min(int a, int b) { return a < b ? a : b; }
static inline int qwc_max(int a, int b) { return a > b ? a : b; }
static inline int qwc_clamp(int v, int low, int high) {
  return v < low ? low : v > high ? high : v;
}

/* ---- Files ---- */

typedef struct {
  int width, height, has_alpha, animated, lossless;
  const uint8_t *image; /* payload of the VP8 or VP8L chunk */
  size_t size;          /* its size according to the file */
  size_t available;     /* bytes of it present in memory */
  const uint8_t *alpha; /* payload of the ALPH chunk or NULL */
  size_t alpha_size;
  int bare; /* no chunk header: `size` is just what is present */
} qwc_file;

/* Reads the headers up to that of the image. `whole` reports chunks cut short
 * by the end of the data. Otherwise only the headers must be present. An
 * animation has no image. VP8_STATUS_NOT_ENOUGH_DATA leaves *f incomplete. */
VP8StatusCode qwc_parse(const uint8_t *data, size_t size, int whole, qwc_file *f);

/* ---- Rows of a VP8 image ---- */

typedef struct qwc_vp8 qwc_vp8;

typedef struct {
  const uint8_t *y, *u, *v;
  int y_stride, uv_stride; /* readable for 32 more samples in each row */
  int width, height;
  int ready; /* final luma rows, half as many in the other planes */
} qwc_planes;

/* What the bitstream says about one macroblock. */
typedef struct {
  uint8_t small;     /* 4x4 luma prediction */
  uint8_t mode, uv;  /* 0 DC, 1 TM, 2 V, 3 H */
  uint8_t skipped, segment;
  uint32_t bits;     /* of the coefficients */
  uint16_t nonzero[3]; /* coefficients: luma DC, luma AC, chroma */
} qwc_block;

/* What qwc_vp8_new() finds out before allocating memory for the image. */
VP8StatusCode qwc_vp8_check(const qwc_file *f);
/* Returns NULL with VP8_STATUS_SUSPENDED until the first partition is complete.
 * `inspect` records a qwc_block for every macroblock. */
qwc_vp8 *qwc_vp8_new(const qwc_file *f, int bypass_filter, int inspect,
                     VP8StatusCode *status);
/* Decodes as far as the data goes. `image` may have moved since the last call. */
VP8StatusCode qwc_vp8_feed(qwc_vp8 *d, const uint8_t *image, size_t available);
qwc_planes qwc_vp8_planes(const qwc_vp8 *d);
const qwc_block *qwc_vp8_blocks(const qwc_vp8 *d);
/* The bytes of the first partition before the prediction modes, and of the modes. */
void qwc_vp8_header_bytes(const qwc_vp8 *d, int bytes[2]);
/* Adds noise to the final chroma rows [from, to). Decoding never reads them. */
void qwc_vp8_dither(qwc_vp8 *d, int from, int to, int strength);
void qwc_vp8_free(qwc_vp8 *d);

/* Decodes an ALPH payload into a tight plane. */
VP8StatusCode qwc_alpha_read(const uint8_t *data, size_t size, int workers, int dithering,
                   uint8_t *plane, int width, int height);

/* Two rows of RGBA (alpha 255) from two luma rows and the chroma rows nearest
 * to the first (u0, v0) and the second (u1, v1). `out1` may be NULL. All inputs
 * must be readable for 16 samples past their end. */
void qwc_fancy_rows(const uint8_t *y0, const uint8_t *y1, const uint8_t *u0,
                    const uint8_t *v0, const uint8_t *u1, const uint8_t *v1,
                    uint8_t *out0, uint8_t *out1, int width);
/* One row of RGBA from chroma of full width, or half width if `half`. */
void qwc_plain_row(const uint8_t *y, const uint8_t *u, const uint8_t *v, int half,
                   uint8_t *out, int width);

/* ---- Rows of a VP8L image ---- */

typedef struct qwc_vp8l qwc_vp8l;
typedef void qwc_row_fn(void *context, int y, const uint32_t *argb);

typedef struct {
  int features, histogram_bits, transform_bits, cross_color_bits, cache_bits;
  int palette_size;
  size_t header_size; /* bytes before the entropy-coded pixels */
} qwc_vp8l_info;

qwc_vp8l *qwc_vp8l_new(int width, int height);
/* Reads everything before the pixels, without memory for them. Does nothing after success. */
VP8StatusCode qwc_vp8l_headers(qwc_vp8l *d, const uint8_t *image, size_t size, size_t available);
/* `size` is the full payload size. Passes on every completed row once. */
VP8StatusCode qwc_vp8l_feed(qwc_vp8l *d, const uint8_t *image, size_t size,
                            size_t available, qwc_row_fn *row, void *context);
qwc_vp8l_info qwc_vp8l_describe(const qwc_vp8l *d);
void qwc_vp8l_free(qwc_vp8l *d);

/* ---- Rescaling ---- */

/* The scaler consumes a row before calling emit. Each instance holds two
 * horizontal sums and a byte row, independent of the height of the image. */
typedef struct {
  int sw, sh, dw, dh, channels, in, out;
  uint32_t covered;
  uint64_t scale;
  uint32_t *storage;
  uint64_t *wide; /* vertical sums that could exceed 32 bits, or NULL */
} qwc_scaler;
typedef void qwc_scaled_fn(void *context, int y, const uint8_t *row);
int qwc_scaler_init(qwc_scaler *s, int channels, int sw, int sh, int dw, int dh);
void qwc_scaler_push(qwc_scaler *s, const uint8_t *row, qwc_scaled_fn *emit,
                     void *context);
void qwc_scaler_free(qwc_scaler *s);
int qwc_scaled_size(int width, int height, int *scaled_width, int *scaled_height);

/* Resizing rounds premultiplied samples to bytes before interpolation, and
 * again before undoing the multiplication. Keep the final fraction just below
 * a half when the reciprocal cannot be represented exactly. */
static inline uint8_t qwc_associate(unsigned c, unsigned a) {
  return (uint8_t)((c * a + 127) / 255);
}

static inline uint8_t qwc_straight(unsigned c, unsigned a) {
  if (a == 255 || !a) return (uint8_t)(a ? c : 0);
  if (c >= a) return 255;
  const unsigned reciprocal = (255u << 20) / a;
  return (uint8_t)((reciprocal * c + (1u << 19)) >> 20);
}

static inline void qwc_scale_input(uint8_t *dst, const uint32_t *argb, int width) {
  for (int x = 0; x < width; ++x, dst += 4) {
    const uint32_t p = argb[x], a = p >> 24;
    for (int c = 0; c < 3; ++c) dst[c] = qwc_associate((p >> (8 * c)) & 255, a);
    dst[3] = (uint8_t)a;
  }
}

static inline void qwc_scale_output(uint32_t *argb, const uint8_t *src, int width) {
  for (int x = 0; x < width; ++x, src += 4) {
    const unsigned a = src[3];
    argb[x] = (uint32_t)a << 24 | (uint32_t)qwc_straight(src[2], a) << 16 |
              (uint32_t)qwc_straight(src[1], a) << 8 | qwc_straight(src[0], a);
  }
}

/* ---- Color ---- */

static inline int qwc_luma(int r, int g, int b) {
  return (16839 * r + 33059 * g + 6420 * b + (16 << 16) + (1 << 15)) >> 16;
}
/* From sums of four samples per channel. */
static inline int qwc_chroma_u(int r, int g, int b) {
  return qwc_clamp((-9719 * r - 19081 * g + 28800 * b + (128 << 18) + (1 << 17)) >> 18, 0, 255);
}
static inline int qwc_chroma_v(int r, int g, int b) {
  return qwc_clamp((28800 * r - 24116 * g - 4684 * b + (128 << 18) + (1 << 17)) >> 18, 0, 255);
}

/* The next value of a small generator with a fixed seed: dithering must not
 * change between runs. */
static inline uint32_t qwc_random(uint32_t *state) {
  uint32_t x = *state;
  x ^= x << 13;
  x ^= x >> 17;
  x ^= x << 5;
  return *state = x;
}

/* ---- Pictures ---- */

int qwc_fail(const WebPPicture *picture, WebPEncodingError error); /* returns 0 */
int qwc_alloc_yuva(WebPPicture *picture);
int qwc_alloc_argb(WebPPicture *picture);
/* Copy three- or four-channel input to tight four-channel rows.
 * Swap red and blue when input and output channel orders differ. */
typedef struct {
  int step, swap;
  enum { QWC_OPAQUE, QWC_KEEP_ALPHA, QWC_CLEAR_HIDDEN } alpha;
} qwc_layout;

typedef struct {
  const uint8_t *pixels;
  ptrdiff_t stride;
  qwc_layout layout;
} qwc_rgb_rows;
qw_vp8_import qwc_convert_rgb;
void qwc_pack_rgb(const uint8_t *pixels, ptrdiff_t stride, int w, int h, qwc_layout layout,
                  uint8_t *dst);
/* Fills 32-bit pixels from ARGB rows as tight RGBA bytes. */
void qwc_argb_to_rgba(const uint32_t *argb, uint8_t *rgba, int width);
/* Converts tight RGBA rows into the allocated YUV planes with better detail at
 * color edges. The planes must hold a conversion already. */
int qwc_sharpen(const uint8_t *rgba, WebPPicture *picture);

/* ---- VP8 encoder ---- */

typedef struct {
  const uint8_t *y, *u, *v, *a; /* a is NULL if opaque */
  int y_stride, uv_stride, a_stride;
  int width, height;
} qwc_source;

typedef struct {
  uint8_t *file; /* from malloc */
  size_t size;
  int segments;
  int quantizer[4], filter[4];
} qwc_encoded;

/* `data` is a finished ALPH payload that this function does not release. */
typedef struct {
  const uint8_t *data;
  uint32_t size;
} qwc_alpha;

/* Called between stages with a number from 0 to 100. Returns 0 to stop. */
typedef int qwc_stage_fn(void *context, int percent);

WebPEncodingError qwc_vp8_encode(const WebPConfig *config, const qwc_source *src,
                                 const qwc_alpha *alpha, int quality,
                                 int filter_percent, int workers, qwc_stage_fn *stage,
                                 void *context, qwc_encoded *out);
/* Returns an ALPH payload from malloc, or NULL if out of memory. */
uint8_t *qwc_alpha_write(const WebPConfig *config, const uint8_t *a, int stride,
                         int width, int height, int workers, uint32_t *size,
                         double *squared_error);
/* What a baseline JPEG encoder would need for the same quality. */
int qwc_jpeg_size(const qwc_source *src, int quality);
#endif
