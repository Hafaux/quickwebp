/* libwebp 1.6 compatible interface for QuickWebP: decoder.
 * The names, values and layouts are those of the public libwebp interface,
 * Copyright 2010 Google Inc., BSD-3-Clause. See NOTICE. */
#ifndef WEBP_WEBP_DECODE_H_
#define WEBP_WEBP_DECODE_H_

#include <stddef.h>

#include "./types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WEBP_DECODER_ABI_VERSION 0x0210 /* major (8 bits), minor (8 bits) */

typedef struct WebPRGBABuffer WebPRGBABuffer;
typedef struct WebPYUVABuffer WebPYUVABuffer;
typedef struct WebPDecBuffer WebPDecBuffer;
typedef struct WebPIDecoder WebPIDecoder;
typedef struct WebPBitstreamFeatures WebPBitstreamFeatures;
typedef struct WebPDecoderOptions WebPDecoderOptions;
typedef struct WebPDecoderConfig WebPDecoderConfig;

/* The libwebp version this library stands in for: 0x010600 is 1.6.0. */
WEBP_EXTERN int WebPGetDecoderVersion(void);

/* Returns 1 and the dimensions if the headers are valid. The output pointers
 * may be NULL. Bare VP8 and VP8L streams are accepted as well as files. */
WEBP_NODISCARD WEBP_EXTERN int WebPGetInfo(const uint8_t* data,
                                           size_t data_size, int* width,
                                           int* height);

/* ---- One call ----
 *
 * Return the samples or NULL on error. Release them with WebPFree(). The name
 * gives the order of the bytes. RGB and BGR drop the alpha channel. */
WEBP_NODISCARD WEBP_EXTERN uint8_t* WebPDecodeRGBA(const uint8_t* data,
                                                   size_t data_size, int* width,
                                                   int* height);
WEBP_NODISCARD WEBP_EXTERN uint8_t* WebPDecodeARGB(const uint8_t* data,
                                                   size_t data_size, int* width,
                                                   int* height);
WEBP_NODISCARD WEBP_EXTERN uint8_t* WebPDecodeBGRA(const uint8_t* data,
                                                   size_t data_size, int* width,
                                                   int* height);
WEBP_NODISCARD WEBP_EXTERN uint8_t* WebPDecodeRGB(const uint8_t* data,
                                                  size_t data_size, int* width,
                                                  int* height);
WEBP_NODISCARD WEBP_EXTERN uint8_t* WebPDecodeBGR(const uint8_t* data,
                                                  size_t data_size, int* width,
                                                  int* height);

/* Returns the luma plane. *u and *v point into the same allocation. The chroma
 * planes have (width + 1) / 2 by (height + 1) / 2 samples. */
WEBP_NODISCARD WEBP_EXTERN uint8_t* WebPDecodeYUV(
    const uint8_t* data, size_t data_size, int* width, int* height, uint8_t** u,
    uint8_t** v, int* stride, int* uv_stride);

/* Decode into memory of the caller and return `output_buffer`, or NULL on
 * error or if the buffer is too small. Strides are in bytes. */
WEBP_NODISCARD WEBP_EXTERN uint8_t* WebPDecodeRGBAInto(
    const uint8_t* data, size_t data_size, uint8_t* output_buffer,
    size_t output_buffer_size, int output_stride);
WEBP_NODISCARD WEBP_EXTERN uint8_t* WebPDecodeARGBInto(
    const uint8_t* data, size_t data_size, uint8_t* output_buffer,
    size_t output_buffer_size, int output_stride);
WEBP_NODISCARD WEBP_EXTERN uint8_t* WebPDecodeBGRAInto(
    const uint8_t* data, size_t data_size, uint8_t* output_buffer,
    size_t output_buffer_size, int output_stride);
WEBP_NODISCARD WEBP_EXTERN uint8_t* WebPDecodeRGBInto(
    const uint8_t* data, size_t data_size, uint8_t* output_buffer,
    size_t output_buffer_size, int output_stride);
WEBP_NODISCARD WEBP_EXTERN uint8_t* WebPDecodeBGRInto(
    const uint8_t* data, size_t data_size, uint8_t* output_buffer,
    size_t output_buffer_size, int output_stride);
WEBP_NODISCARD WEBP_EXTERN uint8_t* WebPDecodeYUVInto(
    const uint8_t* data, size_t data_size, uint8_t* luma, size_t luma_size,
    int luma_stride, uint8_t* u, size_t u_size, int u_stride, uint8_t* v,
    size_t v_size, int v_stride);

/* ---- Output buffer ----
 *
 * Capitals give the byte order. Lower case marks premultiplied color. The
 * 16-bit modes store RRRRGGGG BBBBAAAA and RRRRRGGG GGGBBBBB. */
