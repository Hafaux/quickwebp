/* Copyright 2026 Anlatan Inc.
 * Modified for QuickWebP.
 * SPDX-License-Identifier: Apache-2.0 */

/* QuickWebP still-image codec. The original VP8L entry points preserve
 * every RGBA byte, including the colors of fully transparent pixels.
 * The explicit lossy entry points use VP8 for color and preserve alpha. */
#ifndef WLL_H
#define WLL_H
#define QUICKWEBP_NATIVE 1

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define QUICKWEBP_VERSION "0.4.0"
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
} wll_status;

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

/* FAST preserves WLL Fast bytes. COMPACT searches predictors, a palette,
 * color transforms and cache entries. HIGH retains the upstream high-effort
 * algorithm. DEFAULT is its legacy name and keeps its original ABI value.
 * All three are pixel-exact. New encoders select FAST. */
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
 * 100 uses 4:2:0 and may change RGB. Alpha is always exact. Dimensions
 * must be 1..WLL_LOSSY_MAX_DIMENSION. Free output with wll_free().
 * These calls leave the lossless level unchanged. */
wll_status wll_encoder_encode_lossy(wll_encoder* enc, const uint8_t* rgba,
                                    int width, int height, size_t stride,
                                    int quality, uint8_t** out, size_t* out_size);
wll_status wll_encode_lossy_rgba(const uint8_t* rgba, int width, int height,
                                 size_t stride, int quality, uint8_t** out,
                                 size_t* out_size);
/* Denser lossy VP8 on the same quality scale. Prediction, quantization
 * and filtering can change RGB relative to the fast preset. Alpha is exact. */
wll_status wll_encoder_encode_lossy_compact(wll_encoder* enc,
                                            const uint8_t* rgba, int width,
                                            int height, size_t stride,
                                            int quality, uint8_t** out,
                                            size_t* out_size);
wll_status wll_encode_lossy_compact_rgba(const uint8_t* rgba, int width,
                                         int height, size_t stride, int quality,
                                         uint8_t** out, size_t* out_size);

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

/* Encoders and decoders keep freed work buffers for reuse up to this many
 * bytes in total; larger buffers are released after each call. 0 keeps
 * none. */
#define WLL_DEFAULT_CACHE_LIMIT ((size_t)256 << 20)
wll_status wll_encoder_set_cache_limit(wll_encoder* enc, size_t bytes);
wll_status wll_decoder_set_cache_limit(wll_decoder* dec, size_t bytes);

#ifdef __cplusplus
}
#endif

#endif /* WLL_H */
