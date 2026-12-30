/* SPDX-License-Identifier: Apache-2.0 */
#include "core/assembly.h"
#include "core/compose.h"
#include "core/frame.h"
#include "core/patch.h"

static const qw_anim_limits defaults = QW_ANIM_LIMITS_INIT;
static int valid_limits(const qw_anim_limits *l) {
  return l->pixels && l->input_bytes && l->workspace_bytes && l->frames && l->total_pixels;
}
struct qw_animation {
  QwIndex index;
#ifndef QUICKWEBP_NO_DECODE
  qw_decoder *decoder;
  uint8_t *canvas, *scratch;
  size_t next, scratch_bytes;
  uint64_t time;
#endif
};

void qw_animation_free(qw_animation *a) {
  if (!a) return;
  qw_index_clear(&a->index);
#ifndef QUICKWEBP_NO_DECODE
  qw_decoder_free(a->decoder);
  free(a->canvas);
  free(a->scratch);
#endif
  free(a);
}
qw_status qw_animation_open(const uint8_t *data, size_t size, const qw_anim_limits *l,
                            qw_animation **out) {
  if (!out) return QW_ERR_INVALID_ARG;
  *out = NULL;
  if (!l) l = &defaults;
  if (!data || !valid_limits(l)) return QW_ERR_INVALID_ARG;
  if (!size) return QW_ERR_INVALID_DATA;
  if (size > l->input_bytes) return QW_ERR_LIMIT;
  qw_animation *a = calloc(1, sizeof(*a));
  if (!a) return QW_ERR_OUT_OF_MEMORY;
  qw_status s = qw_read_index(&a->index, data, size, l->frames, 0, 1);
  if (!s) {
    const qw_anim_info *i = &a->index.info;
    size_t pixels = (size_t)i->width * i->height;
    if (pixels > l->pixels || pixels > l->total_pixels / i->frame_count) s = QW_ERR_LIMIT;
#ifndef QUICKWEBP_NO_DECODE
    /* Keep the same decoder workspace budget even if a replacement can
     * bypass the temporary frame entirely. */
    size_t reserve = 0;
    for (size_t j = 0; j < i->frame_count; j++) {
      const qw_anim_frame *f = a->index.frames + j;
      size_t bytes = 4u * f->width * f->height;
      if (reserve < bytes) reserve = bytes;
      if (a->scratch_bytes < bytes && qw_needs_blend(f, j)) a->scratch_bytes = bytes;
    }
    if (l->workspace_bytes <= reserve) s = QW_ERR_LIMIT;
    if (!s) {
      a->decoder = qw_decoder_new();
      if (!a->decoder)
        s = QW_ERR_OUT_OF_MEMORY;
      else
        s = qw_decoder_set_limits(a->decoder, l->pixels, l->input_bytes,
                                  l->workspace_bytes - reserve);
    }
#endif
  }
  if (s)
    qw_animation_free(a);
  else
    *out = a;
  return s;
}
const qw_anim_info *qw_animation_info(const qw_animation *a) {
  return a ? &a->index.info : NULL;
}
const qw_anim_frame *qw_animation_frame(const qw_animation *a, size_t n) {
  return a && n < a->index.info.frame_count ? a->index.frames + n : NULL;
}
const uint8_t *qw_animation_chunk(const qw_animation *a, const char *tag, size_t *size) {
  if (size) *size = 0;
  if (a && tag)
    for (size_t i = 0; i < a->index.count; i++) {
      QwChunk c = a->index.chunks[i];
      if (qw_tag(c.tag, tag)) {
        if (size) *size = c.size;
        return c.tag + 8;
      }
    }
  return NULL;
}
static qw_status assemble(const QwFile *file, size_t limit, uint8_t **out, size_t *size) {
  if (!out || !size) return QW_ERR_INVALID_ARG;
  *out = NULL;
  *size = 0;
  if (!file || !file->info.frame_count) return QW_ERR_INVALID_ARG;
  size_t n = qw_file_size(file);
  if (n > UINT32_MAX || n > limit) return QW_ERR_LIMIT;
  uint8_t *p = malloc(n);
  if (!p) return QW_ERR_OUT_OF_MEMORY;
  qw_write_file(file, p, n);
  *out = p;
  *size = n;
  return QW_OK;
}
qw_status qw_animation_extract(const qw_animation *a, size_t index, uint8_t **out,
                               size_t *size) {
  const qw_anim_frame *f = qw_animation_frame(a, index);
  if (!f) return assemble(NULL, 0, out, size);
  QwFile file = qw_single(a->index.frames + index);
  return assemble(&file, UINT32_MAX, out, size);
}

