/* SPDX-License-Identifier: Apache-2.0 */
/* QuickWebP lossless reader. RFC 9649, sections 2.7.1.2 and 3.
 *
 * The same image grammar covers the residuals, the auxiliary maps and
 * the compressed payload of an ALPH chunk. Only the outer image can
 * contain transforms or an entropy map. The general decoder preserves
 * full ARGB for cache lookups. ALPH can often use green-only history.
 */
#include "native/frame.h"
#include "native/parallel.h"

#include <arm_neon.h>
#include <string.h>

#ifdef QUICKWEBP_X86_DISPATCH
#include "platform/x86/dispatch.h"
#include "read_output.h"
#endif

#include "read_codes.h"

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
static void *accelerator(wll_mem *m, size_t bytes) {
  if (m && m->skip_optional) return NULL;
  int previous = m && m->exceeded;
  void *p = wll_mem_alloc(m, bytes);
  if (!p && m) m->exceeded = previous;
  return p;
}

static inline int grid(int width, int scale) { return 1 + ((width - 1) >> scale); }

/* The near codes select offsets in a 16 by 8 neighborhood. High nibble
 * is rows up, low nibble is columns left plus seven (RFC 9649 3.6.2.2). */
static inline unsigned back_pixels(unsigned index, int width) {
  static const uint8_t offsets[] = {
      0x17, 0x08, 0x18, 0x16, 0x27, 0x09, 0x28, 0x26, 0x19, 0x15, 0x29, 0x25, 0x37, 0x0a,
      0x38, 0x36, 0x1a, 0x14, 0x39, 0x35, 0x2a, 0x24, 0x47, 0x0b, 0x48, 0x46, 0x1b, 0x13,
      0x3a, 0x34, 0x49, 0x45, 0x2b, 0x23, 0x57, 0x4a, 0x44, 0x3b, 0x33, 0x0c, 0x58, 0x56,
      0x1c, 0x12, 0x59, 0x55, 0x2c, 0x22, 0x4b, 0x43, 0x5a, 0x54, 0x3c, 0x32, 0x67, 0x0d,
      0x68, 0x66, 0x1d, 0x11, 0x69, 0x65, 0x2d, 0x21, 0x5b, 0x53, 0x4c, 0x42, 0x6a, 0x64,
      0x3d, 0x31, 0x77, 0x0e, 0x78, 0x76, 0x5c, 0x52, 0x1e, 0x10, 0x6b, 0x63, 0x4d, 0x41,
      0x79, 0x75, 0x2e, 0x20, 0x7a, 0x74, 0x3e, 0x30, 0x6c, 0x62, 0x5d, 0x51, 0x0f, 0x7b,
      0x73, 0x4e, 0x40, 0x1f, 0x2f, 0x6d, 0x61, 0x3f, 0x7c, 0x72, 0x5e, 0x50, 0x4f, 0x7d,
      0x71, 0x6e, 0x60, 0x5f, 0x7e, 0x70, 0x6f, 0x7f};
  if (index > 120) return index - 120;
  int cell = offsets[index - 1];
  return (unsigned)qw_max(1, width * (cell >> 4) + (cell & 15) - 7);
}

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
  return back_pixels(expand_number(d >> 8, word >> (d & 255), at), width);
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
  s->cache[(v * 0x1e35a7bdu) >> (32 - s->cache_bits)] = v;
}

#include "read_pixels.h"
#include "read_bytes.h"
#include "read_jump.h"
#include "read_pipeline.h"
#ifndef QUICKWEBP_NO_LOSSY
#include "read_mask.h"
#endif

static wll_status unpack(Bits *b, const Stream *s, uint32_t *pixels) {
  size_t at = b->bit;
  int i = 0, total = s->width * s->height;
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
        pixels[i++] = v;
        if (s->cache) remember(s, v);
      } else if (symbol >= 280) {
        /* An unused slot yields transparent black. Inserting that
         * color can replace a different entry at hash zero. */
        uint32_t v = s->cache[symbol - 280];
        pixels[i++] = v;
        remember(s, v);
      } else {
        unsigned len = expand_number(symbol - 256, word, &at);
        unsigned dist = read_distance(b, &at, c + DISTANCE, s->width);
        if (dist > (unsigned)i || len > (unsigned)(total - i)) return WLL_ERR_INVALID_DATA;
        repeat_pixels(pixels + i, (int)dist, (int)len);
        i += (int)len;
        if (s->cache) {
          /* Earlier cycles of an overlapping copy are overwritten by
           * the final cycle, in exactly the same cache slots. */
          for (int j = i - qw_min((int)dist, (int)len); j < i; ++j) remember(s, pixels[j]);
        }
      }
      if (at > b->end) return WLL_ERR_INVALID_DATA;
    } while (i < stop);
  }
  b->bit = at;
  return WLL_OK;
}

