/* SPDX-License-Identifier: Apache-2.0 */
/* A VP8L reader that hands out rows while the file is still arriving. See RFC
 * 9649, section 3. Complete files normally use the faster QuickWebP decoder.
 * This one also reports the coding tools for WebPAuxStats. */
#include <stdlib.h>
#include <string.h>

#include "compat.h"

typedef struct {
  const uint8_t *data;
  size_t size; /* bytes present */
  uint64_t at; /* bits */
} Bits;

static inline uint64_t peek(const Bits *b) {
  const size_t byte = (size_t)(b->at >> 3);
  uint64_t v = 0;
  if (byte + 8 <= b->size) {
    memcpy(&v, b->data + byte, 8);
  } else {
    for (size_t i = byte; i < b->size; ++i) v |= (uint64_t)b->data[i] << 8 * (i - byte);
  }
  return v >> (b->at & 7);
}

static inline unsigned take(Bits *b, int n) {
  const unsigned v = (unsigned)peek(b) & ((1u << n) - 1);
  b->at += n;
  return v;
}

static inline int past_end(const Bits *b) { return b->at > 8 * (uint64_t)b->size; }

/* ---- Prefix codes ---- */

enum { ROOT = 8, LONGEST = 15, LENGTHS = 24, DISTANCES = 40 };

/* Codes of up to `root` bits come from a table of symbol << 8 | length. Longer
 * ones have length 0 there and are found by their canonical position. */
typedef struct {
  uint32_t *table;
  uint16_t *symbols;
  uint16_t count[LONGEST + 1];
  int root;
} Code;

typedef struct {
  Code code[5]; /* green and lengths and cache, red, blue, alpha, distance */
} Group;

typedef struct {
  int type, bits, width; /* image width after undoing the transform */
  int packed;            /* log2 of the pixels in one index */
  int columns;
  uint32_t *data;
} Transform;

enum { PREDICT, CROSS_COLOR, ADD_GREEN, PALETTE };

typedef struct Block {
  struct Block *next;
} Block;

struct qwc_vp8l {
  int width, height;
  Block *blocks; /* owns everything read from the headers */
  size_t tried;  /* bytes at the last attempt to read the headers */
  int ready;
  Transform transform[4];
  int transforms, coded_width;
  Group *groups;
  uint32_t *map;
  int map_bits, map_columns;
  int cache_bits;
  uint32_t *cache;
  uint32_t *pixels;
  size_t done; /* pixels */
  uint64_t at;
  int rows;
  uint32_t *row[2];
  uint32_t *upper; /* the row above, before the transforms undone later */
  qwc_vp8l_info info;
};

static void *hold(qwc_vp8l *d, size_t n, size_t size) {
  if (size && n > (SIZE_MAX - 16) / size) return NULL;
  Block *b = calloc(1, 16 + n * size);
  if (!b) return NULL;
  b->next = d->blocks;
  d->blocks = b;
  return (uint8_t *)b + 16;
}

static void release(qwc_vp8l *d) {
  while (d->blocks) {
    Block *b = d->blocks;
    d->blocks = b->next;
    free(b);
  }
}

qwc_vp8l *qwc_vp8l_new(int width, int height) {
  qwc_vp8l *d = calloc(1, sizeof(*d));
  if (d) {
    d->width = width;
    d->height = height;
  }
  return d;
}

void qwc_vp8l_free(qwc_vp8l *d) {
  if (!d) return;
  release(d);
  free(d);
}

qwc_vp8l_info qwc_vp8l_describe(const qwc_vp8l *d) { return d->info; }

/* The first error wins, so callers can check once after several reads. */
typedef enum { FINE, SHORT, BROKEN, MEMORY } Result;

static unsigned reversed(unsigned v, int n) {
  unsigned r = 0;
  for (; n--; v >>= 1) r = r << 1 | (v & 1);
  return r;
}