#ifndef QUICKWEBP_NO_DECODE
qw_status qw_animation_set_threads(qw_animation *a, int threads) {
  return qw_decoder_set_threads(a ? a->decoder : NULL, threads);
}
void qw_animation_reset(qw_animation *a) {
  if (a) {
    a->next = 0;
    a->time = 0;
  }
}
qw_status qw_animation_next(qw_animation *a, const uint8_t **rgba, uint64_t *end_ms) {
  if (!a || !rgba) return QW_ERR_INVALID_ARG;
  *rgba = NULL;
  const qw_anim_frame *f = qw_animation_frame(a, a->next);
  if (!f) return QW_ERR_INVALID_ARG;
  const qw_anim_info *i = &a->index.info;
  if (!a->canvas) {
    qw_status check = qw_decoder_check(a->decoder, f->fragment, f->size, NULL, NULL);
    if (check) return check;
    if (a->scratch_bytes && !a->scratch) {
      a->scratch = malloc(a->scratch_bytes);
      if (!a->scratch) return QW_ERR_OUT_OF_MEMORY;
    }
    a->canvas = malloc((size_t)i->width * i->height * 4);
    if (!a->canvas) return QW_ERR_OUT_OF_MEMORY;
  }
  int pitch;
  uint8_t *dst = qw_frame_target(a->canvas, a->scratch, i, f, a->next, &pitch);
  qw_status s =
      qw_decoder_decode(a->decoder, f->fragment, f->size, dst, f->width, f->height, pitch);
  if (s) return s;
  if (dst == a->scratch) qw_blend(a->canvas, i->width, f, dst, 0);
  a->next++;
  a->time += f->duration_ms;
  *rgba = a->canvas;
  if (end_ms) *end_ms = a->time;
  return QW_OK;
}
#endif

