/* SPDX-License-Identifier: Apache-2.0 */
#include "animation/mux.h"

int WebPGetMuxVersion(void) {
  return 0x010600;
}
WebPMux *WebPNewInternal(int abi) {
  if (WEBP_ABI_IS_INCOMPATIBLE(abi, WEBP_MUX_ABI_VERSION)) return NULL;
  return calloc(1, sizeof(WebPMux));
}
static void release(QwMetadata *m) {
  if (m->owned) free((void *)m->data);
  *m = (QwMetadata){0};
}
static void clear_frames(WebPMux *m) {
  for (size_t i = 0; i < m->file.info.frame_count; i++)
    if (m->owned[i]) free((void *)m->file.frames[i].fragment);
  m->file.info.frame_count = 0;
}
void WebPMuxDelete(WebPMux *m) {
  if (!m) return;
  clear_frames(m);
  free(m->file.frames);
  free(m->owned);
  for (size_t i = 0; i < m->file.count; i++) release(m->file.metadata + i);
  free(m->file.metadata);
  release(&m->anim);
  release(&m->vp8x);
  WebPDataClear(&m->original);
  free(m);
}
static WebPChunkId identify(const char *tag) {
  const char *names[] = {"VP8X", "ICCP", "ANIM", "ANMF", NULL,
                         "ALPH", "VP8 ", "EXIF", "XMP "};
  if (qw_tag(tag, "VP8L")) return WEBP_CHUNK_IMAGE;
  for (int i = 0; i < WEBP_CHUNK_UNKNOWN; i++)
    if (names[i] && qw_tag(tag, names[i])) return (WebPChunkId)i;
  return WEBP_CHUNK_UNKNOWN;
}
static int allowed(const char *tag) {
  return tag && !qw_image_tag(tag) && !qw_tag(tag, "ALPH") && !qw_tag(tag, "ANMF");
}
static QwMetadata *find(const WebPMux *m, const char *tag) {
  for (size_t i = 0; i < m->file.count; i++)
    if (qw_tag(m->file.metadata[i].tag, tag)) return m->file.metadata + i;
  return NULL;
}
static WebPMuxError set_chunk(WebPMux *m, const char *tag, const WebPData *data, int copy,
                              int append) {
  if (!m || !allowed(tag) || !data || !data->bytes || data->size > UINT32_MAX - 9)
    return WEBP_MUX_INVALID_ARGUMENT;
  QwMetadata *slot = qw_tag(tag, "ANIM")   ? &m->anim
                     : qw_tag(tag, "VP8X") ? &m->vp8x
                     : append              ? NULL
                                           : find(m, tag);
  if (!slot && m->file.count >= 65536) return WEBP_MUX_MEMORY_ERROR;
  if (!slot && m->file.count == m->chunk_capacity) {
    void *p = qw_grow(m->file.metadata, &m->chunk_capacity, sizeof(QwMetadata));
    if (!p) return WEBP_MUX_MEMORY_ERROR;
    m->file.metadata = p;
  }
  QwMetadata c = {.data = data->bytes, .size = data->size, .owned = !!copy};
  memcpy(c.tag, tag, 4);
  if (copy) {
    uint8_t *p = malloc(data->size ? data->size : 1);
    if (!p) return WEBP_MUX_MEMORY_ERROR;
    memcpy(p, data->bytes, data->size);
    c.data = p;
  }
  if (slot)
    release(slot);
  else
    slot = m->file.metadata + m->file.count++;
  *slot = c;
  return WEBP_MUX_OK;
}
WebPMuxError WebPMuxSetChunk(WebPMux *m, const char tag[4], const WebPData *data, int copy) {
  return set_chunk(m, tag, data, copy, 0);
}
WebPMuxError WebPMuxGetChunk(const WebPMux *m, const char tag[4], WebPData *data) {
  if (!m || !allowed(tag) || !data) return WEBP_MUX_INVALID_ARGUMENT;
  const QwMetadata *c = qw_tag(tag, "ANIM")   ? &m->anim
                        : qw_tag(tag, "VP8X") ? &m->vp8x
                                              : find(m, tag);
  if (!c || !c->data) return WEBP_MUX_NOT_FOUND;
  *data = (WebPData){c->data, c->size};
  return WEBP_MUX_OK;
}
WebPMuxError WebPMuxDeleteChunk(WebPMux *m, const char tag[4]) {
  if (!m || !allowed(tag)) return WEBP_MUX_INVALID_ARGUMENT;
  QwMetadata *c = qw_tag(tag, "ANIM")   ? &m->anim
                  : qw_tag(tag, "VP8X") ? &m->vp8x
                                        : find(m, tag);
  if (!c || !c->data) return WEBP_MUX_NOT_FOUND;
  release(c);
  if (c != &m->anim && c != &m->vp8x) {
    --m->file.count;
    memmove(c, c + 1, (m->file.metadata + m->file.count - c) * sizeof(*c));
  }
  return WEBP_MUX_OK;
}
WebPMuxError WebPMuxSetAnimationParams(WebPMux *m, const WebPMuxAnimParams *p) {
  if (!m || !p || (unsigned)p->loop_count > 65535) return WEBP_MUX_INVALID_ARGUMENT;
  release(&m->anim);
  qw_put32(m->params, p->bgcolor);
  m->params[4] = p->loop_count;
  m->params[5] = p->loop_count >> 8;
  m->anim = (QwMetadata){.data = m->params, .size = 6};
  return WEBP_MUX_OK;
}
WebPMuxError WebPMuxGetAnimationParams(const WebPMux *m, WebPMuxAnimParams *p) {
  if (!m || !p) return WEBP_MUX_INVALID_ARGUMENT;
  const uint8_t *b = m->anim.data;
  if (!b) return WEBP_MUX_NOT_FOUND;
  if (m->anim.size < 6) return WEBP_MUX_BAD_DATA;
  p->bgcolor = qw_u32(b);
  p->loop_count = b[4] + 256 * b[5];
  return WEBP_MUX_OK;
}
static int valid_canvas(int w, int h) {
  return w > 0 && h > 0 && w <= 16777216 && h <= 16777216 && (size_t)w * h <= UINT32_MAX;
}
WebPMuxError WebPMuxSetCanvasSize(WebPMux *m, int w, int h) {
  if (!m || ((w || h) && !valid_canvas(w, h))) return WEBP_MUX_INVALID_ARGUMENT;
  m->width = w;
  m->height = h;
  release(&m->vp8x);
  return WEBP_MUX_OK;
}
static void bounds(const WebPMux *m, int *w, int *h) {
  *w = *h = 0;
  for (size_t i = 0; i < m->file.info.frame_count; i++) {
    const qw_anim_frame *f = m->file.frames + i;
    if (f->x + f->width > *w) *w = f->x + f->width;
    if (f->y + f->height > *h) *h = f->y + f->height;
  }
}
WebPMuxError WebPMuxGetCanvasSize(const WebPMux *m, int *w, int *h) {
  if (!m || !w || !h) return WEBP_MUX_INVALID_ARGUMENT;
  if (m->vp8x.data) {
    if (m->vp8x.size < 10) return WEBP_MUX_BAD_DATA;
    *w = 1 + qw_u24(m->vp8x.data + 4);
    *h = 1 + qw_u24(m->vp8x.data + 7);
  } else if (m->width || m->file.info.animated) {
    *w = m->width;
    *h = m->height;
  } else
    bounds(m, w, h);
  return !*w || valid_canvas(*w, *h) ? WEBP_MUX_OK : WEBP_MUX_BAD_DATA;
}
WebPMuxError WebPMuxGetFeatures(const WebPMux *m, uint32_t *flags) {
  if (!m || !flags) return WEBP_MUX_INVALID_ARGUMENT;
  if (m->vp8x.data) {
    if (m->vp8x.size < 10) return WEBP_MUX_BAD_DATA;
    *flags = qw_u32(m->vp8x.data);
  } else
    *flags = m->file.info.frame_count && m->file.frames->has_alpha ? ALPHA_FLAG : 0;
  return WEBP_MUX_OK;
}
WebPMuxError WebPMuxNumChunks(const WebPMux *m, WebPChunkId id, int *count) {
  if (!m || !count) return WEBP_MUX_INVALID_ARGUMENT;
  int n = 0;
  switch (id) {
    case WEBP_CHUNK_VP8X:
      n = m->vp8x.data != NULL;
      break;
    case WEBP_CHUNK_ANIM:
      n = m->anim.data != NULL;
      break;
    case WEBP_CHUNK_IMAGE:
      n = (int)m->file.info.frame_count;
      break;
    case WEBP_CHUNK_ANMF:
      n = m->file.info.animated ? (int)m->file.info.frame_count : 0;
      break;
    case WEBP_CHUNK_ALPHA:
      for (size_t i = 0; i < m->file.info.frame_count; i++)
        n += !m->file.frames[i].lossless && m->file.frames[i].has_alpha;
      break;
    default:
      for (size_t i = 0; i < m->file.count; i++) n += identify(m->file.metadata[i].tag) == id;
  }
  *count = n;
  return WEBP_MUX_OK;
}

