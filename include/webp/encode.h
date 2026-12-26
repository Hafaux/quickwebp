/* libwebp 1.6 compatible interface for QuickWebP: encoder.
 * The names, values and layouts are those of the public libwebp interface,
 * Copyright 2011 Google Inc., BSD-3-Clause. See NOTICE. */
#ifndef WEBP_WEBP_ENCODE_H_
#define WEBP_WEBP_ENCODE_H_

#include <stddef.h>

#include "./types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WEBP_ENCODER_ABI_VERSION 0x0210 /* major (8 bits), minor (8 bits) */

typedef struct WebPConfig WebPConfig;
typedef struct WebPPicture WebPPicture;
typedef struct WebPAuxStats WebPAuxStats;
typedef struct WebPMemoryWriter WebPMemoryWriter;

/* The libwebp version this library stands in for: 0x010600 is 1.6.0. */
WEBP_EXTERN int WebPGetEncoderVersion(void);

/* ---- One call ----
 *
 * Return the size of the file stored in *output, or 0 on error. Release the
 * file with WebPFree(). `stride` is in bytes. The quality of the lossy calls
 * goes from 0 (smallest) to 100 (best). */
WEBP_EXTERN size_t WebPEncodeRGB(const uint8_t* rgb, int width, int height,
                                 int stride, float quality_factor,
                                 uint8_t** output);
WEBP_EXTERN size_t WebPEncodeBGR(const uint8_t* bgr, int width, int height,
                                 int stride, float quality_factor,
                                 uint8_t** output);
WEBP_EXTERN size_t WebPEncodeRGBA(const uint8_t* rgba, int width, int height,
                                  int stride, float quality_factor,
                                  uint8_t** output);
WEBP_EXTERN size_t WebPEncodeBGRA(const uint8_t* bgra, int width, int height,
                                  int stride, float quality_factor,
                                  uint8_t** output);

/* QuickWebP preserves RGB under zero alpha in these lossless calls.
 * For the same guarantee across implementations use WebPEncode() with
 * WebPConfig::exact set to 1. */
WEBP_EXTERN size_t WebPEncodeLosslessRGB(const uint8_t* rgb, int width,
                                         int height, int stride,
                                         uint8_t** output);
WEBP_EXTERN size_t WebPEncodeLosslessBGR(const uint8_t* bgr, int width,
                                         int height, int stride,
                                         uint8_t** output);
WEBP_EXTERN size_t WebPEncodeLosslessRGBA(const uint8_t* rgba, int width,
                                          int height, int stride,
                                          uint8_t** output);
WEBP_EXTERN size_t WebPEncodeLosslessBGRA(const uint8_t* bgra, int width,
                                          int height, int stride,
                                          uint8_t** output);

/* ---- Configuration ---- */

typedef enum WebPImageHint {
  WEBP_HINT_DEFAULT = 0,
  WEBP_HINT_PICTURE, /* portrait, indoor shot */
  WEBP_HINT_PHOTO,   /* outdoor photograph */
  WEBP_HINT_GRAPH,   /* discrete tones: graph, map tile */
  WEBP_HINT_LAST
} WebPImageHint;

struct WebPConfig {
  int lossless;             /* 0 lossy (default), 1 lossless */
  float quality;            /* 0..100. Effort if lossless. */
  int method;               /* 0 (fast) .. 6 (slow, smaller) */
  WebPImageHint image_hint; /* lossless only */
  int target_size;          /* bytes, 0 for none. Overrides quality and
                             * target_PSNR. Needs pass > 1. */
  float target_PSNR;        /* dB, 0 for none. Overrides quality.
                             * Needs pass > 1. */
  int segments;             /* 1..4, most segments to use */
  int sns_strength;         /* spatial noise shaping, 0..100 */
  int filter_strength;      /* 0 (off) .. 100 */
  int filter_sharpness;     /* 0 (sharpest) .. 7 */
  int filter_type;          /* 0 simple, 1 strong */
  int autofilter;           /* 1 adjusts the filter strength by trial */
  int alpha_compression;    /* 0 none, 1 lossless (default) */
  int alpha_filtering;      /* 0 none, 1 fast (default), 2 best */
  int alpha_quality;        /* 0..100, 100 (default) is lossless */
  int pass;                 /* 1..10, most passes to reach a target */
  int show_compressed;      /* 1 returns the compressed picture in the YUV
                             * planes, without the in-loop filter */
  int preprocessing;        /* bits: 1 smooths segments, 2 dithers,
                             * 4 as use_sharp_yuv */
  int partitions;           /* log2 of the token partitions, 0..3 */
  int partition_limit;      /* 0..100. 100 avoids small prediction blocks. Lower
                             * values have no effect, as the encoder retries by
                             * itself if the 512 KiB partition overflows. */
  int emulate_jpeg_size;    /* 1 aims for the size of a JPEG of this quality */
  int thread_level;         /* 0 uses only the calling thread */
  int low_memory;           /* 1 uses less memory and more time */
  int near_lossless;        /* 0 (most loss) .. 100 (off, default) */
  int exact;                /* 1 keeps the RGB under transparent areas */
  int use_delta_palette;    /* reserved */
  int use_sharp_yuv;        /* 1 for a slower, sharper RGB to YUV conversion */
  int qmin, qmax;           /* permitted quality range */
};