typedef enum WEBP_CSP_MODE {
  MODE_RGB = 0,
  MODE_RGBA = 1,
  MODE_BGR = 2,
  MODE_BGRA = 3,
  MODE_ARGB = 4,
  MODE_RGBA_4444 = 5,
  MODE_RGB_565 = 6,
  MODE_rgbA = 7,
  MODE_bgrA = 8,
  MODE_Argb = 9,
  MODE_rgbA_4444 = 10,
  MODE_YUV = 11,
  MODE_YUVA = 12,
  MODE_LAST = 13
} WEBP_CSP_MODE;

static WEBP_INLINE int WebPIsPremultipliedMode(WEBP_CSP_MODE mode) {
  return mode == MODE_rgbA || mode == MODE_bgrA || mode == MODE_Argb ||
         mode == MODE_rgbA_4444;
}

static WEBP_INLINE int WebPIsAlphaMode(WEBP_CSP_MODE mode) {
  return mode == MODE_RGBA || mode == MODE_BGRA || mode == MODE_ARGB ||
         mode == MODE_RGBA_4444 || mode == MODE_YUVA ||
         WebPIsPremultipliedMode(mode);
}

static WEBP_INLINE int WebPIsRGBMode(WEBP_CSP_MODE mode) {
  return mode < MODE_YUV;
}

struct WebPRGBABuffer {
  uint8_t* rgba;
  int stride;  /* bytes */
  size_t size; /* bytes */
};

struct WebPYUVABuffer {
  uint8_t *y, *u, *v, *a;
  int y_stride;
  int u_stride, v_stride;
  int a_stride;
  size_t y_size;
  size_t u_size, v_size;
  size_t a_size;
};

struct WebPDecBuffer {
  WEBP_CSP_MODE colorspace;
  int width, height;
  int is_external_memory; /* nonzero if `u` refers to memory of the caller. 2
                           * or more avoids reading it back if it is slow. */
  union {
    WebPRGBABuffer RGBA;
    WebPYUVABuffer YUVA;
  } u;
  uint32_t pad[4];
  uint8_t* private_memory;
};

/* Checks the ABI version in the last argument. Use WebPInitDecBuffer(). */
WEBP_NODISCARD WEBP_EXTERN int WebPInitDecBufferInternal(WebPDecBuffer*, int);

/* Must succeed before any other use of a buffer. */
WEBP_NODISCARD static WEBP_INLINE int WebPInitDecBuffer(WebPDecBuffer* buffer) {
  return WebPInitDecBufferInternal(buffer, WEBP_DECODER_ABI_VERSION);
}

/* Releases the memory the library allocated, not the object itself. */
WEBP_EXTERN void WebPFreeDecBuffer(WebPDecBuffer* buffer);

typedef enum WEBP_NODISCARD VP8StatusCode {
  VP8_STATUS_OK = 0,
  VP8_STATUS_OUT_OF_MEMORY,
  VP8_STATUS_INVALID_PARAM,
  VP8_STATUS_BITSTREAM_ERROR,
  VP8_STATUS_UNSUPPORTED_FEATURE,
  VP8_STATUS_SUSPENDED,
  VP8_STATUS_USER_ABORT,
  VP8_STATUS_NOT_ENOUGH_DATA
} VP8StatusCode;

/* ---- Incremental decoding ----
 *
 * Feed the file in parts while the status is VP8_STATUS_SUSPENDED. The rows
 * completed so far are available after every call. The constructors return NULL
 * on error. Delete the object with WebPIDelete(). */

/* `output_buffer` must outlive the decoder. NULL selects MODE_RGB in memory of
 * the library. Pointers, strides and sizes of external memory may change
 * between calls, nothing else may. */
WEBP_NODISCARD WEBP_EXTERN WebPIDecoder* WebPINewDecoder(
    WebPDecBuffer* output_buffer);

/* If `output_buffer` is NULL the memory is allocated when it is needed. */
WEBP_NODISCARD WEBP_EXTERN WebPIDecoder* WebPINewRGB(WEBP_CSP_MODE csp,
                                                     uint8_t* output_buffer,
                                                     size_t output_buffer_size,
                                                     int output_stride);

/* `a` may be NULL. If `luma` is NULL the other arguments are ignored and
 * MODE_YUVA planes are allocated. */
WEBP_NODISCARD WEBP_EXTERN WebPIDecoder* WebPINewYUVA(
    uint8_t* luma, size_t luma_size, int luma_stride, uint8_t* u, size_t u_size,
    int u_stride, uint8_t* v, size_t v_size, int v_stride, uint8_t* a,
    size_t a_size, int a_stride);
WEBP_NODISCARD WEBP_EXTERN WebPIDecoder* WebPINewYUV(
    uint8_t* luma, size_t luma_size, int luma_stride, uint8_t* u, size_t u_size,
    int u_stride, uint8_t* v, size_t v_size, int v_stride);

WEBP_EXTERN void WebPIDelete(WebPIDecoder* idec);