struct qw_anim_encoder {
  QwFile file;
  qw_anim_limits limits;
  qw_encoder *codec;
  uint8_t *previous;
  size_t interval, capacity, chunk_capacity, bytes;
  QwPatchHint hint;
  int reference, lossless;
};
qw_status qw_anim_encoder_new(int w, int h, int loops, uint32_t bg, const qw_anim_limits *l,
                              qw_anim_encoder **out) {
  if (!out) return QW_ERR_INVALID_ARG;
  *out = NULL;
  if (!l) l = &defaults;
  if (!valid_limits(l) || w <= 0 || h <= 0 || (unsigned)loops > 65535)
    return QW_ERR_INVALID_ARG;
  if (w > 16777216 || h > 16777216 || (size_t)w * h > UINT32_MAX) return QW_ERR_DIMENSIONS;
  if ((size_t)w * h > l->pixels || (size_t)w * h > l->total_pixels || l->input_bytes < 44)
    return QW_ERR_LIMIT;
  qw_anim_encoder *e = calloc(1, sizeof(*e));
  if (!e) return QW_ERR_OUT_OF_MEMORY;
  e->codec = qw_encoder_new();
  if (!e->codec) {
    free(e);
    return QW_ERR_OUT_OF_MEMORY;
  }
  e->file.info = (qw_anim_info){
      .width = w, .height = h, .loop_count = loops, .bgcolor = bg, .animated = 1};
  e->limits = *l;
  e->interval = 64;
  e->bytes = 44;
  if (e->limits.input_bytes > UINT32_MAX) e->limits.input_bytes = UINT32_MAX;
  *out = e;
  return QW_OK;
}
void qw_anim_encoder_free(qw_anim_encoder *e) {
  if (!e) return;
  for (size_t j = 0; j < e->file.count; j++) free((void *)e->file.metadata[j].data);
  for (size_t j = 0; j < e->file.info.frame_count; j++)
    free((void *)e->file.frames[j].fragment);
  free(e->file.frames);
  free(e->file.metadata);
  free(e->previous);
  qw_encoder_free(e->codec);
  free(e);
}
qw_status qw_anim_encoder_set_threads(qw_anim_encoder *e, int n) {
  return qw_encoder_set_threads(e ? e->codec : NULL, n);
}
qw_status qw_anim_encoder_set_key_interval(qw_anim_encoder *e, size_t interval) {
  if (!e) return QW_ERR_INVALID_ARG;
  e->interval = interval;
  return QW_OK;
}
qw_status qw_anim_encoder_set_chunk(qw_anim_encoder *e, const char *tag, const uint8_t *data,
                                    size_t size) {
  if (!e || !tag || !data || qw_structural(tag)) return QW_ERR_INVALID_ARG;
  QwFile *file = &e->file;
  size_t i = 0;
  while (i < file->count && !qw_tag(file->metadata[i].tag, tag)) i++;
  size_t base = e->bytes - (i < file->count ? 8 + qw_padded(file->metadata[i].size) : 0);
  if (size > UINT32_MAX || 8 + qw_padded(size) > e->limits.input_bytes - base || i >= 65536)
    return QW_ERR_LIMIT;
  if (i == e->chunk_capacity) {
    void *p = qw_grow(file->metadata, &e->chunk_capacity, sizeof(QwMetadata));
    if (!p) return QW_ERR_OUT_OF_MEMORY;
    file->metadata = p;
  }
  uint8_t *copy = malloc(size ? size : 1);
  if (!copy) return QW_ERR_OUT_OF_MEMORY;
  memcpy(copy, data, size);
  if (i < file->count)
    free((void *)file->metadata[i].data);
  else
    file->count++;
  QwMetadata *m = file->metadata + i;
  memcpy(m->tag, tag, 4);
  m->data = copy;
  m->size = size;
  e->bytes = base + 8 + qw_padded(size);
  return QW_OK;
}
static int full(const qw_anim_encoder *e) {
  const qw_anim_info *a = &e->file.info;
  return a->frame_count >= e->limits.frames ||
         a->frame_count >= e->limits.total_pixels / ((size_t)a->width * a->height);
}
qw_status qw_anim_encoder_push(qw_anim_encoder *e, const uint8_t *data, size_t size, int x,
                               int y, int duration, int dispose, int replace) {
  if (!e || !data || x < 0 || y < 0 || ((x | y) & 1) || (unsigned)duration > 0xffffff ||
      (unsigned)dispose > 1 || (unsigned)replace > 1)
    return QW_ERR_INVALID_ARG;
  if (full(e) || size > e->limits.input_bytes) return QW_ERR_LIMIT;
  qw_frame image;
  qw_status s = qw_parse(data, size, &image);
  if (s) return s;
  qw_anim_info *a = &e->file.info;
  if (x > a->width - image.width || y > a->height - image.height) return QW_ERR_DIMENSIONS;
  size_t n = 8 + qw_padded(image.size) + (image.alpha ? 8 + qw_padded(image.alpha_size) : 0);
  if (n + 24 > e->limits.input_bytes - e->bytes) return QW_ERR_LIMIT;
  if (a->frame_count == e->capacity) {
    void *p = qw_grow(e->file.frames, &e->capacity, sizeof(qw_anim_frame));
    if (!p) return QW_ERR_OUT_OF_MEMORY;
    e->file.frames = p;
  }
  uint8_t *fragment = malloc(n);
  if (!fragment) return QW_ERR_OUT_OF_MEMORY;
  uint8_t *p = fragment;
  if (image.alpha) {
    p = qw_chunk_header(p, "ALPH", image.alpha_size);
    memcpy(p, image.alpha, image.alpha_size);
    p += qw_padded(image.alpha_size);
  }
  p = qw_chunk_header(p, image.lossless ? "VP8L" : "VP8 ", image.size);
  memcpy(p, image.image, image.size);
  e->file.frames[a->frame_count++] =
      (qw_anim_frame){x,
                      y,
                      image.width,
                      image.height,
                      duration,
                      dispose,
                      replace,
                      image.lossless,
                      image.alpha != NULL || (image.lossless && (image.image[4] & 16)),
                      fragment,
                      n};
  a->duration_ms += duration;
  e->bytes += 24 + n;
  e->reference = 0;
  return QW_OK;
}

