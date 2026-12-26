/* SPDX-License-Identifier: Apache-2.0 */
/* A compressed ALPH plane is a VP8L image without its five-byte header.
 * When only green carries information, use the destination for history. */
#ifndef QUICKWEBP_READ_MASK_H
#define QUICKWEBP_READ_MASK_H
#include "read_bytes.h"
#include "read_jump.h"
#include "read_pixels.h"

static inline void repeat_mask(uint8_t *p, unsigned dist, unsigned n, unsigned remaining) {
  const uint8_t *q = p - dist;
  if (dist >= 16 && n + 15 <= remaining) {
    /* Each full vector reads only established history, even on an
     * overlapping copy. The next command replaces any excess bytes. */
    for (unsigned j = 0; j < n; j += 16) vst1q_u8(p + j, vld1q_u8(q + j));
  } else if (dist == 1) {
    memset(p, *q, n);
  } else if (dist >= n) {
    memcpy(p, q, n);
  } else {
    for (unsigned j = 0; j < n; ++j) p[j] = q[j];
  }
}

/* The prefix table returns up to three literal bytes, or the base
 * and extra-bit positions for a copy. Bits 0..4 give the instruction
 * size excluding distance, bits 6..7 count literals. A separate table
 * resolves common offsets, including the previous pixel and row. */
enum { MASK_SLOTS = (1 << GREEN_WIDTH) + 256 };

static void mask_table(Group *g, uint32_t *table, const uint32_t *palette, int pitch) {
  g->rgb = table;
  g->mask = (1u << GREEN_WIDTH) - 1;
  for (unsigned j = 0; j < 256; ++j) {
    unsigned code = lookup(g->tree + DISTANCE, j);
    size_t bits = code & 255;
    unsigned d = qw_back_pixels(expand_number(code >> 8, j >> bits, &bits), pitch);
    table[g->mask + j + 1] = bits <= 8 ? (d << 8) | (unsigned)bits : 0;
  }
  for (unsigned j = 0; j <= g->mask; ++j) {
    unsigned used = 0, count = 0, value = 0;
    for (; count < 3; ++count) {
      unsigned code = lookup(g->tree, j >> used);
      unsigned bits = code & 255, sym = code >> 8;
      if (used + bits > GREEN_WIDTH) break;
      if (sym >= 256) {
        if (!count) {
          size_t total = bits;
          unsigned base = expand_number(sym - 256, 0, &total);
          value = (base << 12) | (bits << 8);
          used = (unsigned)total;
        }
        break;
      }
      used += bits;
      value |= (palette ? ((palette[sym] >> 8) & 255) : sym) << (8 * (count + 1));
    }
    table[j] = value | (count << 6) | used;
  }
}

