/* SPDX-License-Identifier: Apache-2.0 */
/* Shared RIFF index. All views are bounded by their immediate parent chunk.
 * The compatibility libraries use this privately to avoid private codec imports. */
#ifndef QUICKWEBP_ANIMATION_H
#define QUICKWEBP_ANIMATION_H
#include "webp/quickwebp.h"
#include <stdlib.h>
#include <string.h>

typedef struct {
  const uint8_t *tag;
  size_t size;
} QwChunk;
typedef struct {
  qw_anim_info info;
  qw_anim_frame *frames;
  QwChunk *chunks;
  size_t count, capacity, chunk_capacity;
  int flags, state, partial, extended;
} QwIndex;

static inline unsigned qw_u24(const uint8_t *p) {
  return p[0] | p[1] << 8 | p[2] << 16;
}
static inline uint32_t qw_u32(const uint8_t *p) {
  return qw_u24(p) | (uint32_t)p[3] << 24;
}
static inline void qw_put24(uint8_t *p, unsigned v) {
  p[0] = v;
  p[1] = v >> 8;
  p[2] = v >> 16;
}
static inline void qw_put32(uint8_t *p, uint32_t v) {
  qw_put24(p, v);
  p[3] = v >> 24;
}
static inline int qw_tag(const void *p, const char *s) {
  return !memcmp(p, s, 4);
}
static inline int qw_meta_flag(const void *tag) {
  return qw_tag(tag, "ICCP") ? 32 : qw_tag(tag, "EXIF") ? 8 : qw_tag(tag, "XMP ") ? 4 : 0;
}
static inline size_t qw_padded(size_t n) {
  return n + (n & 1);
}
static inline int qw_image_tag(const void *tag) {
  return qw_tag(tag, "VP8L") || qw_tag(tag, "VP8 ");
}
static inline int qw_structural(const void *tag) {
  return qw_image_tag(tag) || qw_tag(tag, "ALPH") || qw_tag(tag, "VP8X") ||
         qw_tag(tag, "ANMF") || qw_tag(tag, "ANIM");
}
static inline void qw_index_clear(QwIndex *idx) {
  free(idx->frames);
  free(idx->chunks);
}
static inline void *qw_grow(void *p, size_t *cap, size_t element) {
  size_t next = *cap ? *cap * 2 : 8;
  if (next < *cap || next > PTRDIFF_MAX / element) return NULL;
  void *q = realloc(p, next * element);
  if (q) *cap = next;
  return q;
}
static inline qw_status qw_index_frame(QwIndex *idx, qw_anim_frame f, size_t limit) {
  size_t n = idx->info.frame_count;
  if (n >= limit || n >= INT32_MAX) return QW_ERR_LIMIT;
  if (n == idx->capacity) {
    void *p = qw_grow(idx->frames, &idx->capacity, sizeof(f));
    if (!p) return QW_ERR_OUT_OF_MEMORY;
    idx->frames = p;
  }
  idx->frames[n] = f;
  idx->info.frame_count++;
  idx->info.duration_ms += f.duration_ms;
  return QW_OK;
}

/* Return 0 for an incomplete header, -1 for an impossible one. */
static inline int qw_image_header(qw_anim_frame *f, const uint8_t *p, size_t n,
                                  int lossless) {
  f->lossless = lossless;
  if (lossless) {
    if (n < 5) return 0;
    if (p[0] != 47 || (p[4] & 224)) return -1;
    unsigned bits = qw_u32(p + 1);
    f->width = 1 + (bits & 16383);
    f->height = 1 + ((bits >> 14) & 16383);
    f->has_alpha = (bits >> 28) & 1;
  } else {
    if (n < 10) return 0;
    if ((p[0] & 25) != 16 || memcmp(p + 3, "\x9d\x01\x2a", 3)) return -1;
    f->width = (p[6] | p[7] << 8) & 16383;
    f->height = (p[8] | p[9] << 8) & 16383;
    if (!f->width || !f->height) return -1;
  }
  return 1;
}

