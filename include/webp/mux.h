/* QuickWebP, libwebp 1.6 interface. Names and layouts copyright 2011
 * Google Inc., BSD-3-Clause. See libwebp-NOTICE. */
#ifndef WEBP_WEBP_MUX_H_
#define WEBP_WEBP_MUX_H_
#include "./mux_types.h"
#ifdef __cplusplus
extern "C" {
#endif
#define WEBP_MUX_ABI_VERSION 0x0109
typedef struct WebPMux WebPMux;
typedef enum WEBP_NODISCARD WebPMuxError {
  WEBP_MUX_OK = 1,
  WEBP_MUX_NOT_FOUND = 0,
  WEBP_MUX_INVALID_ARGUMENT = -1,
  WEBP_MUX_BAD_DATA = -2,
  WEBP_MUX_MEMORY_ERROR = -3,
  WEBP_MUX_NOT_ENOUGH_DATA = -4
} WebPMuxError;
typedef enum WebPChunkId {
  WEBP_CHUNK_VP8X,
  WEBP_CHUNK_ICCP,
  WEBP_CHUNK_ANIM,
  WEBP_CHUNK_ANMF,
  WEBP_CHUNK_DEPRECATED,
  WEBP_CHUNK_ALPHA,
  WEBP_CHUNK_IMAGE,
  WEBP_CHUNK_EXIF,
  WEBP_CHUNK_XMP,
  WEBP_CHUNK_UNKNOWN,
  WEBP_CHUNK_NIL
} WebPChunkId;
typedef struct WebPMuxFrameInfo {
  WebPData bitstream;
  int x_offset, y_offset, duration;
  WebPChunkId id;
  WebPMuxAnimDispose dispose_method;
  WebPMuxAnimBlend blend_method;
  uint32_t pad[1];
} WebPMuxFrameInfo;
typedef struct WebPMuxAnimParams {
  uint32_t bgcolor;
  int loop_count;
} WebPMuxAnimParams;
WEBP_EXTERN int WebPGetMuxVersion(void);
WEBP_NODISCARD WEBP_EXTERN WebPMux *WebPNewInternal(int);
WEBP_NODISCARD static WEBP_INLINE WebPMux *WebPMuxNew(void) {
  return WebPNewInternal(WEBP_MUX_ABI_VERSION);
}
WEBP_EXTERN void WebPMuxDelete(WebPMux *);
/* copy_data = 0 borrows the input. Keep it alive while the mux uses it. */
WEBP_NODISCARD WEBP_EXTERN WebPMux *WebPMuxCreateInternal(const WebPData *, int, int);
WEBP_NODISCARD static WEBP_INLINE WebPMux *WebPMuxCreate(const WebPData *data,
                                                         int copy_data) {
  return WebPMuxCreateInternal(data, copy_data, WEBP_MUX_ABI_VERSION);
}
WEBP_EXTERN WebPMuxError WebPMuxSetChunk(WebPMux *, const char tag[4], const WebPData *,
                                         int copy_data);
WEBP_EXTERN WebPMuxError WebPMuxGetChunk(const WebPMux *, const char tag[4], WebPData *);
WEBP_EXTERN WebPMuxError WebPMuxDeleteChunk(WebPMux *, const char tag[4]);
WEBP_EXTERN WebPMuxError WebPMuxSetImage(WebPMux *, const WebPData *, int copy_data);
WEBP_EXTERN WebPMuxError WebPMuxPushFrame(WebPMux *, const WebPMuxFrameInfo *, int copy_data);
/* Frame numbers start at 1. Zero selects the last. Clear the returned
 * bitstream with WebPDataClear. GetChunk instead returns a borrowed view. */
WEBP_EXTERN WebPMuxError WebPMuxGetFrame(const WebPMux *, uint32_t, WebPMuxFrameInfo *);
WEBP_EXTERN WebPMuxError WebPMuxDeleteFrame(WebPMux *, uint32_t);
WEBP_EXTERN WebPMuxError WebPMuxSetAnimationParams(WebPMux *, const WebPMuxAnimParams *);
WEBP_EXTERN WebPMuxError WebPMuxGetAnimationParams(const WebPMux *, WebPMuxAnimParams *);
WEBP_EXTERN WebPMuxError WebPMuxSetCanvasSize(WebPMux *, int, int);
WEBP_EXTERN WebPMuxError WebPMuxGetCanvasSize(const WebPMux *, int *, int *);
WEBP_EXTERN WebPMuxError WebPMuxGetFeatures(const WebPMux *, uint32_t *);
WEBP_EXTERN WebPMuxError WebPMuxNumChunks(const WebPMux *, WebPChunkId, int *);
WEBP_EXTERN WebPMuxError WebPMuxAssemble(WebPMux *, WebPData *);

typedef struct WebPAnimEncoder WebPAnimEncoder;
struct WebPPicture;
struct WebPConfig;
typedef struct WebPAnimEncoderOptions {
  WebPMuxAnimParams anim_params;
  int minimize_size, kmin, kmax, allow_mixed, verbose;
  uint32_t padding[4];
} WebPAnimEncoderOptions;
WEBP_EXTERN int WebPAnimEncoderOptionsInitInternal(WebPAnimEncoderOptions *, int);
WEBP_NODISCARD static WEBP_INLINE int WebPAnimEncoderOptionsInit(
    WebPAnimEncoderOptions *opt) {
  return WebPAnimEncoderOptionsInitInternal(opt, WEBP_MUX_ABI_VERSION);
}
WEBP_EXTERN WebPAnimEncoder *WebPAnimEncoderNewInternal(int, int,
                                                        const WebPAnimEncoderOptions *, int);
static WEBP_INLINE WebPAnimEncoder *WebPAnimEncoderNew(int w, int h,
                                                       const WebPAnimEncoderOptions *opt) {
  return WebPAnimEncoderNewInternal(w, h, opt, WEBP_MUX_ABI_VERSION);
}
/* Supply increasing start times in milliseconds. A final NULL picture sets
 * the end time. Use WebPDataClear on the assembled result. */
WEBP_NODISCARD WEBP_EXTERN int WebPAnimEncoderAdd(WebPAnimEncoder *, struct WebPPicture *,
                                                  int, const struct WebPConfig *);
WEBP_NODISCARD WEBP_EXTERN int WebPAnimEncoderAssemble(WebPAnimEncoder *, WebPData *);
WEBP_EXTERN const char *WebPAnimEncoderGetError(WebPAnimEncoder *);
WEBP_EXTERN void WebPAnimEncoderDelete(WebPAnimEncoder *);
WEBP_EXTERN WebPMuxError WebPAnimEncoderSetChunk(WebPAnimEncoder *, const char tag[4],
                                                 const WebPData *, int copy_data);
WEBP_EXTERN WebPMuxError WebPAnimEncoderGetChunk(const WebPAnimEncoder *, const char tag[4],
                                                 WebPData *);
WEBP_EXTERN WebPMuxError WebPAnimEncoderDeleteChunk(WebPAnimEncoder *, const char tag[4]);
#ifdef __cplusplus
}
#endif
#endif
