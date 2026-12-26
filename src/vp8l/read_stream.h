/* SPDX-License-Identifier: Apache-2.0 */
/* The headers of a VP8L stream and its general pixel loop. The incremental decoder of the
 * libwebp interface uses them, too. */
#ifndef QUICKWEBP_READ_STREAM_H
#define QUICKWEBP_READ_STREAM_H
#include "format.h"
#include "read_codes.h"
#include "read_transforms.h"

enum { GREEN, RED, BLUE, ALPHA, DISTANCE, CODES };

typedef struct {
  uint32_t op, value;
} Entry;

typedef struct {
  Code tree[CODES];
  union {
    Entry *jump;          /* Several green literals per lookup. */
    uint32_t *blue_alpha; /* Optional suffix for color literals. */
  };
  uint32_t *rgb;
  unsigned mask, fixed;
} Group;

typedef struct {
  Group *groups;
  uint32_t *map, *cache;
  Entry *storage;
  int width, height, pitch, scale, cache_bits, count, mono, octets;
} Stream;

/* Optional tables and parallel buffers never turn an otherwise valid
 * low-memory decode into a budget failure. */
static inline void *accelerator(qw_workspace *m, size_t bytes) {
  if (m && m->skip_optional) return NULL;
  int previous = m && m->exceeded;
  void *p = qw_scratch(m, bytes);
  if (!p && m) m->exceeded = previous;
  return p;
}

static inline int grid(int width, int scale) { return 1 + ((width - 1) >> scale); }

static inline unsigned expand_number(unsigned code, uint64_t word, size_t *at) {
  if (code < 4) return code + 1;
  unsigned n = (code >> 1) - 1;
  *at += n;
  return 1 + ((2 + (code & 1)) << n) + ((unsigned)word & ((1u << n) - 1));
}

static inline unsigned read_distance(const Bits *b, size_t *at, const Code *code, int width) {
  uint64_t word = look(b, *at);
  unsigned d = lookup(code, word);
  *at += d & 255;
  return qw_back_pixels(expand_number(d >> 8, word >> (d & 255), at), width);
}

static __attribute__((noinline)) void repeat_pixels(uint32_t *p, int dist, int count) {
  const uint32_t *q = p - dist;
  if (dist >= count) {
    memcpy(p, q, (size_t)count * 4);
  } else if (dist == 1) {
    uint32_t v = *q;
    for (int i = 0; i < count; ++i) p[i] = v;
  } else {
    for (int i = 0; i < count; ++i) p[i] = q[i];
  }
}

static inline void remember(const Stream *s, uint32_t v) {
  s->cache[qw_cache_slot(v, s->cache_bits)] = v;
}

/* Decodes from pixel `*done` on. After an error `b` and `*done` are at the start of the symbol
 * that caused it, so decoding can continue once there is more data. */
static qw_status unpack(Bits *b, const Stream *s, uint32_t *pixels, int *done) {
  size_t at = b->bit;
  int i = *done, total = s->width * s->height;
  while (i < total) {
    int stop = total;
    const Group *g = s->groups;
    if (s->count > 1) {
      int row = i / s->width, col = i - row * s->width;
      int tile = (row >> s->scale) * s->pitch + (col >> s->scale);
      g += s->map[tile];
      int edge = ((col >> s->scale) + 1) << s->scale;
      stop = i + qw_min(edge, s->width) - col;
    }
    const Code *c = g->tree;
    do {
      b->bit = at;
      *done = i;
      uint64_t word = look(b, at);
      unsigned lead = lookup(c + GREEN, word);
      word >>= lead & 255;
      at += lead & 255;
      unsigned symbol = lead >> 8;
      if (symbol < 256) {
        unsigned r = lookup(c + RED, word);
        word >>= r & 255;
        unsigned bl = lookup(c + BLUE, word);
        word >>= bl & 255;
        unsigned bits = (lead & 255) + (r & 255) + (bl & 255);
        at += (r & 255) + (bl & 255);
        if (bits > 42) word = look(b, at);
        unsigned a = lookup(c + ALPHA, word);
        at += a & 255;
        uint32_t v = ((a & 0xff00) << 16) | ((r & 0xff00) << 8) | (symbol << 8) | (bl >> 8);
        if (at > b->end) return damaged(b, at);
        pixels[i++] = v;
        if (s->cache) remember(s, v);
      } else if (symbol >= 280) {
        if (at > b->end) return damaged(b, at);
        /* An unused slot yields transparent black. Inserting that
         * color can replace a different entry at hash zero. */
        uint32_t v = s->cache[symbol - 280];
        pixels[i++] = v;
        remember(s, v);
      } else {
        unsigned len = expand_number(symbol - 256, word, &at);
        unsigned dist = read_distance(b, &at, c + DISTANCE, s->width);
        if (at > b->end || dist > (unsigned)i || len > (unsigned)(total - i))
          return damaged(b, at);
        repeat_pixels(pixels + i, (int)dist, (int)len);
        i += (int)len;
        if (s->cache) {
          /* Earlier cycles of an overlapping copy are overwritten by
           * the final cycle, in exactly the same cache slots. */
          for (int j = i - qw_min((int)dist, (int)len); j < i; ++j) remember(s, pixels[j]);
        }
      }
    } while (i < stop);
  }
  b->bit = at;
  *done = i;
  return QW_OK;
}