static inline __attribute__((always_inline)) qw_status mask_data(
    const Bits *b, const Stream *s, uint8_t *out, const uint32_t *palette, int cached) {
  int width = s->width, size = width * s->height, i = 0;
  size_t at = b->bit;
  while (i < size) {
    int stop = size;
    const Group *g = s->groups;
    if (s->count > 1) {
      int row = i / width, col = i - row * width;
      int tile = (row >> s->scale) * s->pitch + (col >> s->scale);
      g += s->map[tile];
      int edge = ((col >> s->scale) + 1) << s->scale;
      while (edge < width && s->map[tile] == s->map[tile + 1]) {
        ++tile;
        edge += 1 << s->scale;
      }
      stop = i + qw_min(edge, width) - col;
    }
    const Code *c = g->tree;
    uint64_t word = look(b, at);
    do {
      uint64_t fresh = look(b, at);
      unsigned n, d;
      unsigned v = !cached && g->rgb && i + 4 <= stop ? g->rgb[word & g->mask] : 0;
      if (v) {
        word = fresh >> (v & 31);
        at += v & 31;
        unsigned count = (v >> 6) & 3;
        if (count) {
          uint32_t bytes = v >> 8;
          memcpy(out + i, &bytes, 4);
          i += (int)count;
          continue;
        }
        unsigned extras = fresh & ((1u << (v & 31)) - 1);
        n = (v >> 12) + (extras >> ((v >> 8) & 15));
        unsigned ref = g->rgb[g->mask + 1 + (word & 255)];
        if (ref) {
          d = ref >> 8;
          at += ref & 255;
        } else {
          d = read_distance(b, &at, c + DISTANCE, width);
        }
      } else {
        unsigned code = lookup(c, word);
        word = fresh >> (code & 255);
        at += code & 255;
        unsigned symbol = code >> 8;
        if (cached && symbol >= 280) {
          uint32_t color = s->cache[symbol - 280];
          if (color & 0xff000000u) return QW_ERR_UNSUPPORTED;
          out[i++] = (uint8_t)(color >> 8);
          if (!color) s->cache[0] = 0;
          continue;
        }
        if (symbol < 256) {
          if (cached) {
            unsigned a = lookup(c + ALPHA, word);
            at += a & 255;
            word >>= a & 255;
            if (i && (a >> 8)) return QW_ERR_UNSUPPORTED;
            remember(s, (symbol << 8) | ((a & 0xff00) << 16));
          }
          out[i++] = (uint8_t)(palette ? palette[symbol] >> 8 : symbol);
          continue;
        }
        n = expand_number(symbol - 256, word, &at);
        d = read_distance(b, &at, c + DISTANCE, width);
      }
      if (d > (unsigned)i || n > (unsigned)(size - i)) return QW_ERR_INVALID_DATA;
      if (cached && d == (unsigned)i) return QW_ERR_UNSUPPORTED;
      repeat_mask(out + i, d, n, (unsigned)(size - i));
      i += (int)n;
      /* At ten or eleven bits the 256 green-only colors hash to
       * distinct slots. Replaying a previous color changes nothing. */
      if (cached && s->cache_bits < 10)
        for (int j = i - qw_min(n, d); j < i; ++j) remember(s, out[j] << 8);
      word = look(b, at);
    } while (i < stop && at <= b->end);
    if (at > b->end) return QW_ERR_INVALID_DATA;
  }
  return QW_OK;
}

/* A fixed 8-bit alphabet is already a byte stream, apart from the
 * alignment of the first pixel and the bit order within each byte. */
static void mask_bytes(const Bits *b, uint8_t *out, int pixels) {
  const uint8_t *src = b->src + (b->bit >> 3);
  int offset = (int)(b->bit & 7), i = 0;
  for (; i + 16 < pixels; i += 16) {
    uint8x16_t a = vshlq_u8(vld1q_u8(src + i), vdupq_n_s8(-offset));
    uint8x16_t z = vshlq_u8(vld1q_u8(src + i + 1), vdupq_n_s8(8 - offset));
    vst1q_u8(out + i, vrbitq_u8(vorrq_u8(a, z)));
  }
  for (; i < pixels; ++i)
    out[i] = (uint8_t)reverse_code((uint32_t)look(b, b->bit + (size_t)i * 8), 8);
}

/* Bundled indices occupy the front of the destination. Expanding in
 * reverse keeps the unread bytes intact, even on an odd row width. */
static void expand_mask(uint8_t *out, const Transform *t, int pitch, int height) {
  int width = t->width, unit = 1 << t->scale, bits = 8 >> t->scale;
  unsigned mask = (1u << bits) - 1;
  for (int y = height - 1; y >= 0; --y) {
    for (int x = pitch - 1; x >= 0; --x) {
      if (unit == 8 && x * 8 + 8 <= width) {
        const uint8x8_t lanes = {1, 2, 4, 8, 16, 32, 64, 128};
        uint8x8_t select = vtst_u8(vdup_n_u8(out[y * pitch + x]), lanes);
        uint8x8_t a = vdup_n_u8((uint8_t)(t->values[0] >> 8));
        uint8x8_t b = vdup_n_u8((uint8_t)(t->values[1] >> 8));
        vst1_u8(out + y * width + x * 8, vbsl_u8(select, b, a));
        continue;
      }
      unsigned v = out[y * pitch + x];
      for (int j = 0; j < unit && x * unit + j < width; ++j, v >>= bits)
        out[y * width + x * unit + j] = (uint8_t)(t->values[v & mask] >> 8);
    }
  }
}

