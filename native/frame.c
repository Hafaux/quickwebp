/* RFC 9649, sections 2 and 3. Image decoders get bounded views of their
 * own payloads, never the chunk padding, metadata or trailing input. */
#include "native/frame.h"

#include <string.h>

static unsigned read24(const uint8_t *p) {
  return p[0] | p[1] << 8 | p[2] << 16;
}

static uint32_t read32(const uint8_t *p) {
  return read24(p) | (uint32_t)p[3] << 24;
}

static wll_status identify(qw_frame *f) {
  const uint8_t *p = f->image;
  if (f->lossless) {
    if (f->size < 5 || p[0] != 0x2f || f->alpha) return WLL_ERR_INVALID_DATA;
    const uint32_t header = read32(p + 1);
    if (header >> 29) return WLL_ERR_INVALID_DATA;
    f->width = 1 + (header & 16383);
    f->height = 1 + ((header >> 14) & 16383);
  } else {
    if (f->size < 10 || (p[0] & 25) != 16 || memcmp(p + 3, "\x9d\x01\x2a", 3))
      return WLL_ERR_INVALID_DATA;
    f->width = (p[6] | p[7] << 8) & 16383;
    f->height = (p[8] | p[9] << 8) & 16383;
    if (!f->width || !f->height || (read24(p) >> 5) > f->size - 10)
      return WLL_ERR_INVALID_DATA;
  }
  return WLL_OK;
}

wll_status qw_parse(const uint8_t *data, size_t size, qw_frame *f) {
  if (!data || !f) return WLL_ERR_INVALID_ARG;
  *f = (qw_frame){0};
  if (size < 5) return WLL_ERR_INVALID_DATA;
  if (size > PTRDIFF_MAX) return WLL_ERR_LIMIT;
  /* Retain the C API's support for bare elementary streams and chunks. */
  if (data[0] == 0x2f || (size >= 10 && !memcmp(data + 3, "\x9d\x01\x2a", 3))) {
    f->image = data;
    f->size = size;
    f->lossless = data[0] == 0x2f;
    return identify(f);
  }

  const int riff = !memcmp(data, "RIFF", 4);
  if (riff) {
    if (size < 12 || memcmp(data + 8, "WEBP", 4)) return WLL_ERR_INVALID_DATA;
    const uint32_t declared = read32(data + 4);
    if (declared < 4 || declared > size - 8 || (declared & 1))
      return WLL_ERR_INVALID_DATA;
    data += 12;
    size = declared - 4;
  } else if (memcmp(data, "VP8L", 4) && memcmp(data, "VP8 ", 4) &&
             memcmp(data, "ALPH", 4) && memcmp(data, "VP8X", 4)) {
    return WLL_ERR_INVALID_DATA;
  }

  int canvas_w = 0, canvas_h = 0;
  while (size) {
    if (size < 8) return WLL_ERR_INVALID_DATA;
    const uint8_t *payload = data + 8;
    const size_t n = read32(data + 4);
    size_t step = 8 + n + (n & 1);
    if (step > size) {
      if (riff || size - 8 != n) return WLL_ERR_INVALID_DATA;
      step = size; /* An isolated odd-sized chunk may omit RIFF padding. */
    }
    if (!memcmp(data, "VP8X", 4)) {
      if (n < 10 || canvas_w || f->image || f->alpha) return WLL_ERR_INVALID_DATA;
      if (payload[0] & 2) return WLL_ERR_UNSUPPORTED;
      canvas_w = 1 + read24(payload + 4);
      canvas_h = 1 + read24(payload + 7);
    } else if (!memcmp(data, "ANIM", 4) || !memcmp(data, "ANMF", 4)) {
      return WLL_ERR_UNSUPPORTED;
    } else if (!memcmp(data, "ALPH", 4)) {
      if (!n || f->image || f->alpha) return WLL_ERR_INVALID_DATA;
      f->alpha = payload;
      f->alpha_size = n;
    } else if (!memcmp(data, "VP8L", 4) || !memcmp(data, "VP8 ", 4)) {
      if (f->image) return WLL_ERR_INVALID_DATA;
      f->image = payload;
      f->size = n;
      f->lossless = data[3] == 'L';
    }
    size -= step;
    data += step;
  }
  if (!f->image) return WLL_ERR_INVALID_DATA;
  wll_status status = identify(f);
  if (status == WLL_OK && canvas_w &&
      (canvas_w != f->width || canvas_h != f->height))
    return WLL_ERR_INVALID_DATA;
  return status;
}

wll_status wll_get_info(const uint8_t *data, size_t size, int *width, int *height) {
  qw_frame f;
  wll_status status = qw_parse(data, size, &f);
  if (!status) {
    if (width) *width = f.width;
    if (height) *height = f.height;
  }
  return status;
}