typedef enum WebPPreset {
  WEBP_PRESET_DEFAULT = 0,
  WEBP_PRESET_PICTURE, /* portrait, indoor shot */
  WEBP_PRESET_PHOTO,   /* outdoor photograph */
  WEBP_PRESET_DRAWING, /* line drawing with high contrast */
  WEBP_PRESET_ICON,    /* small colorful image */
  WEBP_PRESET_TEXT
} WebPPreset;

/* Checks the ABI version in the last argument. Use the wrappers below. */
WEBP_NODISCARD WEBP_EXTERN int WebPConfigInitInternal(WebPConfig*, WebPPreset,
                                                      float, int);

/* Initialize a configuration. All return 0 on error. The first selects lossy
 * coding with quality 75. */
WEBP_NODISCARD static WEBP_INLINE int WebPConfigInit(WebPConfig* config) {
  return WebPConfigInitInternal(config, WEBP_PRESET_DEFAULT, 75.f,
                                WEBP_ENCODER_ABI_VERSION);
}

WEBP_NODISCARD static WEBP_INLINE int WebPConfigPreset(WebPConfig* config,
                                                       WebPPreset preset,
                                                       float quality) {
  return WebPConfigInitInternal(config, preset, quality,
                                WEBP_ENCODER_ABI_VERSION);
}

/* Switches an initialized configuration to lossless coding. `level` goes from
 * 0 (fastest) to 9 (smallest). Sets `lossless`, `method` and `quality`. */
WEBP_NODISCARD WEBP_EXTERN int WebPConfigLosslessPreset(WebPConfig* config,
                                                        int level);

/* Returns 1 if every field is within its range. */
WEBP_NODISCARD WEBP_EXTERN int WebPValidateConfig(const WebPConfig* config);

/* ---- Statistics and output ---- */

struct WebPAuxStats {
  int coded_size;
  float PSNR[5];            /* Y, U, V, all three, alpha */
  int block_count[3];       /* 4x4, 16x16 and skipped macroblocks */
  int header_bytes[2];      /* headers, prediction modes */
  int residual_bytes[3][4]; /* luma DC, luma AC, chroma per segment, estimated */
  int segment_size[4];      /* macroblocks */
  int segment_quant[4];
  int segment_level[4];     /* filter strength 0..63 */
  int alpha_data_size;
  int layer_data_size;      /* always 0 */
  /* lossless */
  uint32_t lossless_features; /* bits: 1 predictor, 2 cross-color,
                               * 4 subtract green, 8 color indexing */
  int histogram_bits;
  int transform_bits;
  int cache_bits;
  int palette_size;
  int lossless_size;
  int lossless_hdr_size;
  int lossless_data_size;
  int cross_color_transform_bits;
  uint32_t pad[1];
};

/* Receives consecutive parts of the file. Returns 0 to report an error. */
typedef int (*WebPWriterFunction)(const uint8_t* data, size_t data_size,
                                  const WebPPicture* picture);

/* A growing buffer. Use WebPMemoryWrite() as the writer and a pointer to this
 * object as WebPPicture::custom_ptr. */
struct WebPMemoryWriter {
  uint8_t* mem;
  size_t size;
  size_t max_size;
  uint32_t pad[1];
};

WEBP_EXTERN void WebPMemoryWriterInit(WebPMemoryWriter* writer);
WEBP_EXTERN void WebPMemoryWriterClear(WebPMemoryWriter* writer);
WEBP_NODISCARD WEBP_EXTERN int WebPMemoryWrite(const uint8_t* data,
                                               size_t data_size,
                                               const WebPPicture* picture);