/* A transparent patch is exact only if every changed pixel is opaque. */
static uint8_t *encode_patch(qw_anim_encoder *e, const uint8_t *src, size_t pitch,
                             const qw_encode_options *options, const qw_anim_frame *r,
                             int *unchanged, size_t *bytes) {
  const int w = e->file.info.width, area = r->width * r->height;
  const uint8_t *prev = e->previous + 4 * (r->y * w + r->x);
  uint8_t *patch = malloc(4u * area);
  if (!patch) return NULL;
  uint8_t *data = NULL;
  *unchanged = qw_blend_patch(src, (ptrdiff_t)pitch, prev, 4u * w, r->width, r->height, patch,
                              area / 2 + 1);
  if (*unchanged) {
    qw_status s = qw_encoder_encode(e->codec, patch, r->width, r->height, 4u * r->width,
                                    options, &data, bytes);
    if (s) data = NULL;
  }
  free(patch);
  return data;
}

qw_status qw_anim_encoder_add(qw_anim_encoder *e, const uint8_t *rgba, size_t stride,
                              int duration, const qw_encode_options *options) {
  if (!e || !rgba || (unsigned)duration > 0xffffff) return QW_ERR_INVALID_ARG;
  const qw_anim_info *a = &e->file.info;
  int w = a->width, h = a->height;
  if (w > QW_MAX_DIMENSION || h > QW_MAX_DIMENSION) return QW_ERR_DIMENSIONS;
  if (stride < 4u * w || stride > PTRDIFF_MAX / (size_t)h) return QW_ERR_INVALID_ARG;
  if (full(e)) return QW_ERR_LIMIT;
  if (!e->previous) e->previous = malloc(4u * w * h);
  if (!e->previous) return QW_ERR_OUT_OF_MEMORY;
  int lossless = options && options->lossless;
  int key = !e->reference || (lossless && !e->lossless) ||
            (e->interval && a->frame_count % e->interval == 0);
  qw_anim_frame r = qw_difference(rgba, (ptrdiff_t)stride, key ? NULL : e->previous, w, h);
  const uint8_t transparent[4] = {0};
  const uint8_t *src = rgba + r.y * stride + 4 * r.x;
  size_t pitch = stride;
  if (!r.width) {
    r.width = r.height = 1;
    src = transparent;
    pitch = 4;
  }
  const int area = r.width * r.height;
  const int try_patch = !key && lossless && area >= 256;
  const int effort = lossless ? options->effort : 0;
  const int first = try_patch && qw_try_patch_first(&e->hint, &r, effort);
  QwPatchHint next = {0};
  uint8_t *data = NULL, *patch = NULL;
  size_t n = 0, bytes = 0;
  int unchanged = 0;
  if (first) patch = encode_patch(e, src, pitch, options, &r, &unchanged, &bytes);

  /* An ANMF costs 12 more bytes than a VP8L still. */
  if (patch && bytes + 12 <= e->limits.input_bytes - e->bytes &&
      qw_reuse_patch(&e->hint, &r, unchanged, bytes, &next)) {
    data = patch;
    n = bytes;
    r.replace = 0;
  } else {
    qw_status s =
        qw_encoder_encode(e->codec, src, r.width, r.height, pitch, options, &data, &n);
    if (s) {
      qw_free(patch);
      return s;
    }
    if (try_patch && n > 128 && !first)
      patch = encode_patch(e, src, pitch, options, &r, &unchanged, &bytes);
    if (patch && bytes < n) {
      if (effort < 2) next = qw_measure_patch(&r, effort, unchanged, bytes, n);
      qw_free(data);
      data = patch;
      n = bytes;
      r.replace = 0;
    } else {
      qw_free(patch);
    }
  }
  qw_status s = qw_anim_encoder_push(e, data, n, r.x, r.y, duration, 0, r.replace);
  qw_free(data);
  if (!s) {
    qw_update_reference(e->previous, w, rgba, (ptrdiff_t)stride, &r);
    e->hint = next;
    e->reference = 1;
    e->lossless = lossless;
  }
  return s;
}
qw_status qw_anim_encoder_assemble(const qw_anim_encoder *e, uint8_t **out, size_t *size) {
  return assemble(e ? &e->file : NULL, e ? e->limits.input_bytes : 0, out, size);
}
