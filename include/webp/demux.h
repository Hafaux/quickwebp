/* QuickWebP, libwebp 1.6 interface. Names and layouts copyright 2012
 * Google Inc., BSD-3-Clause. See libwebp-NOTICE. */
#ifndef WEBP_WEBP_DEMUX_H_
#define WEBP_WEBP_DEMUX_H_
#include "./decode.h"
#include "./mux_types.h"
#ifdef __cplusplus
extern "C" {
#endif
#define WEBP_DEMUX_ABI_VERSION 0x0107
typedef struct WebPDemuxer WebPDemuxer;
typedef enum WebPDemuxState {
  WEBP_DEMUX_PARSE_ERROR = -1,
  WEBP_DEMUX_PARSING_HEADER,
  WEBP_DEMUX_PARSED_HEADER,
  WEBP_DEMUX_DONE
} WebPDemuxState;
typedef enum WebPFormatFeature {
  WEBP_FF_FORMAT_FLAGS,
  WEBP_FF_CANVAS_WIDTH,
  WEBP_FF_CANVAS_HEIGHT,
  WEBP_FF_LOOP_COUNT,
  WEBP_FF_BACKGROUND_COLOR,
  WEBP_FF_FRAME_COUNT
} WebPFormatFeature;
typedef struct WebPIterator {
  int frame_num, num_frames, x_offset, y_offset, width, height, duration;
  WebPMuxAnimDispose dispose_method;
  int complete;
  WebPData fragment;
  int has_alpha;
  WebPMuxAnimBlend blend_method;
  uint32_t pad[2];
  void *private_;
} WebPIterator;
typedef struct WebPChunkIterator {
  int chunk_num, num_chunks;
  WebPData chunk;
  uint32_t pad[6];
  void *private_;
} WebPChunkIterator;
WEBP_EXTERN int WebPGetDemuxVersion(void);
WEBP_NODISCARD WEBP_EXTERN WebPDemuxer *WebPDemuxInternal(const WebPData *, int,
                                                          WebPDemuxState *, int);
/* Keep input bytes unchanged for the demuxer's lifetime. For growing input,
 * delete the demuxer and call Partial again on the longer prefix. */
WEBP_NODISCARD static WEBP_INLINE WebPDemuxer *WebPDemux(const WebPData *data) {
  return WebPDemuxInternal(data, 0, NULL, WEBP_DEMUX_ABI_VERSION);
}
WEBP_NODISCARD static WEBP_INLINE WebPDemuxer *WebPDemuxPartial(const WebPData *data,
                                                                WebPDemuxState *state) {
  return WebPDemuxInternal(data, 1, state, WEBP_DEMUX_ABI_VERSION);
}
WEBP_EXTERN void WebPDemuxDelete(WebPDemuxer *);
WEBP_EXTERN uint32_t WebPDemuxGetI(const WebPDemuxer *, WebPFormatFeature);
/* Indices start at 1. Zero selects the last frame or matching chunk.
 * Release the iterator before deleting the demuxer. */
WEBP_NODISCARD WEBP_EXTERN int WebPDemuxGetFrame(const WebPDemuxer *, int, WebPIterator *);
WEBP_NODISCARD WEBP_EXTERN int WebPDemuxNextFrame(WebPIterator *);
WEBP_NODISCARD WEBP_EXTERN int WebPDemuxPrevFrame(WebPIterator *);
WEBP_EXTERN void WebPDemuxReleaseIterator(WebPIterator *);
WEBP_NODISCARD WEBP_EXTERN int WebPDemuxGetChunk(const WebPDemuxer *, const char tag[4], int,
                                                 WebPChunkIterator *);
WEBP_NODISCARD WEBP_EXTERN int WebPDemuxNextChunk(WebPChunkIterator *);
WEBP_NODISCARD WEBP_EXTERN int WebPDemuxPrevChunk(WebPChunkIterator *);
WEBP_EXTERN void WebPDemuxReleaseChunkIterator(WebPChunkIterator *);

typedef struct WebPAnimDecoder WebPAnimDecoder;
typedef struct WebPAnimDecoderOptions {
  WEBP_CSP_MODE color_mode; /* MODE_RGBA, MODE_BGRA, MODE_rgbA or MODE_bgrA */
  int use_threads;
  uint32_t padding[7];
} WebPAnimDecoderOptions;
typedef struct WebPAnimInfo {
  uint32_t canvas_width, canvas_height, loop_count, bgcolor, frame_count;
  uint32_t pad[4];
} WebPAnimInfo;
WEBP_NODISCARD WEBP_EXTERN int WebPAnimDecoderOptionsInitInternal(WebPAnimDecoderOptions *,
                                                                  int);
WEBP_NODISCARD static WEBP_INLINE int WebPAnimDecoderOptionsInit(
    WebPAnimDecoderOptions *opt) {
  return WebPAnimDecoderOptionsInitInternal(opt, WEBP_DEMUX_ABI_VERSION);
}
WEBP_NODISCARD WEBP_EXTERN WebPAnimDecoder *WebPAnimDecoderNewInternal(
    const WebPData *, const WebPAnimDecoderOptions *, int);
WEBP_NODISCARD static WEBP_INLINE WebPAnimDecoder *WebPAnimDecoderNew(
    const WebPData *data, const WebPAnimDecoderOptions *opt) {
  return WebPAnimDecoderNewInternal(data, opt, WEBP_DEMUX_ABI_VERSION);
}
WEBP_NODISCARD WEBP_EXTERN int WebPAnimDecoderGetInfo(const WebPAnimDecoder *,
                                                      WebPAnimInfo *);
/* The decoder owns the returned canvas. The timestamp is the frame end in ms. */
WEBP_NODISCARD WEBP_EXTERN int WebPAnimDecoderGetNext(WebPAnimDecoder *, uint8_t **, int *);
WEBP_NODISCARD WEBP_EXTERN int WebPAnimDecoderHasMoreFrames(const WebPAnimDecoder *);
WEBP_EXTERN void WebPAnimDecoderReset(WebPAnimDecoder *);
WEBP_EXTERN const WebPDemuxer *WebPAnimDecoderGetDemuxer(const WebPAnimDecoder *);
WEBP_EXTERN void WebPAnimDecoderDelete(WebPAnimDecoder *);
#ifdef __cplusplus
}
#endif
#endif