static Result build_code(qwc_vp8l *d, Code *c, const uint8_t *lengths, int size) {
  int used = 0, last = 0, longest = 0;
  memset(c->count, 0, sizeof(c->count));
  for (int i = 0; i < size; ++i) {
    if (!lengths[i]) continue;
    ++c->count[lengths[i]];
    ++used;
    last = i;
    longest = qwc_max(longest, lengths[i]);
  }
  if (!used) return BROKEN;
  if (used == 1) { /* takes no bits at all */
    c->root = 0;
    c->table = hold(d, 1, sizeof(*c->table));
    if (!c->table) return MEMORY;
    c->table[0] = (uint32_t)last << 8 | 0x80;
    return FINE;
  }
  unsigned first[LONGEST + 2] = {0}, offset[LONGEST + 2] = {0}, space = 0;
  for (int n = 1; n <= LONGEST; ++n) {
    space += (unsigned)c->count[n] << (LONGEST - n);
    first[n + 1] = (first[n] + c->count[n]) << 1;
    offset[n + 1] = offset[n] + c->count[n];
  }
  if (space != 1u << LONGEST) return BROKEN;
  c->root = qwc_min(longest, ROOT);
  c->table = hold(d, (size_t)1 << c->root, sizeof(*c->table));
  c->symbols = hold(d, used, sizeof(*c->symbols));
  if (!c->table || !c->symbols) return MEMORY;
  for (int i = 0; i < size; ++i) {
    const int n = lengths[i];
    if (!n) continue;
    c->symbols[offset[n]++] = (uint16_t)i;
    const unsigned code = first[n]++;
    if (n > c->root) continue;
    for (unsigned j = reversed(code, n); j < 1u << c->root; j += 1u << n)
      c->table[j] = (uint32_t)i << 8 | (uint32_t)n;
  }
  return FINE;
}

static inline unsigned read_symbol(Bits *b, const Code *c) {
  uint64_t v = peek(b);
  const uint32_t entry = c->table[v & ((1u << c->root) - 1)];
  if (entry & 0xff) {
    b->at += entry & 0x7f;
    return entry >> 8;
  }
  int code = 0, first = 0, index = 0;
  for (int n = 1; n <= LONGEST; ++n, v >>= 1) {
    code = code << 1 | (int)(v & 1);
    first <<= 1;
    if (code - first < c->count[n]) {
      b->at += n;
      return c->symbols[index + code - first];
    }
    first += c->count[n];
    index += c->count[n];
  }
  return 0; /* not reached: the code is complete */
}

static Result read_code(qwc_vp8l *d, Bits *b, Code *c, int size) {
  uint8_t lengths[256 + LENGTHS + 2048] = {0};
  if (take(b, 1)) {
    const int two = (int)take(b, 1);
    const unsigned one = take(b, take(b, 1) ? 8 : 1);
    if ((int)one < size) lengths[one] = 1;
    else return past_end(b) ? SHORT : BROKEN;
    if (two) {
      const unsigned other = take(b, 8);
      if ((int)other >= size) return past_end(b) ? SHORT : BROKEN;
      lengths[other] = 1;
    }
  } else {
    static const uint8_t order[19] = {17, 18, 0, 1, 2,  3,  4,  5,  16, 6,
                                      7,  8,  9, 10, 11, 12, 13, 14, 15};
    uint8_t meta[19] = {0};
    const int listed = 4 + (int)take(b, 4);
    for (int i = 0; i < listed; ++i) meta[order[i]] = (uint8_t)take(b, 3);
    int limit = size;
    if (take(b, 1)) {
      const int n = 2 + 2 * (int)take(b, 3);
      limit = 2 + (int)take(b, n);
      if (limit > size) return past_end(b) ? SHORT : BROKEN;
    }
    if (past_end(b)) return SHORT;
    Code lens = {0};
    Block *mark = d->blocks;
    Result result = build_code(d, &lens, meta, 19);
    int previous = 8;
    for (int i = 0; !result && i < size && limit-- > 0;) {
      const unsigned s = read_symbol(b, &lens);
      if (s < 16) {
        lengths[i++] = (uint8_t)s;
        if (s) previous = (int)s;
      } else {
        const int extra = s == 16 ? 2 : s == 17 ? 3 : 7;
        int n = (s == 18 ? 11 : 3) + (int)take(b, extra);
        if (i + n > size) result = BROKEN;
        else if (s == 16) memset(lengths + i, previous, n);
        i += n;
      }
      if (past_end(b)) result = SHORT;
    }
    while (d->blocks != mark) {
      Block *next = d->blocks->next;
      free(d->blocks);
      d->blocks = next;
    }
    if (result) return result;
  }
  if (past_end(b)) return SHORT;
  return build_code(d, c, lengths, size);
}

