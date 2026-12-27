/* QuickWebP, libwebp 1.6 interface. Names and layouts copyright 2010
 * Google Inc., BSD-3-Clause. See libwebp-NOTICE. */
#ifndef WEBP_WEBP_MUX_TYPES_H_
#define WEBP_WEBP_MUX_TYPES_H_
#include "./types.h"
#include <string.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef enum WebPFeatureFlags {
  ANIMATION_FLAG = 2,
  XMP_FLAG = 4,
  EXIF_FLAG = 8,
  ALPHA_FLAG = 16,
  ICCP_FLAG = 32,
  ALL_VALID_FLAGS = 62
} WebPFeatureFlags;
typedef enum WebPMuxAnimDispose {
  WEBP_MUX_DISPOSE_NONE,
  WEBP_MUX_DISPOSE_BACKGROUND
} WebPMuxAnimDispose;
typedef enum WebPMuxAnimBlend { WEBP_MUX_BLEND, WEBP_MUX_NO_BLEND } WebPMuxAnimBlend;
typedef struct WebPData {
  const uint8_t *bytes;
  size_t size;
} WebPData;

static WEBP_INLINE void WebPDataInit(WebPData *data) {
  if (data) {
    data->bytes = NULL;
    data->size = 0;
  }
}
/* Only clear owned data. Iterator views belong to the demuxer. */
static WEBP_INLINE void WebPDataClear(WebPData *data) {
  if (data) {
    WebPFree((void *)data->bytes);
    WebPDataInit(data);
  }
}
WEBP_NODISCARD static WEBP_INLINE int WebPDataCopy(const WebPData *src, WebPData *dst) {
  if (!src || !dst) return 0;
  WebPDataInit(dst);
  if (!src->size || !src->bytes) return 1;
  uint8_t *copy = (uint8_t *)WebPMalloc(src->size);
  if (!copy) return 0;
  memcpy(copy, src->bytes, src->size);
  dst->size = src->size;
  dst->bytes = copy;
  return 1;
}
#ifdef __cplusplus
}
#endif
#endif
