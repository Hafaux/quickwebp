/* Copyright 2026 Anlatan Inc.
 * Modified for QuickWebP.
 * SPDX-License-Identifier: Apache-2.0 */

/* QuickWebP still-image codec. The original VP8L entry points preserve
 * every RGBA byte, including the colors of fully transparent pixels.
 * Lossy entry points use VP8 for color and preserve alpha by default. */
#ifndef WLL_H
#define WLL_H
#define QUICKWEBP_NATIVE 1

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define QUICKWEBP_VERSION "0.5.0"
#define WLL_MAX_WORKERS 16
#define WLL_MAX_DIMENSION 16384
#define WLL_LOSSY_MAX_DIMENSION 16383

typedef enum {
  WLL_OK = 0,
  WLL_ERR_INVALID_ARG,
  WLL_ERR_OUT_OF_MEMORY,
  WLL_ERR_INVALID_DATA, /* decoding: corrupt or truncated file */
  WLL_ERR_UNSUPPORTED,  /* decoding: WebP features this decoder lacks */
  WLL_ERR_LIMIT,        /* bitstream or configured resource limit */
  WLL_ERR_DIMENSIONS,   /* dimensions exceed the format's limits */
  WLL_ERR_PARTITION,    /* the VP8 mode or coefficient partition is too large */
  WLL_ERR_OUTPUT,       /* caller could not reserve the output buffer */
} wll_status;

/* Static, non-null text. The caller must not free it. */
const char* wll_status_str(wll_status status);

/* Single-call encoders and decoders and new contexts use automatic
 * scheduling. Lossless encoding starts in FAST mode as of QuickWebP 0.4.
 * Encodes non-premultiplied RGBA pixels (byte order R, G, B, A; rows `stride`
 * bytes apart) as a complete WebP file. On success *out receives a buffer of
 * *out_size bytes that must be released with wll_free(). */
wll_status wll_encode_rgba(const uint8_t* rgba, int width, int height,
                           size_t stride, uint8_t** out, size_t* out_size);

void wll_free(void* p);

/* An encoder keeps its large work buffers between calls, which saves the
 * cost of setting up fresh memory for every image. Use one per thread; an
 * encoder must not be used by two threads at once. */
typedef struct wll_encoder wll_encoder;

wll_encoder* wll_encoder_new(void);
void wll_encoder_free(wll_encoder* enc);
/* Maximum parallelism. 1 uses only the calling thread, 0 selects up to
 * 16 tasks according to image size. The native default is automatic. */
wll_status wll_encoder_set_threads(wll_encoder* enc, int threads);

/* Lossless compression effort. All three are pixel-exact. DEFAULT is the
 * historical name of HIGH. New encoders select FAST. */
enum {
  WLL_LEVEL_FAST = 0,
  WLL_LEVEL_HIGH = 1,
  WLL_LEVEL_DEFAULT = WLL_LEVEL_HIGH,
  WLL_LEVEL_COMPACT = 2
};
wll_status wll_encoder_set_level(wll_encoder* enc, int level);

/* Same as wll_encode_rgba(), reusing the encoder's buffers. */
wll_status wll_encoder_encode(wll_encoder* enc, const uint8_t* rgba, int width,
                              int height, size_t stride, uint8_t** out,
                              size_t* out_size);

/* Lossy VP8, straight RGBA input, integer quality 0..100. Even quality
 * 100 uses 4:2:0 and may change RGB. Alpha is exact by default. Dimensions
 * must be 1..WLL_LOSSY_MAX_DIMENSION. Free output with wll_free().
 * These calls leave the lossless level unchanged. */
wll_status wll_encoder_encode_lossy(wll_encoder* enc, const uint8_t* rgba,
                                    int width, int height, size_t stride,
                                    int quality, uint8_t** out, size_t* out_size);
wll_status wll_encode_lossy_rgba(const uint8_t* rgba, int width, int height,
                                 size_t stride, int quality, uint8_t** out,
                                 size_t* out_size);
/* Denser lossy VP8 on the same quality scale. Prediction, quantization
 * and filtering can change RGB relative to the fast preset. Alpha is exact by default. */
wll_status wll_encoder_encode_lossy_compact(wll_encoder* enc,
                                            const uint8_t* rgba, int width,
                                            int height, size_t stride,
                                            int quality, uint8_t** out,
                                            size_t* out_size);
wll_status wll_encode_lossy_compact_rgba(const uint8_t* rgba, int width,
                                         int height, size_t stride, int quality,
                                         uint8_t** out, size_t* out_size);

/* Lossy-only alpha controls. Set the number of evenly spaced levels (2..256)
 * or supply a 256-byte mapping. The table is copied synchronously. A NULL
 * table or 256 levels restores exact alpha. This affects subsequent lossy
 * calls on this encoder, including quality 100. Input RGBA is never changed. */