static wll_status image(Bits *b, wll_mem *m, int workers, uint32_t *pixels, int width,
                        int height, View *view);

static wll_status parse_stream(Bits *b, wll_mem *m, Stream *s, int outer) {
  unsigned colors = 0;
  if (take(b, 1)) {
    s->cache_bits = (int)take(b, 4);
    if (!s->cache_bits || s->cache_bits > 11) return WLL_ERR_INVALID_DATA;
    colors = 1u << s->cache_bits;
    s->cache = wll_mem_calloc(m, colors, 4);
    if (!s->cache) return WLL_ERR_OUT_OF_MEMORY;
  }
  s->count = 1;
  if (outer && take(b, 1)) {
    s->scale = 2 + (int)take(b, 3);
    s->pitch = grid(s->width, s->scale);
    int h = grid(s->height, s->scale);
    int cells = h * s->pitch;
    s->map = wll_mem_alloc(m, (size_t)cells * 4);
    if (!s->map) return WLL_ERR_OUT_OF_MEMORY;
    wll_status rc = image(b, m, 1, s->map, s->pitch, h, NULL);
    if (rc != WLL_OK) return rc;
    for (int i = 0; i < cells; ++i) {
      s->map[i] = (s->map[i] >> 8) & 65535;
      s->count = qw_max(s->count, (int)s->map[i] + 1);
    }
  }
  /* Even a one-symbol tree requires at least four bits per alphabet. */
  if (b->bit > b->end || b->end - b->bit < (size_t)s->count * 20) return WLL_ERR_INVALID_DATA;
  s->groups = wll_mem_calloc(m, s->count, sizeof(Group));
  if (!s->groups) return WLL_ERR_OUT_OF_MEMORY;
  const unsigned length[] = {280 + colors, 256, 256, 256, 40};
  for (int i = 0; i < s->count; ++i) {
    for (int j = 0; j < CODES; ++j) {
      wll_status rc = read_code(b, m, s->groups[i].tree + j, length[j]);
      if (rc != WLL_OK) return rc;
    }
  }
  return WLL_OK;
}

static wll_status image(Bits *b, wll_mem *m, int workers, uint32_t *pixels, int width,
                        int height, View *view) {
  Stream stream = {.width = width, .height = height};
  /* Auxiliary images supply their own storage. For ALPH defer the
   * full-color allocation until the prefix groups rule out a direct
   * decode into the caller's single-channel buffer. */
  int full_width = view && view->count ? view->transforms->width : width;
  int pitch = view && view->count && view->transforms->type == INDEX ? width : full_width;
  size_t bytes = (size_t)pitch * height * 4;
  if (view && !alpha_only(view)) {
    pixels = wll_mem_alloc(m, bytes);
    if (!pixels) return WLL_ERR_OUT_OF_MEMORY;
  }
  wll_status rc = parse_stream(b, m, &stream, view != NULL);
  if (rc == WLL_OK && view) {
#ifndef QUICKWEBP_NO_LOSSY
    if (alpha_only(view)) {
      rc = read_mask(b, m, &stream, view);
      if (rc != WLL_ERR_UNSUPPORTED) goto done;
      pixels = wll_mem_alloc(m, bytes);
      if (!pixels) {
        rc = WLL_ERR_OUT_OF_MEMORY;
        goto done;
      }
      rc = WLL_OK;
    }
#endif
    for (int j = view->count - 1; j >= 0; --j) {
      Transform *t = view->transforms + j;
      if (t->type == ADD_GREEN) continue;
      if (t->type != PREDICT) break;
      t->separable = 1;
      for (int k = 0; k < stream.count; ++k) {
        const Code *c = stream.groups[k].tree;
        if (c[RED].table[0] || c[BLUE].table[0] || c[ALPHA].table[0]) {
          t->separable = 0;
          break;
        }
      }
      break;
    }
  }
  if (rc == WLL_OK && view && stream.count == 1 && width * height >= 1024) {
    rc = byte_image(b, &stream, pixels, view, workers);
    if (rc != WLL_ERR_UNSUPPORTED) goto done;
    rc = WLL_OK;
  }
  if (rc == WLL_OK && view) prepare(&stream, m, workers, b->end - b->bit);
  if (rc == WLL_OK) {
    rc = stream.storage ? decode_accel(b, &stream, pixels, view, m, workers)
                        : unpack(b, &stream, pixels);
  }
done:
  wll_mem_free(m, stream.storage);
  if (stream.groups) {
    for (int i = 0; i < stream.count; ++i)
      for (int j = 0; j < CODES; ++j) code_free(m, stream.groups[i].tree + j);
    wll_mem_free(m, stream.groups);
  }
  wll_mem_free(m, stream.cache);
  wll_mem_free(m, stream.map);
  if (view && pixels) {
    if (rc == WLL_OK && !view->emitted) restore(view, pixels, full_width, height, m);
    wll_mem_free(m, pixels);
  }
  return rc;
}

