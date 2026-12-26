/* RFC 9649, sections 2 and 3. Image decoders get bounded views of their
 * own payloads, never the chunk padding, metadata or trailing input. */
#include "core/frame.h"

#include <string.h>

static unsigned read_le24(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16; }

static uint32_t read_le32(const uint8_t *p) { return read_le24(p) | (uint32_t)p[3] << 24; }

static qw_status read_frame_header(qw_frame *f) {
  const uint8_t *p = f->image;
  if (f->lossless) {
    if (f->size < 5 || p[0] != 0x2f || f->alpha) return QW_ERR_INVALID_DATA;
    const uint32_t header = read_le32(p + 1);
    if (header >> 29) return QW_ERR_INVALID_DATA;
    f->width = 1 + (header & 16383);
    f->height = 1 + ((header >> 14) & 16383);
  } else {
    /* VP8 frame tag: key frame, supported profile (0-3), visible frame. */
    if (f->size < 10 || (p[0] & 0x19) != 0x10 || memcmp(p + 3, "\x9d\x01\x2a", 3))
      return QW_ERR_INVALID_DATA;
    f->width = (p[6] | p[7] << 8) & 16383;
    f->height = (p[8] | p[9] << 8) & 16383;
    if (!f->width || !f->height || (read_le24(p) >> 5) > f->size - 10)
      return QW_ERR_INVALID_DATA;
  }
  return QW_OK;
}

qw_status qw_parse(const uint8_t *data, size_t size, qw_frame *f) {
  if (!data || !f) return QW_ERR_INVALID_ARG;
  *f = (qw_frame){0};
  if (size < 5) return QW_ERR_INVALID_DATA;
  if (size > PTRDIFF_MAX) return QW_ERR_LIMIT;
  /* Retain the C API's support for bare elementary streams and chunks. */
  if (data[0] == 0x2f || (size >= 10 && !memcmp(data + 3, "\x9d\x01\x2a", 3))) {
    f->image = data;
    f->size = size;
    f->lossless = data[0] == 0x2f;
    return read_frame_header(f);
  }

  const int riff = !memcmp(data, "RIFF", 4);
  if (riff) {
    if (size < 12 || memcmp(data + 8, "WEBP", 4)) return QW_ERR_INVALID_DATA;
    const uint32_t declared = read_le32(data + 4);
    if (declared < 4 || declared > size - 8 || (declared & 1)) return QW_ERR_INVALID_DATA;
    data += 12;
    size = declared - 4;
  } else if (memcmp(data, "VP8L", 4) && memcmp(data, "VP8 ", 4) && memcmp(data, "ALPH", 4) &&
             memcmp(data, "VP8X", 4)) {
    return QW_ERR_INVALID_DATA;
  }

  int canvas_w = 0, canvas_h = 0;
  while (size) {
    if (size < 8) return QW_ERR_INVALID_DATA;
    const uint8_t *payload = data + 8;
    const size_t payload_size = read_le32(data + 4);
    size_t chunk_size = 8 + payload_size + (payload_size & 1);
    if (chunk_size > size) {
      if (riff || size - 8 != payload_size) return QW_ERR_INVALID_DATA;
      chunk_size = size; /* An isolated odd-sized chunk may omit RIFF padding. */
    }
    if (!memcmp(data, "VP8X", 4)) {
      if (payload_size < 10 || canvas_w || f->image || f->alpha) return QW_ERR_INVALID_DATA;
      if (payload[0] & 2) return QW_ERR_UNSUPPORTED;
      canvas_w = 1 + read_le24(payload + 4);
      canvas_h = 1 + read_le24(payload + 7);
    } else if (!memcmp(data, "ANIM", 4) || !memcmp(data, "ANMF", 4)) {
      return QW_ERR_UNSUPPORTED;
    } else if (!memcmp(data, "ALPH", 4)) {
      if (!payload_size || f->image || f->alpha) return QW_ERR_INVALID_DATA;
      f->alpha = payload;
      f->alpha_size = payload_size;
    } else if (!memcmp(data, "VP8L", 4) || !memcmp(data, "VP8 ", 4)) {
      if (f->image) return QW_ERR_INVALID_DATA;
      f->image = payload;
      f->size = payload_size;
      f->lossless = data[3] == 'L';
    }
    size -= chunk_size;
    data += chunk_size;
  }
  if (!f->image) return QW_ERR_INVALID_DATA;
  qw_status status = read_frame_header(f);
  if (status == QW_OK && canvas_w && (canvas_w != f->width || canvas_h != f->height))
    return QW_ERR_INVALID_DATA;
  return status;
}

qw_status qw_get_info(const uint8_t *data, size_t size, int *width, int *height) {
  qw_frame f;
  qw_status status = qw_parse(data, size, &f);
  if (!status) {
    if (width) *width = f.width;
    if (height) *height = f.height;
  }
  return status;
}