static Result read_group(qwc_vp8l *d, Bits *b, Group *g, int cache_bits) {
  const int sizes[5] = {256 + LENGTHS + (cache_bits ? 1 << cache_bits : 0), 256, 256, 256,
                        DISTANCES};
  for (int i = 0; i < 5; ++i) {
    const Result r = read_code(d, b, &g->code[i], sizes[i]);
    if (r) return r;
  }
  return FINE;
}

/* ---- Pixels ---- */

static inline unsigned read_number(Bits *b, unsigned code) {
  if (code < 4) return code + 1;
  const int n = (int)(code - 2) >> 1;
  return ((2 + (code & 1)) << n) + take(b, n) + 1;
}

/* The first 120 distances are neighbours. High nibble: rows up. Low nibble:
 * columns to the left plus seven. The table is that of src/vp8l/read.c. */
static size_t near_or_far(unsigned code, int width) {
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
  if (code > 120) return code - 120;
  const int cell = offsets[code - 1];
  return (size_t)qwc_max(1, width * (cell >> 4) + (cell & 15) - 7);
}

static inline void remember(uint32_t *cache, int bits, uint32_t p) {
  cache[(p * 0x1e35a7bdu) >> (32 - bits)] = p;
}

typedef struct {
  const Group *groups;
  const uint32_t *map;
  int map_bits, map_columns, width, cache_bits;
  uint32_t *cache, *pixels;
  size_t total;
} Stream;

/* Reads whole symbols from *done on. Stops before the first incomplete one. */
static Result read_pixels(const Stream *s, Bits *b, size_t *done) {
  size_t i = *done;
  int x = (int)(i % s->width), y = (int)(i / s->width);
  const int mask = s->map ? (1 << s->map_bits) - 1 : -1;
  const Group *g = s->groups;
  if (s->map && i < s->total)
    g += s->map[(size_t)(y >> s->map_bits) * s->map_columns + (x >> s->map_bits)];
  Result result = FINE;
  while (i < s->total) {
    if (s->map && !(x & mask))
      g = s->groups + s->map[(size_t)(y >> s->map_bits) * s->map_columns + (x >> s->map_bits)];
    const uint64_t start = b->at;
    const unsigned green = read_symbol(b, &g->code[0]);
    size_t n = 1;
    if (green < 256) {
      const uint32_t r = read_symbol(b, &g->code[1]), blue = read_symbol(b, &g->code[2]);
      s->pixels[i] = (uint32_t)read_symbol(b, &g->code[3]) << 24 | r << 16 | green << 8 | blue;
    } else if (green < 256 + LENGTHS) {
      n = read_number(b, green - 256);
      const size_t distance =
          near_or_far(read_number(b, read_symbol(b, &g->code[4])), s->width);
      if (!past_end(b)) {
        if (distance > i || n > s->total - i) {
          result = BROKEN;
          break;
        }
        for (size_t j = 0; j < n; ++j) s->pixels[i + j] = s->pixels[i + j - distance];
      }
    } else {
      s->pixels[i] = s->cache[green - 256 - LENGTHS];
    }
    if (past_end(b)) {
      b->at = start;
      result = SHORT;
      break;
    }
    if (s->cache_bits)
      for (size_t j = 0; j < n; ++j) remember(s->cache, s->cache_bits, s->pixels[i + j]);
    i += n;
    x += (int)n;
    if (x >= s->width) {
      y += x / s->width;
      x %= s->width;
      if (s->map && i < s->total && (x & mask))
        g = s->groups + s->map[(size_t)(y >> s->map_bits) * s->map_columns + (x >> s->map_bits)];
    } else if (n > 1 && s->map && (x & mask)) {
      g = s->groups + s->map[(size_t)(y >> s->map_bits) * s->map_columns + (x >> s->map_bits)];
    }
  }
  *done = i;
  return result;
}