/* Mode 1 accumulates residuals modulo 256 along the row. */
static inline void mask_prefix(uint8_t *p, int n, uint8_t prior) {
  uint8x16_t zero = vdupq_n_u8(0), carry = vdupq_n_u8(prior);
  int x = 0;
  for (; x + 16 <= n; x += 16) {
    uint8x16_t v = vld1q_u8(p + x);
    v = vaddq_u8(v, vextq_u8(zero, v, 15));
    v = vaddq_u8(v, vextq_u8(zero, v, 14));
    v = vaddq_u8(v, vextq_u8(zero, v, 12));
    v = vaddq_u8(v, vextq_u8(zero, v, 8));
    v = vaddq_u8(v, carry);
    vst1q_u8(p + x, v);
    carry = vdupq_laneq_u8(v, 15);
  }
  prior = vgetq_lane_u8(carry, 0);
  for (; x < n; ++x) p[x] = prior = (uint8_t)(prior + p[x]);
}

static inline int mask_abs(int a) { return a < 0 ? -a : a; }
static inline int mask_clip(int v) { return qw_min(255, qw_max(0, v)); }

static inline void mask_run(uint8_t *row, const uint8_t *up, unsigned mode, int end) {
  if (mode == 1) {
    mask_prefix(row, end, row[-1]);
    return;
  }
  if (mode <= 4 || mode == 8 || mode == 9) {
    const uint8_t *q = up + ((mode == 3 || mode == 9) - (mode == 4 || mode == 8));
    for (int j = 0; j < end; ++j) {
      int v = mode <= 4 ? q[j] : (q[j] + up[j]) / 2;
      row[j] += (uint8_t)v;
    }
    return;
  }
  /* When left equals top-left, both Select and ClampedAddSubtractFull
   * predict the top pixel. A zero residual preserves the equality. */
  if ((mode == 11 || mode == 12) && row[-1] == up[-1]) {
    while (end >= 16) {
      uint8x16_t residuals = vld1q_u8(row);
      if (vmaxvq_u8(residuals)) break;
      vst1q_u8(row, vld1q_u8(up));
      up += 16;
      row += 16;
      end -= 16;
    }
  }
  int l = row[-1];
#define MASK_RUN(M, EXPR)                    \
  case M:                                    \
    for (int i = 0; i < end; ++i) {          \
      row[i] = (uint8_t)(row[i] + (EXPR));   \
      l = row[i];                            \
    }                                        \
    break
  switch (mode) {
    MASK_RUN(5, ((l + up[i + 1]) / 2 + up[i]) / 2);
    MASK_RUN(6, (l + up[i - 1]) / 2);
    MASK_RUN(7, (l + up[i]) / 2);
    MASK_RUN(10, ((l + up[i - 1]) / 2 + (up[i] + up[i + 1]) / 2) / 2);
    MASK_RUN(11, mask_abs(l - up[i - 1]) > mask_abs(up[i] - up[i - 1]) ? l : up[i]);
    MASK_RUN(12, mask_clip(l + up[i] - up[i - 1]));
    MASK_RUN(13, mask_clip((l + up[i]) / 2 + ((l + up[i]) / 2 - up[i - 1]) / 2));
  }
#undef MASK_RUN
}