static void stream_free(qw_workspace *m, Stream *s) {
  qw_drop(m, s->storage);
  if (s->groups) {
    for (int i = 0; i < s->count; ++i)
      for (int j = 0; j < CODES; ++j) code_free(m, s->groups[i].tree + j);
    qw_drop(m, s->groups);
  }
  qw_drop(m, s->cache);
  qw_drop(m, s->map);
}

static qw_status read_values(Bits *b, qw_workspace *m, uint32_t **values, size_t room, int width,
                             int height);

/* Reads everything before the pixels. `outer` images can have several groups of codes.
 * After an error, too, stream_free() releases the memory. */
static qw_status parse_stream(Bits *b, qw_workspace *m, Stream *s, int outer) {
  unsigned colors = 0;
  if (take(b, 1)) {
    s->cache_bits = (int)take(b, 4);
    if (!s->cache_bits || s->cache_bits > 11) return damaged(b, b->bit);
    colors = 1u << s->cache_bits;
    s->cache = qw_scratch_zero(m, colors, 4);
    if (!s->cache) return QW_ERR_OUT_OF_MEMORY;
  }
  s->count = 1;
  if (outer && take(b, 1)) {
    s->scale = 2 + (int)take(b, 3);
    s->pitch = grid(s->width, s->scale);
    int h = grid(s->height, s->scale);
    int cells = h * s->pitch;
    qw_status rc = read_values(b, m, &s->map, cells, s->pitch, h);
    if (rc != QW_OK) return rc;
    for (int i = 0; i < cells; ++i) {
      s->map[i] = (s->map[i] >> 8) & 65535;
      s->count = qw_max(s->count, (int)s->map[i] + 1);
    }
  }
  /* Even a one-symbol tree requires at least four bits per alphabet. */
  if (b->bit > b->end || b->end - b->bit < (size_t)s->count * 20)
    return damaged(b, b->bit + (size_t)s->count * 20);
  s->groups = qw_scratch_zero(m, s->count, sizeof(Group));
  if (!s->groups) return QW_ERR_OUT_OF_MEMORY;
  const unsigned length[] = {280 + colors, 256, 256, 256, 40};
  for (int i = 0; i < s->count; ++i) {
    for (int j = 0; j < CODES; ++j) {
      qw_status rc = read_code(b, m, s->groups[i].tree + j, length[j]);
      if (rc != QW_OK) return rc;
    }
  }
  return QW_OK;
}

/* An auxiliary image, in new memory with `room` for at least all of its values. The codes come
 * first, as a few damaged bytes can claim a large image. */
static qw_status read_values(Bits *b, qw_workspace *m, uint32_t **values, size_t room, int width,
                             int height) {
  Stream s = {.width = width, .height = height};
  int done = 0;
  qw_status rc = parse_stream(b, m, &s, 0);
  if (rc == QW_OK) {
    *values = qw_scratch(m, room * 4);
    rc = *values ? unpack(b, &s, *values, &done) : QW_ERR_OUT_OF_MEMORY;
  }
  stream_free(m, &s);
  return rc;
}

/* Fills up to four transforms, whose values the caller frees, and sets the width of the image
 * as it is coded. */
static qw_status read_transforms(Bits *b, qw_workspace *m, Transform *transforms, int *count,
                                 int *width, int height) {
  int used = 0;
  while (take(b, 1)) {
    int type = (int)take(b, 2);
    if (used & (1 << type)) return damaged(b, b->bit);
    used |= 1 << type;
    Transform *t = transforms + (*count)++;
    t->type = type;
    t->width = *width;
    if (type == ADD_GREEN) continue;
    int rows;
    if (type == INDEX) {
      t->pitch = 1 + (int)take(b, 8);
      t->scale = (t->pitch <= 16) + (t->pitch <= 4) + (t->pitch <= 2);
      *width = grid(*width, t->scale);
      rows = 1;
    } else {
      t->scale = 2 + (int)take(b, 3);
      t->pitch = grid(*width, t->scale);
      rows = grid(height, t->scale);
    }
    int cells = rows * t->pitch;
    qw_status rc = read_values(b, m, &t->values, type == INDEX ? 256 : cells, t->pitch, rows);
    if (rc != QW_OK) return rc;
    if (type == INDEX) {
      for (int j = 1; j < cells; ++j)
        t->values[j] = add_pixel(t->values[j - 1], t->values[j]);
      memset(t->values + cells, 0, (size_t)(256 - cells) * 4);
    } else if (type == PREDICT) {
      int select = 0, right = 0;
      for (int j = 0; j < cells; ++j) {
        /* As in libwebp, the unused modes 14 and 15 predict black like mode 0. */
        t->values[j] = (t->values[j] >> 8) & 15;
        if (t->values[j] > 13) t->values[j] = 0;
        if (j == 0) t->uniform = (int)t->values[j];
        if ((int)t->values[j] != t->uniform) t->uniform = -1;
        unsigned mode = t->values[j];
        select += mode == 11;
        right |= mode == 3 || mode == 5 || mode == 9 || mode == 10;
      }
      t->rectangles = !right && select * 2 >= cells && t->uniform < 0;
    }
  }
  return QW_OK;
}
#endif