/* An auxiliary image: no transforms and a single group of codes. */
static Result read_image(qwc_vp8l *d, Bits *b, int width, int height, uint32_t **out) {
  Group g = {0};
  Stream s = {.groups = &g, .width = width, .total = (size_t)width * height};
  const int cached = (int)take(b, 1);
  if (cached) {
    s.cache_bits = (int)take(b, 4);
    if (s.cache_bits < 1 || s.cache_bits > 11) return past_end(b) ? SHORT : BROKEN;
    s.cache = hold(d, (size_t)1 << s.cache_bits, sizeof(uint32_t));
    if (!s.cache) return MEMORY;
  }
  Result r = read_group(d, b, &g, s.cache_bits);
  if (r) return r;
  s.pixels = *out = hold(d, s.total, sizeof(uint32_t));
  if (!s.pixels) return MEMORY;
  size_t done = 0;
  return read_pixels(&s, b, &done);
}

static inline int tiles(int n, int bits) { return (n + (1 << bits) - 1) >> bits; }

static inline uint32_t add_pixels(uint32_t a, uint32_t b) {
  return (((a & 0xff00ff00u) + (b & 0xff00ff00u)) & 0xff00ff00u) |
         (((a & 0x00ff00ffu) + (b & 0x00ff00ffu)) & 0x00ff00ffu);
}

static Result read_transforms(qwc_vp8l *d, Bits *b) {
  d->coded_width = d->width;
  unsigned seen = 0;
  while (take(b, 1)) {
    Transform *t = &d->transform[d->transforms];
    t->type = (int)take(b, 2);
    if (past_end(b)) return SHORT;
    if (seen >> t->type & 1) return BROKEN;
    seen |= 1u << t->type;
    t->width = d->coded_width;
    Result r = FINE;
    if (t->type == PREDICT || t->type == CROSS_COLOR) {
      t->bits = 2 + (int)take(b, 3);
      t->columns = tiles(t->width, t->bits);
      r = read_image(d, b, t->columns, tiles(d->height, t->bits), &t->data);
      if (t->type == PREDICT) d->info.transform_bits = t->bits;
      else d->info.cross_color_bits = t->bits;
    } else if (t->type == PALETTE) {
      const int colors = 1 + (int)take(b, 8);
      uint32_t *list;
      r = read_image(d, b, colors, 1, &list);
      if (r) return r;
      /* Indices past the end select transparent black. */
      t->data = hold(d, 256, sizeof(uint32_t));
      if (!t->data) return MEMORY;
      uint32_t color = 0;
      for (int i = 0; i < colors; ++i) t->data[i] = color = add_pixels(color, list[i]);
      t->packed = colors > 16 ? 0 : colors > 4 ? 1 : colors > 2 ? 2 : 3;
      d->coded_width = tiles(t->width, t->packed);
      d->info.palette_size = colors;
    }
    if (r) return r;
    ++d->transforms;
  }
  d->info.features = (int)seen;
  return past_end(b) ? SHORT : FINE;
}

