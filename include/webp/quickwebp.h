// SPDX-License-Identifier: Apache-2.0
#ifndef QUICKWEBP_CONTEXT_H
#define QUICKWEBP_CONTEXT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define QUICKWEBP_VERSION "0.7.2"
#define QW_MAX_WORKERS 16
#define QW_MAX_DIMENSION 16384
#define QW_LOSSY_MAX_DIMENSION 16383

#define QW_DEFAULT_MAX_PIXELS ((size_t)32000000)
#define QW_DEFAULT_MAX_INPUT_BYTES ((size_t)256 * 1024 * 1024)
#define QW_DEFAULT_MAX_WORKSPACE_BYTES ((size_t)512 * 1024 * 1024)
#define QW_DEFAULT_CACHE_LIMIT ((size_t)64 * 1024 * 1024)

typedef enum qw_status {
  QW_OK = 0,
  QW_ERR_INVALID_ARG,
  QW_ERR_OUT_OF_MEMORY,
  QW_ERR_INVALID_DATA,
  QW_ERR_UNSUPPORTED,
  QW_ERR_LIMIT,
  QW_ERR_DIMENSIONS,
  QW_ERR_PARTITION,
  QW_ERR_OUTPUT
} qw_status;

typedef struct qw_encoder qw_encoder;
typedef struct qw_decoder qw_decoder;

typedef struct qw_encode_options {
  int lossless; /* 1 preserves all RGBA bytes, even RGB under zero alpha. */
  int quality;  /* Lossy color quality, 0 to 100. Even 100 is lossy. */
  int effort;   /* 0 or 1 for lossy. Lossless also accepts 2. */
} qw_encode_options;

#define QW_ENCODE_OPTIONS_INIT { 0, 75, 1 }

/* Operations and setters are synchronous. Use one handle per concurrent
 * caller. Free handles with their respective free functions and allocated
 * image or file buffers with qw_free. */
const char *qw_status_str(qw_status status);
void qw_free(void *p);

/* Read dimensions only. Available even with QUICKWEBP_NO_DECODE.
 * Container checks match decoding and are stricter than libwebp's: the RIFF
 * size must be even and within the data, and every chunk must be valid. */
qw_status qw_get_info(const uint8_t *data, size_t size, int *width, int *height);

/* Images use unpremultiplied RGBA8. Width w and height h are in pixels.
 * A byte stride must cover at least w * 4 bytes. Rows must be disjoint,
 * and input and output storage must never overlap.
 *
 * Thread counts range from 0 (automatic) to QW_MAX_WORKERS. Use 1 for
 * caller-only operation. Cache limits bound idle memory in bytes. Use 0
 * to disable retention. Encoders have no active workspace limit. */
qw_encoder *qw_encoder_new(void);
void qw_encoder_free(qw_encoder *e);
qw_status qw_encoder_set_threads(qw_encoder *e, int n);
qw_status qw_encoder_set_cache_limit(qw_encoder *e, size_t bytes);

/* Lossy encoding preserves alpha by default. Choose 2 to 256 levels or
 * supply a 256-byte mapping, copied on set. The setting persists for
 * subsequent lossy calls. Set 256 levels or a NULL table to restore exact
 * alpha. */
qw_status qw_encoder_set_alpha_levels(qw_encoder *e, int levels);
qw_status qw_encoder_set_alpha_lut(qw_encoder *e, const uint8_t *table);

/* NULL options select QW_ENCODE_OPTIONS_INIT. Disabled encoding formats
 * return QW_ERR_UNSUPPORTED. On success, *dst holds the file and *n its
 * length in bytes. */
qw_status qw_encoder_encode(qw_encoder *e, const uint8_t *src, int w, int h, size_t stride,
                            const qw_encode_options *options, uint8_t **dst, size_t *n);

/* encode_to may call reserve once on the calling thread. Return NULL to
 * refuse, or provide bytes of writable, caller-owned storage valid through
 * the call. Do not access the same encoder in reserve. On failure *written
 * is zero. */
typedef uint8_t *(*qw_reserve_fn)(void *context, size_t bytes);
qw_status qw_encoder_encode_to(qw_encoder *e, const uint8_t *src, int w, int h, size_t stride,
                               const qw_encode_options *options, qw_reserve_fn reserve,
                               void *ctx, size_t *written);

#ifndef QUICKWEBP_NO_DECODE
/* Decode trusted still images only. */
qw_decoder *qw_decoder_new(void);
void qw_decoder_free(qw_decoder *d);
qw_status qw_decoder_set_threads(qw_decoder *d, int n);
qw_status qw_decoder_set_cache_limit(qw_decoder *d, size_t bytes);

/* All three limits must be positive. They bound the pixel count, compressed
 * file bytes, and working bytes excluding the output. The idle cache limit
 * is independent of the active workspace budget. */