/* Append copies the next part of the file. Update takes all data so far, which
 * may have moved, and copies nothing. Use one of them throughout. */
WEBP_EXTERN VP8StatusCode WebPIAppend(WebPIDecoder* idec, const uint8_t* data,
                                      size_t data_size);
WEBP_EXTERN VP8StatusCode WebPIUpdate(WebPIDecoder* idec, const uint8_t* data,
                                      size_t data_size);

/* Return the samples decoded so far, or NULL before the first ones. *last_y is
 * the number of complete rows. All output pointers may be NULL. */
WEBP_NODISCARD WEBP_EXTERN uint8_t* WebPIDecGetRGB(const WebPIDecoder* idec,
                                                   int* last_y, int* width,
                                                   int* height, int* stride);
/* *a is NULL without an alpha plane. */
WEBP_NODISCARD WEBP_EXTERN uint8_t* WebPIDecGetYUVA(
    const WebPIDecoder* idec, int* last_y, uint8_t** u, uint8_t** v,
    uint8_t** a, int* width, int* height, int* stride, int* uv_stride,
    int* a_stride);

WEBP_NODISCARD static WEBP_INLINE uint8_t* WebPIDecGetYUV(
    const WebPIDecoder* idec, int* last_y, uint8_t** u, uint8_t** v, int* width,
    int* height, int* stride, int* uv_stride) {
  return WebPIDecGetYUVA(idec, last_y, u, v, NULL, width, height, stride,
                         uv_stride, NULL);
}

/* The rectangle completed so far. Returns NULL before decoding starts. */
WEBP_NODISCARD WEBP_EXTERN const WebPDecBuffer* WebPIDecodedArea(
    const WebPIDecoder* idec, int* left, int* top, int* width, int* height);

/* ---- Advanced decoding ----
 *
 * Call WebPInitDecoderConfig(), change `options` and `output` as needed, then
 * WebPDecode(). Release the output with WebPFreeDecBuffer(). */

struct WebPBitstreamFeatures {
  int width;
  int height;
  int has_alpha;
  int has_animation;
  int format; /* 0 undefined or mixed, 1 lossy, 2 lossless */
  uint32_t pad[5];
};

/* Checks the ABI version in the last argument. Use WebPGetFeatures(). */
WEBP_EXTERN VP8StatusCode WebPGetFeaturesInternal(const uint8_t*, size_t,
                                                  WebPBitstreamFeatures*, int);

/* Returns VP8_STATUS_NOT_ENOUGH_DATA if the headers are incomplete. */
static WEBP_INLINE VP8StatusCode WebPGetFeatures(
    const uint8_t* data, size_t data_size, WebPBitstreamFeatures* features) {
  return WebPGetFeaturesInternal(data, data_size, features,
                                 WEBP_DECODER_ABI_VERSION);
}

struct WebPDecoderOptions {
  int bypass_filtering;            /* 1 skips the in-loop filter */
  int no_fancy_upsampling;         /* 1 repeats the chroma samples */
  int use_cropping;                /* 1 crops before scaling */
  int crop_left, crop_top;         /* lossy files round these down to even */
  int crop_width, crop_height;
  int use_scaling;
  int scaled_width, scaled_height; /* 0 keeps the aspect ratio */
  int use_threads;                 /* 0 uses only the calling thread */
  int dithering_strength;          /* 0..100 */
  int flip;                        /* 1 flips vertically */
  int alpha_dithering_strength;    /* 0..100 */
  uint32_t pad[5];
};

struct WebPDecoderConfig {
  WebPBitstreamFeatures input;
  WebPDecBuffer output;
  WebPDecoderOptions options;
};

/* Checks the ABI version in the last argument. Use WebPInitDecoderConfig(). */
WEBP_NODISCARD WEBP_EXTERN int WebPInitDecoderConfigInternal(WebPDecoderConfig*,
                                                             int);

WEBP_NODISCARD static WEBP_INLINE int WebPInitDecoderConfig(
    WebPDecoderConfig* config) {
  return WebPInitDecoderConfigInternal(config, WEBP_DECODER_ABI_VERSION);
}

/* Returns 1 if every option is within its range. */
WEBP_NODISCARD WEBP_EXTERN int WebPValidateDecoderConfig(
    const WebPDecoderConfig* config);

/* An incremental decoder with options. `data` may be NULL, or hold the start of
 * the file to fill in config->input. It must be fed again in that case. `config`
 * may be NULL and must outlive the decoder otherwise. */
WEBP_NODISCARD WEBP_EXTERN WebPIDecoder* WebPIDecode(const uint8_t* data,
                                                     size_t data_size,
                                                     WebPDecoderConfig* config);

WEBP_EXTERN VP8StatusCode WebPDecode(const uint8_t* data, size_t data_size,
                                     WebPDecoderConfig* config);

#ifdef __cplusplus
}
#endif

#endif /* WEBP_WEBP_DECODE_H_ */
