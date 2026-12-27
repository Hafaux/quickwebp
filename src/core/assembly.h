/* SPDX-License-Identifier: Apache-2.0 */
#ifndef QUICKWEBP_ASSEMBLY_H
#define QUICKWEBP_ASSEMBLY_H
#include "core/animation.h"

typedef struct {
  char tag[4];
  const uint8_t *data;
  size_t size;
  int owned;
} QwMetadata;

typedef struct {
  qw_anim_info info;
  qw_anim_frame *frames;
  QwMetadata *metadata;
  size_t count;
} QwFile;

static inline uint8_t *qw_chunk_header(uint8_t *p, const char *tag, size_t n) {
  memcpy(p, tag, 4);
  qw_put32(p + 4, (uint32_t)n);
  if (n & 1) p[8 + n] = 0;
  return p + 8;
}
static inline int qw_file_flags(const QwFile *file) {
  int flags = file->info.animated ? 2 : 0;
  for (size_t i = 0; i < file->count; i++) flags |= qw_meta_flag(file->metadata[i].tag);
  for (size_t i = 0; i < file->info.frame_count; i++)
    if (file->frames[i].has_alpha) flags |= 16;
  return flags;
}
static inline int qw_extended(const QwFile *file) {
  return file->info.animated || file->count ||
         (!file->frames[0].lossless && file->frames[0].has_alpha);
}
/* A mux can also borrow elementary streams without a RIFF chunk header. */
static inline int qw_bare(const qw_anim_frame *f) {
  return !qw_image_tag(f->fragment) && !qw_tag(f->fragment, "ALPH");
}
static inline size_t qw_file_size(const QwFile *file) {
  size_t n = 12 + (qw_extended(file) ? 18 : 0) + (file->info.animated ? 14 : 0);
  for (size_t i = 0; i < file->count; i++) n += 8 + qw_padded(file->metadata[i].size);
  for (size_t i = 0; i < file->info.frame_count; i++)
    n += (file->info.animated ? 24 : 0) + qw_padded(file->frames[i].size) +
         8 * qw_bare(file->frames + i);
  return n;
}
static inline void qw_vp8x(const QwFile *file, uint8_t *p) {
  qw_put32(p, qw_file_flags(file));
  qw_put24(p + 4, file->info.width - 1);
  qw_put24(p + 7, file->info.height - 1);
}
static inline void qw_write_file(const QwFile *file, uint8_t *p, size_t n) {
  const qw_anim_info *a = &file->info;
  p = qw_chunk_header(p, "RIFF", n - 8);
  memcpy(p, "WEBP", 4);
  p += 4;
  if (qw_extended(file)) {
    p = qw_chunk_header(p, "VP8X", 10);
    qw_vp8x(file, p);
    p += 10;
  }
  /* ICC precedes the image data. EXIF, XMP and unknown chunks follow it. */
  const int order[] = {32, -1, 8, 4, 0};
  for (int pass = 0; pass < 5; pass++) {
    if (order[pass] != -1) {
      for (size_t i = 0; i < file->count; i++) {
        const QwMetadata *m = file->metadata + i;
        if (qw_meta_flag(m->tag) != order[pass]) continue;
        p = qw_chunk_header(p, m->tag, m->size);
        if (m->size) memcpy(p, m->data, m->size);
        p += qw_padded(m->size);
      }
      continue;
    }
    if (a->animated) {
      p = qw_chunk_header(p, "ANIM", 6);
      qw_put32(p, a->bgcolor);
      p[4] = a->loop_count;
      p[5] = a->loop_count >> 8;
      p += 6;
    }
    for (size_t i = 0; i < a->frame_count; i++) {
      const qw_anim_frame *f = file->frames + i;
      if (a->animated) {
        p = qw_chunk_header(p, "ANMF", 16 + qw_padded(f->size) + 8 * qw_bare(f));
        qw_put24(p, f->x / 2);
        qw_put24(p + 3, f->y / 2);
        qw_put24(p + 6, f->width - 1);
        qw_put24(p + 9, f->height - 1);
        qw_put24(p + 12, f->duration_ms);
        p[15] = f->dispose + 2 * f->replace;
        p += 16;
      }
      if (qw_bare(f)) p = qw_chunk_header(p, f->lossless ? "VP8L" : "VP8 ", f->size);
      memcpy(p, f->fragment, f->size);
      if (f->size & 1) p[f->size] = 0;
      p += qw_padded(f->size);
    }
  }
}
static inline QwFile qw_single(qw_anim_frame *frame) {
  return (QwFile){.info = {.width = frame->width, .height = frame->height, .frame_count = 1},
                  .frames = frame};
}
#endif