qw_status qw_decoder_set_limits(qw_decoder *d, size_t pixels, size_t input, size_t workspace);

/* Check the input size and pixel count against the decoder limits before
 * allocating output. For unusually high compression ratios, also validate
 * the codec headers. A successful check does not guarantee a full decode. */
qw_status qw_decoder_check(qw_decoder *d, const uint8_t *data, size_t size, int *width,
                           int *height);

/* Supply the image dimensions and a writable RGBA8 buffer. A failure can
 * leave the buffer partially written. */
qw_status qw_decoder_decode(qw_decoder *d, const uint8_t *data, size_t size, uint8_t *dst,
                            int w, int h, size_t stride);

/* Return an allocated RGBA8 buffer and its dimensions. */
qw_status qw_decoder_decode_alloc(qw_decoder *d, const uint8_t *data, size_t size,
                                  uint8_t **out, int *width, int *height);
#endif

/* Animation uses milliseconds, zero-based frame indices and packed 0xAARRGGBB
 * background color. Zero loops means infinite playback. */
#define QW_DEFAULT_MAX_FRAMES 10000
#define QW_DEFAULT_MAX_TOTAL_PIXELS ((size_t)256000000)
typedef struct qw_animation qw_animation;
typedef struct qw_anim_encoder qw_anim_encoder;
typedef struct qw_anim_limits {
  size_t pixels, input_bytes, workspace_bytes, frames, total_pixels;
} qw_anim_limits;
#define QW_ANIM_LIMITS_INIT { QW_DEFAULT_MAX_PIXELS, QW_DEFAULT_MAX_INPUT_BYTES, \
  QW_DEFAULT_MAX_WORKSPACE_BYTES, QW_DEFAULT_MAX_FRAMES, QW_DEFAULT_MAX_TOTAL_PIXELS }

typedef struct qw_anim_info {
  int width, height, loop_count;
  uint32_t bgcolor;
  size_t frame_count;
  uint64_t duration_ms;
  int animated;
} qw_anim_info;

typedef struct qw_anim_frame {
  int x, y, width, height, duration_ms;
  int dispose, replace; /* clear after display, overwrite instead of blending */
  int lossless, has_alpha;
  const uint8_t *fragment; /* borrowed image chunks, directly decodable */
  size_t size;
} qw_anim_frame;

/* Keep data unchanged and alive until free. Still files count as one frame.
 * NULL limits select defaults. Total pixels counts full displayed canvases.
 * Metadata is borrowed. Extract returns a standalone rectangle to qw_free. */
qw_status qw_animation_open(const uint8_t *data, size_t size, const qw_anim_limits *limits,
                            qw_animation **out);
void qw_animation_free(qw_animation *a);
const qw_anim_info *qw_animation_info(const qw_animation *a);
const qw_anim_frame *qw_animation_frame(const qw_animation *a, size_t index);
const uint8_t *qw_animation_chunk(const qw_animation *a, const char *tag, size_t *size);
qw_status qw_animation_extract(const qw_animation *a, size_t index, uint8_t **out, size_t *size);
#ifndef QUICKWEBP_NO_DECODE
qw_status qw_animation_set_threads(qw_animation *a, int threads);
/* Call frame_count times. The packed RGBA canvas is valid until next/reset/free.
 * The initial canvas and disposed regions are transparent black. */
qw_status qw_animation_next(qw_animation *a, const uint8_t **rgba, uint64_t *end_ms);
void qw_animation_reset(qw_animation *a);
#endif

/* Add full RGBA canvases or push encoded still rectangles. Frames and metadata
 * are copied. Offsets must be even. NULL limits select defaults. input_bytes
 * limits the assembled file. As for still encoding, scratch space is unbounded.
 * key_interval = 0 disables periodic full frames, 1 forces them. */
qw_status qw_anim_encoder_new(int width, int height, int loops, uint32_t bgcolor,
                              const qw_anim_limits *limits, qw_anim_encoder **out);
void qw_anim_encoder_free(qw_anim_encoder *e);
qw_status qw_anim_encoder_set_threads(qw_anim_encoder *e, int threads);
qw_status qw_anim_encoder_set_key_interval(qw_anim_encoder *e, size_t key_interval);
qw_status qw_anim_encoder_set_chunk(qw_anim_encoder *e, const char *tag,
                                    const uint8_t *data, size_t size);
qw_status qw_anim_encoder_add(qw_anim_encoder *e, const uint8_t *rgba, size_t stride,
                              int duration_ms, const qw_encode_options *options);
qw_status qw_anim_encoder_push(qw_anim_encoder *e, const uint8_t *data, size_t size,
                               int x, int y, int duration_ms, int dispose, int replace);
qw_status qw_anim_encoder_assemble(const qw_anim_encoder *e, uint8_t **out, size_t *size);

#ifdef __cplusplus
}
#endif

#endif