static Result read_headers(qwc_vp8l *d, Bits *b) {
  b->at = 40; /* signature and dimensions, checked by qwc_parse() */
  Result r = read_transforms(d, b);
  if (r) return r;
  if (take(b, 1)) {
    d->cache_bits = (int)take(b, 4);
    if (d->cache_bits < 1 || d->cache_bits > 11) return past_end(b) ? SHORT : BROKEN;
    d->cache = hold(d, (size_t)1 << d->cache_bits, sizeof(uint32_t));
    if (!d->cache) return MEMORY;
  }
  int groups = 1;
  if (take(b, 1)) {
    d->map_bits = 2 + (int)take(b, 3);
    d->map_columns = tiles(d->coded_width, d->map_bits);
    const int rows = tiles(d->height, d->map_bits);
    r = read_image(d, b, d->map_columns, rows, &d->map);
    if (r) return r;
    for (size_t i = 0; i < (size_t)d->map_columns * rows; ++i) {
      d->map[i] = d->map[i] >> 8 & 0xffff;
      groups = qwc_max(groups, 1 + (int)d->map[i]);
    }
  }
  if (past_end(b)) return SHORT;
  /* Every group takes at least two bits per code. */
  if ((uint64_t)groups * 10 > 8 * (uint64_t)b->size) return SHORT;
  d->groups = hold(d, groups, sizeof(Group));
  if (!d->groups) return MEMORY;
  for (int i = 0; i < groups; ++i) {
    r = read_group(d, b, d->groups + i, d->cache_bits);
    if (r) return r;
  }
  d->info.histogram_bits = d->map_bits;
  d->info.cache_bits = d->cache_bits;
  d->info.header_size = (size_t)((b->at + 7) >> 3);
  d->pixels = hold(d, (size_t)d->coded_width * d->height, sizeof(uint32_t));
  for (int i = 0; i < 2; ++i) d->row[i] = hold(d, (size_t)d->width + 1, sizeof(uint32_t));
  d->upper = hold(d, (size_t)d->width + 1, sizeof(uint32_t));
  return d->pixels && d->row[0] && d->row[1] && d->upper ? FINE : MEMORY;
}

/* ---- Inverse transforms ---- */

static inline uint32_t average(uint32_t a, uint32_t b) {
  return (a & b) + (((a ^ b) & 0xfefefefeu) >> 1);
}

static inline int part(uint32_t p, int shift) { return p >> shift & 0xff; }

static uint32_t choose(uint32_t l, uint32_t t, uint32_t tl) {
  int toward_left = 0, toward_top = 0;
  for (int i = 0; i < 32; i += 8) {
    toward_left += abs(part(t, i) - part(tl, i));
    toward_top += abs(part(l, i) - part(tl, i));
  }
  return toward_left < toward_top ? l : t;
}

static uint32_t gradient(uint32_t l, uint32_t t, uint32_t tl) {
  uint32_t p = 0;
  for (int i = 0; i < 32; i += 8)
    p |= (uint32_t)qwc_clamp(part(l, i) + part(t, i) - part(tl, i), 0, 255) << i;
  return p;
}

static uint32_t half_gradient(uint32_t a, uint32_t b) {
  uint32_t p = 0;
  for (int i = 0; i < 32; i += 8)
    p |= (uint32_t)qwc_clamp(part(a, i) + (part(a, i) - part(b, i)) / 2, 0, 255) << i;
  return p;
}

static uint32_t predict(unsigned mode, uint32_t l, const uint32_t *top) {
  const uint32_t t = top[0], tl = top[-1], tr = top[1];
  switch (mode) {
    case 1: return l;
    case 2: return t;
    case 3: return tr;
    case 4: return tl;
    case 5: return average(average(l, tr), t);
    case 6: return average(l, tl);
    case 7: return average(l, t);
    case 8: return average(tl, t);
    case 9: return average(t, tr);
    case 10: return average(average(l, tl), average(t, tr));
    case 11: return choose(l, t, tl);
    case 12: return gradient(l, t, tl);
    case 13: return half_gradient(average(l, t), tl);
    default: return 0xff000000u;
  }
}

static void undo_predict(const Transform *t, int y, uint32_t *upper, uint32_t *p) {
  const int w = t->width;
  if (!y) {
    p[0] = add_pixels(p[0], 0xff000000u);
    for (int x = 1; x < w; ++x) p[x] = add_pixels(p[x], p[x - 1]);
  } else {
    const uint32_t *modes = t->data + (size_t)(y >> t->bits) * t->columns;
    p[0] = add_pixels(p[0], upper[0]);
    upper[w] = p[0]; /* the upper right neighbour of the last pixel */
    for (int x = 1; x < w; ++x)
      p[x] = add_pixels(p[x], predict(modes[x >> t->bits] >> 8 & 15, p[x - 1], upper + x));
  }
  memcpy(upper, p, (size_t)w * sizeof(*p));
}