WebPMux *WebPMuxCreateInternal(const WebPData *data, int copy, int abi) {
  if (!data || !data->bytes || data->size < 20 || data->size > PTRDIFF_MAX ||
      !qw_tag(data->bytes, "RIFF") || !qw_tag(data->bytes + 8, "WEBP"))
    return NULL;
  /* The caller may have supplied a larger buffer containing trailing data. */
  WebPData riff = {data->bytes, 8 + (size_t)qw_u32(data->bytes + 4)};
  if (riff.size < 20 || riff.size > data->size || riff.size > UINT32_MAX) return NULL;
  WebPMux *m = WebPNewInternal(abi);
  if (!m) return NULL;
  QwIndex idx = {0};
  if (copy) {
    if (!WebPDataCopy(&riff, &m->original)) goto fail;
    data = &m->original;
  }
  if (qw_read_index(&idx, data->bytes, data->size, INT32_MAX, 0, 0)) goto fail;
  m->owned = calloc(idx.capacity, 1);
  if (!m->owned) goto fail;
  m->file.info = idx.info;
  m->file.frames = idx.frames;
  idx.frames = NULL;
  m->capacity = idx.capacity;
  if (idx.extended) {
    m->width = idx.info.width;
    m->height = idx.info.height;
    m->vp8x = (QwMetadata){.data = data->bytes + 20, .size = qw_u32(data->bytes + 16)};
  }
  if (idx.info.animated) {
    const WebPMuxAnimParams a = {idx.info.bgcolor, idx.info.loop_count};
    if (WebPMuxSetAnimationParams(m, &a) != WEBP_MUX_OK) goto fail;
    /* Keep unknown subchunks following the image in each ANMF on reassembly. */
    for (size_t i = 0; i < idx.info.frame_count; i++) {
      qw_anim_frame *f = m->file.frames + i;
      f->size = qw_u32(f->fragment - 20) - 16;
    }
  }
  for (size_t i = 0; i < idx.count; i++) {
    QwChunk c = idx.chunks[i];
    WebPData chunk = {c.tag + 8, c.size};
    if (set_chunk(m, (const char *)c.tag, &chunk, 0, 1) != WEBP_MUX_OK) goto fail;
  }
  qw_index_clear(&idx);
  return m;
fail:
  qw_index_clear(&idx);
  WebPMuxDelete(m);
  return NULL;
}
static WebPMuxError insert(WebPMux *m, const WebPData *data, qw_anim_frame f, int copy,
                           int animated) {
  if (!m || !data || !data->bytes || data->size < 5 || data->size > UINT32_MAX - 9)
    return WEBP_MUX_INVALID_ARGUMENT;
  if (qw_tag(data->bytes, "RIFF")) {
    QwIndex idx = {0};
    qw_status s = qw_read_index(&idx, data->bytes, data->size, INT32_MAX, 0, 0);
    if (!s) {
      const qw_anim_frame *im = idx.frames;
      f.fragment = im->fragment;
      f.size = im->size;
      f.width = im->width;
      f.height = im->height;
      f.lossless = im->lossless;
      f.has_alpha = im->has_alpha;
    }
    qw_index_clear(&idx);
    if (s)
      return s == QW_ERR_OUT_OF_MEMORY ? WEBP_MUX_MEMORY_ERROR : WEBP_MUX_BAD_DATA;
  } else {
    f.fragment = data->bytes;
    f.size = data->size;
    if (qw_image_header(&f, f.fragment, f.size, f.fragment[0] == 47) != 1)
      return WEBP_MUX_INVALID_ARGUMENT;
  }
  size_t n = animated ? m->file.info.frame_count : 0;
  if (n >= INT32_MAX) return WEBP_MUX_MEMORY_ERROR;
  if (n == m->capacity) {
    size_t cap = m->capacity;
    void *p = qw_grow(m->file.frames, &cap, sizeof(f));
    if (!p) return WEBP_MUX_MEMORY_ERROR;
    m->file.frames = p;
    p = realloc(m->owned, cap);
    if (!p) return WEBP_MUX_MEMORY_ERROR;
    m->owned = p;
    m->capacity = cap;
  }
  if (copy) {
    uint8_t *p = malloc(f.size);
    if (!p) return WEBP_MUX_MEMORY_ERROR;
    memcpy(p, f.fragment, f.size);
    f.fragment = p;
  }
  if (!animated) clear_frames(m);
  m->file.frames[n] = f;
  m->owned[n] = !!copy;
  m->file.info.frame_count = n + 1;
  m->file.info.animated = animated;
  return WEBP_MUX_OK;
}
WebPMuxError WebPMuxSetImage(WebPMux *m, const WebPData *data, int copy) {
  return insert(m, data, (qw_anim_frame){.duration_ms = 1}, copy, 0);
}
WebPMuxError WebPMuxPushFrame(WebPMux *m, const WebPMuxFrameInfo *f, int copy) {
  if (!m || !f || f->id != WEBP_CHUNK_ANMF ||
      (m->file.info.frame_count && !m->file.info.animated) ||
      (unsigned)f->x_offset > 0xffffff || (unsigned)f->y_offset > 0xffffff ||
      (unsigned)f->duration > 0xffffff || (unsigned)f->dispose_method > 1)
    return WEBP_MUX_INVALID_ARGUMENT;
  qw_anim_frame r = {.x = f->x_offset & ~1,
                     .y = f->y_offset & ~1,
                     .duration_ms = f->duration,
                     .dispose = f->dispose_method,
                     .replace = f->blend_method == WEBP_MUX_NO_BLEND};
  return insert(m, &f->bitstream, r, copy, 1);
}
WebPMuxError WebPMuxDeleteFrame(WebPMux *m, uint32_t nth) {
  if (!m) return WEBP_MUX_INVALID_ARGUMENT;
  size_t n = m->file.info.frame_count;
  if (!n || nth > n) return WEBP_MUX_NOT_FOUND;
  size_t i = nth ? nth - 1 : n - 1;
  qw_anim_frame *f = m->file.frames + i;
  if (m->owned[i]) free((void *)f->fragment);
  memmove(f, f + 1, (n - i - 1) * sizeof(*f));
  memmove(m->owned + i, m->owned + i + 1, n - i - 1);
  m->file.info.frame_count--;
  return WEBP_MUX_OK;
}
static WebPMuxError render(const QwFile *file, WebPData *out) {
  size_t n = qw_file_size(file);
  if (n > UINT32_MAX) return WEBP_MUX_BAD_DATA;
  uint8_t *p = WebPMalloc(n);
  if (!p) return WEBP_MUX_MEMORY_ERROR;
  qw_write_file(file, p, n);
  *out = (WebPData){p, n};
  return WEBP_MUX_OK;
}
WebPMuxError WebPMuxGetFrame(const WebPMux *m, uint32_t nth, WebPMuxFrameInfo *out) {
  if (!m || !out) return WEBP_MUX_INVALID_ARGUMENT;
  size_t n = m->file.info.frame_count;
  if (!n || nth > n) return WEBP_MUX_NOT_FOUND;
  const qw_anim_frame *f = m->file.frames + (nth ? nth - 1 : n - 1);
  *out = (WebPMuxFrameInfo){.x_offset = f->x,
                            .y_offset = f->y,
                            .duration = m->file.info.animated ? f->duration_ms : 1,
                            .id = m->file.info.animated ? WEBP_CHUNK_ANMF : WEBP_CHUNK_IMAGE,
                            .dispose_method = (WebPMuxAnimDispose)f->dispose,
                            .blend_method = (WebPMuxAnimBlend)f->replace};
  qw_anim_frame image = *f;
  QwFile file = qw_single(&image);
  return render(&file, &out->bitstream);
}
WebPMuxError WebPMuxAssemble(WebPMux *m, WebPData *out) {
  WebPDataInit(out);
  if (!m || !out) return WEBP_MUX_INVALID_ARGUMENT;
  if (!m->file.info.frame_count) {
    release(&m->anim);
    return WEBP_MUX_INVALID_ARGUMENT;
  }
  qw_anim_info *a = &m->file.info;
  int w, h;
  /* With no explicit canvas, a lone frame becomes a still at the origin. */
  if (a->frame_count == 1 && !m->width) m->file.frames->x = m->file.frames->y = 0;
  bounds(m, &w, &h);
  a->width = m->width ? m->width : w;
  a->height = m->height ? m->height : h;
  if (!valid_canvas(a->width, a->height) || w > a->width || h > a->height)
    return WEBP_MUX_INVALID_ARGUMENT;
  if (a->frame_count == 1 && !m->file.frames->x && !m->file.frames->y && w == a->width &&
      h == a->height) {
    a->animated = 0;
    release(&m->anim);
    m->file.frames->replace = m->file.frames->dispose = 0;
  }
  release(&m->vp8x);
  if (qw_extended(&m->file)) {
    qw_vp8x(&m->file, m->header);
    m->vp8x = (QwMetadata){.data = m->header, .size = 10};
  }
  if (a->animated) {
    if (!m->anim.data) return WEBP_MUX_INVALID_ARGUMENT;
    WebPMuxAnimParams p;
    if (WebPMuxGetAnimationParams(m, &p) != WEBP_MUX_OK) return WEBP_MUX_BAD_DATA;
    a->loop_count = p.loop_count;
    a->bgcolor = p.bgcolor;
  }
  if (!a->animated && (w != a->width || h != a->height)) return WEBP_MUX_INVALID_ARGUMENT;
  return render(&m->file, out);
}