static inline qw_status qw_read_anmf(QwIndex *idx, const uint8_t *p, size_t n, size_t limit,
                                     int strict) {
  if (n < 24) return QW_ERR_INVALID_DATA;
  qw_anim_frame f = {.x = 2 * qw_u24(p),
                     .y = 2 * qw_u24(p + 3),
                     .duration_ms = qw_u24(p + 12),
                     .dispose = p[15] & 1,
                     .replace = (p[15] >> 1) & 1};
  int w = 1 + qw_u24(p + 6), h = 1 + qw_u24(p + 9);
  if (w > idx->info.width - f.x || h > idx->info.height - f.y) return QW_ERR_INVALID_DATA;
  p += 16;
  n -= 16;
  while (n) {
    if (n < 8) return QW_ERR_INVALID_DATA;
    size_t bytes = qw_u32(p + 4), step = 8 + qw_padded(bytes);
    if (step > n) return QW_ERR_INVALID_DATA;
    if (qw_tag(p, "ALPH")) {
      if (!bytes || f.fragment) return QW_ERR_INVALID_DATA;
      f.fragment = p;
      f.has_alpha = 1;
    } else if (qw_image_tag(p)) {
      if (f.width || (f.has_alpha && p[3] == 'L')) return QW_ERR_INVALID_DATA;
      if (!f.fragment) f.fragment = p;
      f.size = (size_t)(p - f.fragment) + step;
      if (qw_image_header(&f, p + 8, bytes, p[3] == 'L') != 1 || f.width != w ||
          f.height != h)
        return QW_ERR_INVALID_DATA;
    } else if (qw_structural(p) || !f.width)
      return QW_ERR_INVALID_DATA;
    p += step;
    n -= step;
  }
  if (!f.width || (strict && qw_get_info(f.fragment, f.size, NULL, NULL)))
    return QW_ERR_INVALID_DATA;
  return qw_index_frame(idx, f, limit);
}

static inline qw_status qw_read_index(QwIndex *idx, const uint8_t *data, size_t size,
                                      size_t limit, int partial, int strict) {
  qw_anim_info *a = &idx->info;
  a->bgcolor = UINT32_MAX;
  a->loop_count = 1;
  a->width = a->height = -1;
  if (!data || !size || size > PTRDIFF_MAX) return QW_ERR_INVALID_ARG;
  if (size < 20) return partial ? QW_OK : QW_ERR_INVALID_DATA;
  if (!qw_tag(data, "RIFF")) {
    if (strict) return QW_ERR_INVALID_DATA;
    qw_anim_frame f = {.fragment = data, .size = size};
    if (qw_image_header(&f, data, size, data[0] == 47) != 1) return QW_ERR_INVALID_DATA;
    a->width = f.width;
    a->height = f.height;
    idx->flags = f.has_alpha ? 16 : 0;
    idx->state = 2;
    return qw_index_frame(idx, f, limit);
  }
  size_t end = 8 + (size_t)qw_u32(data + 4);
  if (!qw_tag(data + 8, "WEBP") || end < 20 || end > UINT32_MAX || (strict && (end & 1)) ||
      (!partial && end > size))
    return QW_ERR_INVALID_DATA;
  if (size > end) size = end;
  qw_anim_frame still = {0};
  int anim = 0;
  size_t pos = 12;
  while (pos < size) {
    if (end - pos < 8) return QW_ERR_INVALID_DATA;
    if (size - pos < 8) break;
    const uint8_t *tag = data + pos, *p = tag + 8;
    size_t bytes = qw_u32(tag + 4), step = 8 + qw_padded(bytes);
    if (step > end - pos) return QW_ERR_INVALID_DATA;
    int complete = step <= size - pos;
    if (pos == 12 && !qw_tag(tag, "VP8X") && !qw_image_tag(tag)) return QW_ERR_INVALID_DATA;
    if (qw_tag(tag, "VP8X")) {
      if (pos != 12 || bytes < 10 || (strict && bytes != 10)) return QW_ERR_INVALID_DATA;
      if (!complete) break;
      idx->extended = 1;
      idx->flags = p[0];
      a->animated = !!(p[0] & 2);
      a->width = 1 + qw_u24(p + 4);
      a->height = 1 + qw_u24(p + 7);
      if ((uint64_t)a->width * a->height > UINT32_MAX) return QW_ERR_INVALID_DATA;
      idx->state = 1;
    } else if (qw_tag(tag, "ANIM")) {
      if (!a->animated || anim || bytes < 6 || (strict && bytes != 6))
        return QW_ERR_INVALID_DATA;
      if (!complete) break;
      a->bgcolor = qw_u32(p);
      a->loop_count = p[4] | p[5] << 8;
      anim = 1;
    } else if (qw_tag(tag, "ANMF")) {
      if (!anim) return QW_ERR_INVALID_DATA;
      if (!complete) break;
      qw_status s = qw_read_anmf(idx, p, bytes, limit, strict);
      if (s) return s;
    } else if (qw_tag(tag, "ALPH")) {
      if (a->animated || still.fragment || !bytes) return QW_ERR_INVALID_DATA;
      still.fragment = tag;
      still.has_alpha = 1;
      still.size = complete ? step : size - pos;
    } else if (qw_image_tag(tag)) {
      if (a->animated || still.width || (still.has_alpha && tag[3] == 'L'))
        return QW_ERR_INVALID_DATA;
      if (!still.fragment) still.fragment = tag;
      still.size = (size_t)(tag - still.fragment) + (complete ? step : size - pos);
      int header =
          qw_image_header(&still, p, complete ? bytes : size - pos - 8, tag[3] == 'L');
      if (header < 0 || (!header && complete)) return QW_ERR_INVALID_DATA;
      if (!header && still.has_alpha) still.size = (size_t)(tag - still.fragment);
      if (header) {
        if (idx->extended && (a->width != still.width || a->height != still.height))
          return QW_ERR_INVALID_DATA;
        a->width = still.width;
        a->height = still.height;
        if (!idx->extended) idx->flags = still.has_alpha ? 16 : 0;
        idx->state = 1;
      }
      idx->partial = !complete;
      qw_status s = qw_index_frame(idx, still, limit);
      if (s) return s;
    } else if (complete) {
      if (idx->count >= 65536) return QW_ERR_LIMIT;
      if (idx->count == idx->chunk_capacity) {
        void *q = qw_grow(idx->chunks, &idx->chunk_capacity, sizeof(QwChunk));
        if (!q) return QW_ERR_OUT_OF_MEMORY;
        idx->chunks = q;
      }
      idx->chunks[idx->count++] = (QwChunk){tag, bytes};
    }
    if (!complete) break;
    pos += step;
  }
  if (size < end) {
    if (still.has_alpha && !a->frame_count) {
      idx->partial = 1;
      return qw_index_frame(idx, still, limit);
    }
    return QW_OK;
  }
  if (pos != size || !a->frame_count ||
      (strict && !a->animated && qw_get_info(data, size, NULL, NULL)))
    return QW_ERR_INVALID_DATA;
  idx->state = 2;
  return QW_OK;
}

