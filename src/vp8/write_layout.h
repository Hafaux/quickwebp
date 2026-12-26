/* The first partition is shared by all workers. It carries the settings,
 * probability edits and one raster-ordered map of the predictions. */
#ifndef QUICKWEBP_WRITE_LAYOUT_H
#define QUICKWEBP_WRITE_LAYOUT_H
#include "vp8/write_symbols.h"

typedef struct {
  Alphabet *alphabet;
  Transfers *bank;
  const Census *stats;
  int jobs, optimize;
} FitJob;

static void fit_slice(void *context, size_t j) {
  const FitJob *p = context;
  for (int k = (int)j; k < MODELS; k += p->jobs)
    fit_model(p->alphabet, p->bank, p->stats, k, p->optimize);
}

static void fit_alphabet(Alphabet *a, Transfers *bank, const Census *stats,
                         int count, int workers, int optimize) {
  const uint32_t *s = stats->segment;
  a->segment[0] = (uint8_t)chance(s[0] + s[1], count);
  a->segment[1] = (uint8_t)chance(s[0], s[0] + s[1]);
  a->segment[2] = (uint8_t)chance(s[2], s[2] + s[3]);
  a->skip = stats->skipped ? (int)chance(count - stats->skipped, count) : -1;
  for (int i = VARIABLE; i < TOTAL; ++i) a->lut[i] = &tail_steps[i - VARIABLE];
  int jobs = qw_min(6, qw_workers(workers, count, 350));
  FitJob job = {a, bank, stats, jobs, optimize};
  qw_parallel(jobs, &job, fit_slice);
}

static void emit_settings(Interval *a, const qw_settings *s,
                          const Alphabet *book, int parts) {
  put_uint(a, 0, 2);
  put_decision(a, 128, s->groups > 1);
  if (s->groups > 1) {
    put_uint(a, 7, 3); /* new map, new features, absolute values */
    for (int i = 0; i < 4; ++i) put_signed(a, s->q[i], 7);
    for (int i = 0; i < 4; ++i) put_signed(a, s->filter[i], 6);
    for (int i = 0; i < 3; ++i) {
      unsigned p = book->segment[i];
      put_decision(a, 128, p != 255);
      if (p != 255) put_uint(a, p, 8);
    }
  }
  put_decision(a, 128, s->simple);
  int level = s->filter[0];
  for (int i = 1; i < s->groups; ++i) level = qw_max(level, s->filter[i]);
  put_uint(a, level, 6);
  put_uint(a, s->sharpness, 3);
  put_decision(a, 128, s->i4_delta != 0);
  if (s->i4_delta) {
    put_uint(a, 16, 5);
    put_signed(a, s->i4_delta, 6);
    put_uint(a, 0, 3);
  }
  put_uint(a, __builtin_ctz((unsigned)parts), 2);
  put_uint(a, s->q[0], 7);
  put_signed(a, s->ydc, 4);
  put_signed(a, s->y2dc, 4);
  put_signed(a, s->y2ac, 4);
  put_signed(a, s->uvdc, 4);
  put_signed(a, s->uvac, 4);
  put_decision(a, 128, 0); /* no following frame */
  for (int i = 0; i < MODELS; ++i) {
    const uint8_t *def = qw_coeff_default[i / 24][i / 3 % 8][i % 3];
    const uint8_t *update = qw_coeff_update[i / 24][i / 3 % 8][i % 3];
    for (int j = 0; j < 11; ++j) {
      int p = book->p[i][j];
      put_decision(a, update[j], p != def[j]);
      if (p != def[j]) put_uint(a, p, 8);
    }
  }
  put_decision(a, 128, book->skip >= 0);
  if (book->skip >= 0) put_uint(a, book->skip, 8);
}