/* Called between stages with increasing values from 0 to 100. Returns 0 to
 * abort with VP8_ENC_ERROR_USER_ABORT. */
typedef int (*WebPProgressHook)(int percent, const WebPPicture* picture);

/* ---- Picture ---- */

typedef enum WebPEncCSP {
  WEBP_YUV420 = 0,
  WEBP_YUV420A = 4,
  WEBP_CSP_UV_MASK = 3,
  WEBP_CSP_ALPHA_BIT = 4
} WebPEncCSP;

typedef enum WebPEncodingError {
  VP8_ENC_OK = 0,
  VP8_ENC_ERROR_OUT_OF_MEMORY,
  VP8_ENC_ERROR_BITSTREAM_OUT_OF_MEMORY,
  VP8_ENC_ERROR_NULL_PARAMETER,
  VP8_ENC_ERROR_INVALID_CONFIGURATION,
  VP8_ENC_ERROR_BAD_DIMENSION,
  VP8_ENC_ERROR_PARTITION0_OVERFLOW, /* over 512 KiB */
  VP8_ENC_ERROR_PARTITION_OVERFLOW,  /* over 16 MiB */
  VP8_ENC_ERROR_BAD_WRITE,
  VP8_ENC_ERROR_FILE_TOO_BIG,
  VP8_ENC_ERROR_USER_ABORT,
  VP8_ENC_ERROR_LAST
} WebPEncodingError;

#define WEBP_MAX_DIMENSION 16383

struct WebPPicture {
  /* Input. `use_argb` selects between the YUV(A) and the ARGB samples. Once
   * initialized, the plane pointers may refer to memory of the caller. */
  int use_argb;
  WebPEncCSP colorspace;
  int width, height;
  uint8_t *y, *u, *v;
  int y_stride, uv_stride;
  uint8_t* a;
  int a_stride;
  uint32_t pad1[2];
  uint32_t* argb;  /* 0xAARRGGBB in native byte order */
  int argb_stride; /* in pixels */
  uint32_t pad2[3];

  /* Output */
  WebPWriterFunction writer; /* WebPPictureInit() sets one without effect */
  void* custom_ptr;
  int extra_info_type; /* 1 prediction (1 16x16, 0 4x4), 2 segment,
                        * 3 quantizer, 4 16x16 mode, 5 chroma mode, 6 bits,
                        * 7 squared error */
  uint8_t* extra_info; /* NULL or one byte per macroblock (lossy only) */

  /* Reports */
  WebPAuxStats* stats; /* may be NULL */
  WebPEncodingError error_code;
  WebPProgressHook progress_hook; /* may be NULL */
  void* user_data;

  uint32_t pad3[3];
  uint8_t *pad4, *pad5;
  uint32_t pad6[8];

  /* Private */
  void* memory_;
  void* memory_argb_;
  void* pad7[2];
};

/* Checks the ABI version in the last argument. Use WebPPictureInit(). */
WEBP_NODISCARD WEBP_EXTERN int WebPPictureInitInternal(WebPPicture*, int);

/* Must succeed before any other use of a picture. */
WEBP_NODISCARD static WEBP_INLINE int WebPPictureInit(WebPPicture* picture) {
  return WebPPictureInitInternal(picture, WEBP_ENCODER_ABI_VERSION);
}

/* Unless noted otherwise the functions below return 0 on error. */

/* Allocates the planes selected by `use_argb`, `colorspace`, `width` and
 * `height`, after releasing those the picture owns. */
WEBP_NODISCARD WEBP_EXTERN int WebPPictureAlloc(WebPPicture* picture);

/* Releases the planes. Keeps all other fields and the object itself. */
WEBP_EXTERN void WebPPictureFree(WebPPicture* picture);

/* Makes a deep copy. `dst` need not be initialized. */
WEBP_NODISCARD WEBP_EXTERN int WebPPictureCopy(const WebPPicture* src,
                                               WebPPicture* dst);

/* Compares two planes whose samples are `x_step` bytes apart. `type` is 0 for
 * PSNR, 1 for SSIM and 2 for LSIM. `result` is in dB. */
WEBP_NODISCARD WEBP_EXTERN int WebPPlaneDistortion(
    const uint8_t* src, size_t src_stride, const uint8_t* ref,
    size_t ref_stride, int width, int height, size_t x_step, int type,
    float* distortion, float* result);