static wll_status read_body(wll_mem *mem, int workers, const uint8_t *src, size_t size,
                            uint8_t *dst, int w, int h, size_t stride, int alpha) {
  workers = qw_workers(workers, WLL_MAX_WORKERS, 1);
  if (!src || !dst || !size || size > UINT32_MAX || size > SIZE_MAX / 8 - 16 || w < 1 ||
      h < 1 || w > WLL_MAX_DIMENSION || h > WLL_MAX_DIMENSION ||
      stride > SIZE_MAX / (size_t)h)
    return WLL_ERR_INVALID_DATA;
  size_t tail = size > 8 ? size - 8 : 0;
  Bits b = {src, 0, size * 8, tail * 8, 0};
  memcpy(&b.tail, src + tail, size - tail);
  Transform transforms[4] = {0};
  int used = 0, count = 0, width = w;
  wll_status rc = WLL_OK;
  while (take(&b, 1)) {
    int type = (int)take(&b, 2);
    if (used & (1 << type)) {
      rc = WLL_ERR_INVALID_DATA;
      goto done;
    }
    used |= 1 << type;
    Transform *t = transforms + count++;
    t->type = type;
    t->width = width;
    if (type == ADD_GREEN) continue;
    int rows;
    if (type == INDEX) {
      t->pitch = 1 + (int)take(&b, 8);
      t->scale = (t->pitch <= 16) + (t->pitch <= 4) + (t->pitch <= 2);
      width = grid(width, t->scale);
      rows = 1;
    } else {
      t->scale = 2 + (int)take(&b, 3);
      t->pitch = grid(width, t->scale);
      rows = grid(h, t->scale);
    }
    int cells = rows * t->pitch;
    t->values = wll_mem_alloc(mem, (size_t)(type == INDEX ? 256 : cells) * 4);
    if (!t->values) {
      rc = WLL_ERR_OUT_OF_MEMORY;
      goto done;
    }
    rc = image(&b, mem, 1, t->values, t->pitch, rows, NULL);
    if (rc != WLL_OK) goto done;
    if (type == INDEX) {
      for (int j = 1; j < cells; ++j)
        t->values[j] = add_pixel(t->values[j - 1], t->values[j]);
      memset(t->values + cells, 0, (size_t)(256 - cells) * 4);
    } else if (type == PREDICT) {
      int select = 0, right = 0;
      for (int j = 0; j < cells; ++j) {
        t->values[j] = (t->values[j] >> 8) & 255;
        if (j == 0) t->uniform = (int)t->values[j];
        if ((int)t->values[j] != t->uniform) t->uniform = -1;
        unsigned mode = t->values[j];
        select += mode == 11;
        right |= mode == 3 || mode == 5 || mode == 9 || mode == 10;
        if (mode >= 14) {
          rc = WLL_ERR_INVALID_DATA;
          goto done;
        }
      }
      t->rectangles = !right && select * 2 >= cells && t->uniform < 0;
    }
  }
  View view = {transforms, count, alpha, 0, dst, stride};
  rc = image(&b, mem, workers, NULL, width, h, &view);
done:
  for (int j = 0; j < count; ++j) wll_mem_free(mem, transforms[j].values);
  return rc == WLL_ERR_OUT_OF_MEMORY && mem && mem->exceeded ? WLL_ERR_LIMIT : rc;
}

#ifndef QUICKWEBP_NO_LOSSLESS
wll_status qw_vp8l_read(wll_mem *mem, int workers, const qw_frame *frame, uint8_t *rgba,
                        size_t stride) {
  if (!frame || !frame->image || frame->size < 6 || frame->image[0] != 0x2f ||
      (frame->image[4] & 0xe0) || stride < (size_t)frame->width * 4)
    return WLL_ERR_INVALID_DATA;
  return read_body(mem, workers, frame->image + 5, frame->size - 5, rgba, frame->width,
                   frame->height, stride, 0);
}
#endif

#ifndef QUICKWEBP_NO_LOSSY
wll_status qw_vp8l_mask(wll_mem *mem, int workers, const uint8_t *src, size_t bytes,
                        uint8_t *mask, int width, int height) {
  return read_body(mem, workers, src, bytes, mask, width, height, (size_t)width, 1);
}
#endif