static inline int color_delta(int8_t factor, int8_t color) { return factor * color >> 5; }

static void undo_cross_color(const Transform *t, int y, uint32_t *p) {
  const uint32_t *factors = t->data + (size_t)(y >> t->bits) * t->columns;
  for (int x = 0; x < t->width; ++x) {
    const uint32_t f = factors[x >> t->bits], v = p[x];
    const int8_t green = (int8_t)(v >> 8);
    const int red = (int)(v >> 16) + color_delta((int8_t)f, green);
    const int blue = (int)v + color_delta((int8_t)(f >> 8), green) +
                     color_delta((int8_t)(f >> 16), (int8_t)red);
    p[x] = (v & 0xff00ff00u) | (uint32_t)(red & 0xff) << 16 | (uint32_t)(blue & 0xff);
  }
}

static void undo_palette(const Transform *t, const uint32_t *in, uint32_t *out) {
  const int bits = 8 >> t->packed, mask = (1 << t->packed) - 1;
  for (int x = 0; x < t->width; ++x) {
    const unsigned index = part(in[x >> t->packed], 8) >> (x & mask) * bits;
    out[x] = t->data[index & ((1u << bits) - 1)];
  }
}

static const uint32_t *undo_row(qwc_vp8l *d, int y) {
  uint32_t *p = d->row[0], *other = d->row[1];
  memcpy(p, d->pixels + (size_t)y * d->coded_width, (size_t)d->coded_width * sizeof(*p));
  for (int i = d->transforms; i--;) {
    const Transform *t = &d->transform[i];
    if (t->type == PREDICT) {
      undo_predict(t, y, d->upper, p);
    } else if (t->type == CROSS_COLOR) {
      undo_cross_color(t, y, p);
    } else if (t->type == ADD_GREEN) {
      for (int x = 0; x < t->width; ++x) p[x] = add_pixels(p[x], (p[x] >> 8 & 0xff) * 0x10001u);
    } else {
      undo_palette(t, p, other);
      uint32_t *swap = p;
      p = other;
      other = swap;
    }
  }
  return p;
}

VP8StatusCode qwc_vp8l_feed(qwc_vp8l *d, const uint8_t *image, size_t size, size_t available,
                            qwc_row_fn *row, void *context) {
  Bits b = {image, available, d->at};
  const int whole = available >= size;
  if (!d->ready) {
    /* Headers cannot be resumed. Wait for some more data between attempts to
     * keep the total work proportional to the size of the file. Retry on
     * the final word since the cropped output may already be complete. */
    if (!whole && size - available > 4 && available < d->tried + d->tried / 4)
      return VP8_STATUS_SUSPENDED;
    d->tried = available;
    const Result r = read_headers(d, &b);
    if (r) {
      const int width = d->width, height = d->height;
      const size_t tried = d->tried;
      release(d);
      *d = (qwc_vp8l){.width = width, .height = height, .tried = tried};
      if (r == MEMORY) return VP8_STATUS_OUT_OF_MEMORY;
      return r == SHORT && !whole ? VP8_STATUS_SUSPENDED : VP8_STATUS_BITSTREAM_ERROR;
    }
    d->ready = 1;
  }
  const Stream s = {.groups = d->groups, .map = d->map, .map_bits = d->map_bits,
                    .map_columns = d->map_columns, .width = d->coded_width,
                    .cache_bits = d->cache_bits, .cache = d->cache, .pixels = d->pixels,
                    .total = (size_t)d->coded_width * d->height};
  const Result r = read_pixels(&s, &b, &d->done);
  d->at = b.at;
  for (const int end = (int)(d->done / d->coded_width); d->rows < end; ++d->rows) {
    const uint32_t *pixels = undo_row(d, d->rows);
    if (row) row(context, d->rows, pixels);
  }
  if (r == FINE) return VP8_STATUS_OK;
  return r == SHORT && !whole ? VP8_STATUS_SUSPENDED : VP8_STATUS_BITSTREAM_ERROR;
}