/* As above, for the B, G, R and A channels and all of them together. */
WEBP_NODISCARD WEBP_EXTERN int WebPPictureDistortion(const WebPPicture* src,
                                                     const WebPPicture* ref,
                                                     int metric_type,
                                                     float result[5]);

/* The rectangle must lie within the picture. For YUV pictures `left` and `top`
 * are rounded down to even values. A view shares the samples of `src`. */
WEBP_NODISCARD WEBP_EXTERN int WebPPictureCrop(WebPPicture* picture, int left,
                                               int top, int width, int height);
WEBP_NODISCARD WEBP_EXTERN int WebPPictureView(const WebPPicture* src, int left,
                                               int top, int width, int height,
                                               WebPPicture* dst);
/* Returns 1 if the picture does not own its samples. */
WEBP_EXTERN int WebPPictureIsView(const WebPPicture* picture);

/* If one dimension is 0 it follows from the aspect ratio. */
WEBP_NODISCARD WEBP_EXTERN int WebPPictureRescale(WebPPicture* picture,
                                                  int width, int height);

/* Import packed samples of `width` x `height` pixels into the planes selected
 * by `use_argb`. The X variants ignore the fourth byte. Strides in bytes. */
WEBP_NODISCARD WEBP_EXTERN int WebPPictureImportRGB(WebPPicture* picture,
                                                    const uint8_t* rgb,
                                                    int rgb_stride);
WEBP_NODISCARD WEBP_EXTERN int WebPPictureImportRGBA(WebPPicture* picture,
                                                     const uint8_t* rgba,
                                                     int rgba_stride);
WEBP_NODISCARD WEBP_EXTERN int WebPPictureImportRGBX(WebPPicture* picture,
                                                     const uint8_t* rgbx,
                                                     int rgbx_stride);
WEBP_NODISCARD WEBP_EXTERN int WebPPictureImportBGR(WebPPicture* picture,
                                                    const uint8_t* bgr,
                                                    int bgr_stride);
WEBP_NODISCARD WEBP_EXTERN int WebPPictureImportBGRA(WebPPicture* picture,
                                                     const uint8_t* bgra,
                                                     int bgra_stride);
WEBP_NODISCARD WEBP_EXTERN int WebPPictureImportBGRX(WebPPicture* picture,
                                                     const uint8_t* bgrx,
                                                     int bgrx_stride);

/* Convert the ARGB samples to YUV420, with alpha if any pixel needs it, and
 * clear `use_argb`. `dithering` is 0 (none) to 1. The last two are the same
 * slower conversion with better detail at color edges. */
WEBP_NODISCARD WEBP_EXTERN int WebPPictureARGBToYUVA(
    WebPPicture* picture, WebPEncCSP /* WEBP_YUV420 */);
WEBP_NODISCARD WEBP_EXTERN int WebPPictureARGBToYUVADithered(
    WebPPicture* picture, WebPEncCSP colorspace, float dithering);
WEBP_NODISCARD WEBP_EXTERN int WebPPictureSharpARGBToYUVA(WebPPicture* picture);
WEBP_NODISCARD WEBP_EXTERN int WebPPictureSmartARGBToYUVA(WebPPicture* picture);

/* The reverse conversion. Sets `use_argb`. */
WEBP_NODISCARD WEBP_EXTERN int WebPPictureYUVAToARGB(WebPPicture* picture);

/* Flattens the color of transparent areas so that they compress well. */
WEBP_EXTERN void WebPCleanupTransparentArea(WebPPicture* picture);

/* Returns 1 if any alpha value is below 255. */
WEBP_EXTERN int WebPPictureHasTransparency(const WebPPicture* picture);

/* Blends with an opaque 0xRRGGBB color. */
WEBP_EXTERN void WebPBlendAlpha(WebPPicture* picture, uint32_t background_rgb);

/* Encodes a picture through its writer. Returns 0 on error and sets
 * WebPPicture::error_code. Converts the samples in `picture` if they are not
 * in the format of the codec: ARGB for lossless, YUV for lossy. */
WEBP_NODISCARD WEBP_EXTERN int WebPEncode(const WebPConfig* config,
                                          WebPPicture* picture);

#ifdef __cplusplus
}
#endif

#endif /* WEBP_WEBP_ENCODE_H_ */