/* Find the minimal replacement rectangle. Expand its origin to the WebP grid. */
static inline qw_anim_frame qw_difference(const uint8_t *source, size_t stride,
                                          const uint8_t *prev, int w, int h) {
  qw_anim_frame f = {.width = w, .height = h, .replace = 1};
  if (!prev) return f;
  int left = w, top = h, right = 0, bottom = 0;
  for (int y = 0; y < h; y++, prev += 4 * w) {
    const uint8_t *rgba = source + y * stride;
    if (!memcmp(rgba, prev, 4u * w)) continue;
    int x = 0, last = w;
    while (x < left && !memcmp(rgba + 4 * x, prev + 4 * x, 4)) x++;
    while (last > right && !memcmp(rgba + 4 * (last - 1), prev + 4 * (last - 1), 4)) last--;
    if (y < top) top = y;
    bottom = y + 1;
    left = x;
    right = last;
  }
  f.x = left & ~1;
  f.y = top & ~1;
  f.width = right - f.x;
  f.height = bottom - f.y;
  if (!bottom) f = (qw_anim_frame){0};
  return f;
}

/* Both RGBA and little-endian ARGB store alpha in byte 3. Source-over can
 * preserve unchanged pixels exactly if all the changed pixels are opaque. */
static inline int qw_blend_patch(const uint8_t *src, size_t stride, const uint8_t *prev,
                                 size_t prev_stride, int w, int h, uint8_t *dst) {
  int unchanged = 0;
  for (int y = 0; y < h; ++y) {
    const uint8_t *row = src + y * stride, *old = prev + y * prev_stride;
    for (int x = 0; x < w; ++x, dst += 4) {
      const uint8_t *pixel = row + 4 * x;
      if (!memcmp(pixel, old + 4 * x, 4)) {
        memset(dst, 0, 4);
        ++unchanged;
      } else if (pixel[3] == 255) {
        memcpy(dst, pixel, 4);
      } else {
        return 0;
      }
    }
  }
  return unchanged;
}
#endif
