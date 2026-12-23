/* SPDX-License-Identifier: Apache-2.0 */
/* The WebP container (RFC 9649, section 2) for data that may still be growing.
 * QuickWebP itself only reads complete files. */
#include <string.h>

#include "compat.h"

enum { CHUNK = 8, RIFF = 12 };
static const uint32_t max_payload = UINT32_MAX - CHUNK - 1;

static uint32_t le24(const uint8_t *p) {
  return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16;
}
static uint32_t le32(const uint8_t *p) { return le24(p) | (uint32_t)p[3] << 24; }
static int tagged(const uint8_t *p, const char *tag) { return !memcmp(p, tag, 4); }

static VP8StatusCode image_header(qwc_file *f, int *width, int *height) {
  const uint8_t *p = f->image;
  if (f->lossless) {
    if (f->available < 5) return VP8_STATUS_NOT_ENOUGH_DATA;
    const uint32_t bits = le32(p + 1);
    if (p[0] != 0x2f || bits >> 29) return VP8_STATUS_BITSTREAM_ERROR;
    *width = 1 + (bits & 16383);
    *height = 1 + (bits >> 14 & 16383);
    f->has_alpha = bits >> 28 & 1;
    return VP8_STATUS_OK;
  }
  if (f->available < 10) return VP8_STATUS_NOT_ENOUGH_DATA;
  /* A shown key frame of a known profile, with room for its first partition. */
  if ((p[0] & 25) != 16 || memcmp(p + 3, "\x9d\x01\x2a", 3) || le24(p) >> 5 >= f->size)
    return VP8_STATUS_BITSTREAM_ERROR;
  *width = (p[6] | p[7] << 8) & 16383;
  *height = (p[8] | p[9] << 8) & 16383;
  return *width && *height ? VP8_STATUS_OK : VP8_STATUS_BITSTREAM_ERROR;
}

VP8StatusCode qwc_parse(const uint8_t *data, size_t size, int whole, qwc_file *f) {
  memset(f, 0, sizeof(*f));
  if (!data) return VP8_STATUS_INVALID_PARAM;
  if (size < RIFF) return VP8_STATUS_NOT_ENOUGH_DATA;
  const uint8_t *p = data;
  size_t left = size, room = 0; /* room: what the RIFF header leaves for chunks */
  const int riff = tagged(p, "RIFF");
  if (riff) {
    const uint32_t n = le32(p + 4);
    if (!tagged(p + 8, "WEBP") || n < RIFF || n > max_payload)
      return VP8_STATUS_BITSTREAM_ERROR;
    if (whole && n > size - CHUNK) return VP8_STATUS_NOT_ENOUGH_DATA;
    left = (size - CHUNK < n ? size - CHUNK : n) - 4;
    room = n - 4;
    p += RIFF;
  }

  int extended = 0, width = 0, height = 0, canvas_alpha = 0;
  if (left < CHUNK) return VP8_STATUS_NOT_ENOUGH_DATA;
  if (tagged(p, "VP8X")) {
    if (le32(p + 4) != 10) return VP8_STATUS_BITSTREAM_ERROR;
    if (left < CHUNK + 10) return VP8_STATUS_NOT_ENOUGH_DATA;
    const uint8_t flags = p[8];
    f->width = 1 + (int)le24(p + 12);
    f->height = 1 + (int)le24(p + 15);
    if (!riff || (uint64_t)f->width * f->height >> 32) return VP8_STATUS_BITSTREAM_ERROR;
    f->has_alpha = canvas_alpha = flags >> 4 & 1;
    f->animated = flags >> 1 & 1;
    if (f->animated) return VP8_STATUS_OK;
    extended = 1;
    p += CHUNK + 10;
    left -= CHUNK + 10;
    if (room < CHUNK + 10) return VP8_STATUS_BITSTREAM_ERROR;
    room -= CHUNK + 10;
  }

  if (extended || (!riff && tagged(p, "ALPH"))) {
    for (;;) {
      if (left < CHUNK) return VP8_STATUS_NOT_ENOUGH_DATA;
      const uint32_t n = le32(p + 4);
      if (n > max_payload) return VP8_STATUS_BITSTREAM_ERROR;
      const size_t step = CHUNK + (size_t)n + (n & 1);
      if (riff && step > room) return VP8_STATUS_BITSTREAM_ERROR;
      if (tagged(p, "VP8 ") || tagged(p, "VP8L")) break;
      if (left < step) return VP8_STATUS_NOT_ENOUGH_DATA;
      if (tagged(p, "ALPH")) {
        f->alpha = p + CHUNK;
        f->alpha_size = n;
      }
      p += step;
      left -= step;
      room -= riff ? step : 0;
    }
  }

  if (left < CHUNK) return VP8_STATUS_NOT_ENOUGH_DATA;
  if (tagged(p, "VP8 ") || tagged(p, "VP8L")) {
    f->lossless = p[3] == 0x4c;
    f->size = le32(p + 4);
    if (f->size > max_payload || (riff && f->size > room - CHUNK))
      return VP8_STATUS_BITSTREAM_ERROR;
    p += CHUNK;
    left -= CHUNK;
    if (whole && f->size > left) return VP8_STATUS_NOT_ENOUGH_DATA;
    f->available = left < f->size ? left : f->size;
  } else {
    /* A bare stream. It has no size of its own. */
    f->lossless = p[0] == 0x2f && !(p[4] >> 5);
    f->size = f->available = left;
    f->bare = 1;
  }
  f->image = p;
  VP8StatusCode status = image_header(f, &width, &height);
  if (status) return status;
  if (extended && (width != f->width || height != f->height))
    return VP8_STATUS_BITSTREAM_ERROR;
  f->width = width;
  f->height = height;
  f->has_alpha |= canvas_alpha || f->alpha;
  return VP8_STATUS_OK;
}

/* The VP8X header alone answers everything except the format. */
static VP8StatusCode inspect(const uint8_t *data, size_t size, qwc_file *f, int *format) {
  const VP8StatusCode status = qwc_parse(data, size, 0, f);
  *format = f->image ? 1 + f->lossless : 0;
  return status == VP8_STATUS_NOT_ENOUGH_DATA && f->width ? VP8_STATUS_OK : status;
}

VP8StatusCode WebPGetFeaturesInternal(const uint8_t *data, size_t size,
                                      WebPBitstreamFeatures *features, int version) {
  if (WEBP_ABI_IS_INCOMPATIBLE(version, WEBP_DECODER_ABI_VERSION) || !features)
    return VP8_STATUS_INVALID_PARAM;
  memset(features, 0, sizeof(*features));
  qwc_file f;
  int format;
  const VP8StatusCode status = inspect(data, size, &f, &format);
  if (status && status != VP8_STATUS_NOT_ENOUGH_DATA) return status;
  features->width = f.width;
  features->height = f.height;
  features->has_alpha = f.has_alpha;
  features->has_animation = f.animated;
  features->format = format;
  return status;
}

int WebPGetInfo(const uint8_t *data, size_t size, int *width, int *height) {
  qwc_file f;
  int format;
  if (inspect(data, size, &f, &format)) return 0;
  if (width) *width = f.width;
  if (height) *height = f.height;
  return 1;
}