static void mask_predict(uint8_t *p, const Transform *t, int height) {
  int w = t->width;
  mask_prefix(p, w, 0);
  for (int y = 1; y < height; ++y) {
    uint8_t *row = p + y * w;
    const uint32_t *mode = t->values + (y >> t->scale) * t->pitch;
    row[0] += row[-w];
    for (int x = 1; x < w;) {
      unsigned m = mode[x >> t->scale];
      int edge = ((x >> t->scale) + 1) << t->scale;
      while (edge < w && mode[edge >> t->scale] == m) edge += 1 << t->scale;
      int end = qw_min(w, edge);
      mask_run(row + x, row + x - w, m, end - x);
      x = end;
    }
  }
}

static qw_status read_mask(const Bits *b, qw_workspace *m, Stream *s, const View *view) {
  /* Some encoders predict the mask with one nonzero alpha residual
   * at the first pixel. Without mode 0, the other three channels are
   * constant in the restored image and cancel out of mode 11. Reject
   * any other nonzero alpha residual, including a copy of pixel zero.
   * mask_data uses a local bit position, so clearing the cache suffices
   * to restart with the general ARGB decoder. */
  if (s->cache && view->count == 1 && view->transforms->type == PREDICT) {
    const Transform *t = view->transforms;
    for (int i = 0; i < s->count; ++i) {
      const Code *c = s->groups[i].tree;
      if (c[RED].table[0] || c[BLUE].table[0]) return QW_ERR_UNSUPPORTED;
    }
    for (int j = 0; j < t->pitch * grid(s->height, t->scale); ++j)
      if (!t->values[j]) return QW_ERR_UNSUPPORTED;
    qw_status rc = mask_data(b, s, view->dst, NULL, 1);
    if (rc == QW_OK) mask_predict(view->dst, t, s->height);
    if (rc == QW_ERR_UNSUPPORTED) memset(s->cache, 0, (size_t)4 << s->cache_bits);
    return rc;
  }
  /* Cross-color and subtract-green never change the green byte.
   * With no cache, an unbundled palette can be applied to literals
   * immediately. Back-references copy their mapped values. */
  const Transform *index = NULL;
  for (int i = 0; i < view->count; ++i) {
    const Transform *t = view->transforms + i;
    if (t->type == INDEX) index = t;
    if (t->type == PREDICT) return QW_ERR_UNSUPPORTED;
  }
  if (s->cache) return QW_ERR_UNSUPPORTED;
  for (int i = 0; i < s->count; ++i) {
    const Code *c = s->groups[i].tree;
    if (c[RED].depth || c[BLUE].depth || c[ALPHA].depth) return QW_ERR_UNSUPPORTED;
  }
  const uint32_t *palette = index && !index->scale ? index->values : NULL;
  const Code *c = s->groups->tree;
  int pixels = s->width * s->height;
  if (s->count == 1 && !c[GREEN].depth) {
    unsigned v = c[GREEN].table[0] >> 8;
    if (v >= 256) return QW_ERR_INVALID_DATA;
    memset(view->dst, (uint8_t)(palette ? palette[v] >> 8 : v), pixels);
  } else if (s->count == 1 && !palette && pixels >= 1024 && byte_alphabet(c)) {
    if ((b->end - b->bit) / 8 < (size_t)pixels) return QW_ERR_INVALID_DATA;
    mask_bytes(b, view->dst, pixels);
  } else {
    /* Avoid the setup cost on short streams and keep table space
     * independent of very large group counts. */
    if (s->count <= 16 && b->end - b->bit >= (size_t)s->count * (1 << 14)) {
      s->storage = accelerator(m, (size_t)s->count * MASK_SLOTS * sizeof(uint32_t));
      if (s->storage)
        for (int j = 0; j < s->count; ++j)
          mask_table(s->groups + j, (uint32_t *)s->storage + j * MASK_SLOTS,
                     palette, s->width);
    }
    qw_status rc = mask_data(b, s, view->dst, palette, 0);
    if (rc != QW_OK) return rc;
  }
  if (index && index->scale) expand_mask(view->dst, index, s->width, s->height);
  return QW_OK;
}
#endif