static void emit_modes(Interval *a, const qw_settings *s, const Alphabet *book,
                       const Prediction *map, int cols, int rows) {
  uint8_t above[4096];
  memset(above, 0, cols * 4);
  static const uint8_t order[4] = {0, 3, 1, 2};
  for (int y = 0; y < rows; ++y) {
    uint8_t west[4] = {0};
    for (int x = 0; x < cols; ++x, ++map) {
      if (s->groups > 1) {
        const int half = map->seg >> 1;
        put_decision(a, book->segment[0], half);
        put_decision(a, book->segment[1 + half], map->seg & 1);
      }
      if (book->skip >= 0) put_decision(a, book->skip, map->skip);
      put_decision(a, 145, map->y != 4);
      uint8_t *up = above + 4 * x;
      if (map->y == 4) {
        for (int i = 0; i < 4; ++i) {
          unsigned left = west[i];
          for (int j = 0; j < 4; ++j) {
            unsigned k = up[j] * 10 + left;
            left = up[j] = map->small[4 * i + j];
            emit_symbol(a, &intra_steps[k][left], &intra[k][left]);
          }
          west[i] = (uint8_t)left;
        }
      } else {
        unsigned code = order[map->y];
        put_decision(a, 156, code >> 1);
        put_decision(a, code < 2 ? 163 : 128, code & 1);
        memset(up, map->y, 4);
        memset(west, map->y, 4);
      }
      unsigned uv = order[map->uv];
      put_decision(a, 142, uv != 0);
      if (uv) put_decision(a, 114, uv != 1);
      if (uv >= 2) put_decision(a, 183, uv == 3);
    }
  }
}

static void bytes24(uint8_t *p, uint32_t x) {
  p[0] = (uint8_t)x;
  p[1] = (uint8_t)(x >> 8);
  p[2] = (uint8_t)(x >> 16);
}

static void chunk_header(uint8_t *p, const char tag[4], uint32_t size) {
  memcpy(p, tag, 4);
  memcpy(p + 4, &size, 4);
}

static qw_status wrap_webp(qw_workspace *mem, int w, int h, const Interval *modes,
                           const Interval *part,
                            int count, const uint8_t *alpha, uint32_t alpha_bytes,
                            uint8_t **out, size_t *bytes) {
  size_t vp8 = 10 + modes->used + 3 * (count - 1);
  if (modes->used >= (1u << 19)) return QW_ERR_PARTITION;
  for (int i = 0; i < count; ++i) {
    if (i + 1 < count && part[i].used >= (1u << 24)) return QW_ERR_PARTITION;
    vp8 += part[i].used;
  }
  size_t size = 20 + vp8 + (vp8 & 1);
  if (alpha) size += 26 + (size_t)alpha_bytes + (alpha_bytes & 1);
  if (size > UINT32_MAX) return QW_ERR_LIMIT;
  uint8_t *data = qw_output(mem, size);
  if (!data) return QW_ERR_OUT_OF_MEMORY;
  chunk_header(data, "RIFF", (uint32_t)size - 8);
  memcpy(data + 8, "WEBP", 4);
  uint8_t *p = data + 12;
  if (alpha) {
    chunk_header(p, "VP8X", 10);
    p[8] = 16;
    memset(p + 9, 0, 3);
    bytes24(p + 12, w - 1);
    bytes24(p + 15, h - 1);
    chunk_header(p + 18, "ALPH", alpha_bytes);
    memcpy(p + 26, alpha, alpha_bytes);
    p += 26 + alpha_bytes;
    if (alpha_bytes & 1) *p++ = 0;
  }
  chunk_header(p, "VP8 ", (uint32_t)vp8);
  bytes24(p + 8, ((uint32_t)modes->used << 5) | 16);
  memcpy(p + 11, "\x9d\x01\x2a", 3);
  p[14] = (uint8_t)w;
  p[15] = (uint8_t)(w >> 8);
  p[16] = (uint8_t)h;
  p[17] = (uint8_t)(h >> 8);
  p += 18;
  memcpy(p, modes->bytes, modes->used);
  p += modes->used;
  for (int i = 0; i + 1 < count; ++i) {
    bytes24(p, (uint32_t)part[i].used);
    p += 3;
  }
  for (int i = 0; i < count; ++i) {
    memcpy(p, part[i].bytes, part[i].used);
    p += part[i].used;
  }
  if (vp8 & 1) *p = 0;
  *out = data;
  *bytes = size;
  return QW_OK;
}
#endif