wll_status wll_encoder_set_alpha_levels(wll_encoder* enc, int levels);
wll_status wll_encoder_set_alpha_lut(wll_encoder* enc, const uint8_t* table);

typedef enum {
  WLL_MODE_LOSSLESS = 0, /* uses the encoder's current lossless level */
  WLL_MODE_LOSSY = 1,
  WLL_MODE_LOSSY_COMPACT = 2,
} wll_mode;

/* Called once on the calling thread when the final file size is known.
 * Return writable storage for at least that many bytes, or NULL to refuse.
 * Storage belongs to the caller, must remain valid until encode_to returns
 * and must not overlap any input. Do not reenter this encoder in reserve.
 * QuickWebP never frees or retains this storage. */
typedef uint8_t* (*wll_reserve_fn)(void* context, size_t bytes);

/* Write a complete WebP directly into caller-owned storage. On success
 * *written equals the size requested from reserve. On error it is zero.
 * Pass 0 for quality in lossless mode. */
wll_status wll_encoder_encode_to(wll_encoder* enc, const uint8_t* rgba,
                                 int width, int height, size_t stride,
                                 wll_mode mode, int quality,
                                 wll_reserve_fn reserve, void* context,
                                 size_t* written);

/* Encoders and decoders keep freed work buffers for reuse up to this limit.
 * Larger buffers are released after each call. 0 keeps none. */
#define WLL_DEFAULT_CACHE_LIMIT ((size_t)256 << 20)
wll_status wll_encoder_set_cache_limit(wll_encoder* enc, size_t bytes);

/* Decoding.
 *
 * The decoder reads VP8 and VP8L still images in the simple or extended
 * (VP8X) format. Metadata is ignored. Animated files are unsupported.
 * See SECURITY.md for trust assumptions and resource limits. */

/* Reads the dimensions of a WebP file. */
wll_status wll_get_info(const uint8_t* data, size_t size, int* width,
                        int* height);

/* Decodes a WebP file into a new RGBA buffer (width * 4 bytes per row),
 * which must be released with wll_free(). The limits below apply before
 * allocating output. To change them use wll_decoder_decode_alloc(). */
#define WLL_DEFAULT_MAX_PIXELS ((size_t)32000000)
#define WLL_DEFAULT_MAX_INPUT_BYTES ((size_t)256 << 20)
#define WLL_DEFAULT_MAX_WORKSPACE_BYTES ((size_t)512 << 20)

#ifndef QUICKWEBP_NO_DECODE
wll_status wll_decode_rgba(const uint8_t* data, size_t size, uint8_t** rgba,
                           int* width, int* height);

/* A decoder keeps work buffers between calls. Use one per thread. */
typedef struct wll_decoder wll_decoder;

wll_decoder* wll_decoder_new(void);
void wll_decoder_free(wll_decoder* dec);

/* Set positive per-image limits. SIZE_MAX disables an individual limit.
 * The workspace budget includes cached and active codec work buffers,
 * including lossless lookup tables, pixels, maps, parallel staging and
 * alpha. VP8 setup uses a conservative reservation. Caller input/output,
 * thread stacks and runtime overhead are excluded. The cache limit below
 * governs reuse separately. Exceeding a limit returns WLL_ERR_LIMIT. */
wll_status wll_decoder_set_limits(wll_decoder* dec, size_t max_pixels,
                                  size_t max_input_bytes,
                                  size_t max_workspace_bytes);

/* As wll_decode_rgba(), with this decoder's limits and scheduling.
 * Release a successful output with wll_free(). On failure *rgba is NULL. */
wll_status wll_decoder_decode_alloc(wll_decoder* dec, const uint8_t* data,
                                    size_t size, uint8_t** rgba, int* width,
                                    int* height);

/* Maximum parallelism. 1 uses only the calling thread, 0 selects up to
 * 16 tasks according to image size. The native default is automatic. */
wll_status wll_decoder_set_threads(wll_decoder* dec, int threads);

/* Decodes into `rgba`, which holds `height` rows of `stride` >= width * 4
 * bytes. `width` and `height` are the image's (see wll_get_info()); a file
 * of other dimensions returns WLL_ERR_INVALID_ARG. Decoding uses one
 * image of scratch space plus tables and transform maps. Parallel
 * decoding may request up to 256 MiB of additional staging storage.
 * On failure the contents of `rgba` are unspecified. */
wll_status wll_decoder_decode(wll_decoder* dec, const uint8_t* data,
                              size_t size, uint8_t* rgba, int width, int height,
                              size_t stride);

wll_status wll_decoder_set_cache_limit(wll_decoder* dec, size_t bytes);
#endif

#ifdef __cplusplus
}
#endif

#endif /* WLL_H */
