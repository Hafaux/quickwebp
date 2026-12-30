/* SPDX-License-Identifier: Apache-2.0 */
/* Short runs, row matches and substring search for sparse images. */
#ifndef QUICKWEBP_WRITE_SEARCH_H
#define QUICKWEBP_WRITE_SEARCH_H
#include "write_strip.h"

/* The first 120 of the 20-bit distance codes describe nearby pixels. */
enum { MAX_COPY_DISTANCE = (1 << 20) - 120 };

#ifndef QUICKWEBP_NO_LOSSLESS
/* A three-pixel key starts before the last two pixels of a frame of at
 * most 2^28 pixels. Its one-based position leaves four bits for checking
 * hash collisions before fetching the candidate. A vacant entry is zero. */
static inline int remember(uint32_t *slots, const uint32_t *p, int i, int bits) {
  const uint32_t mask = 0x0fffffffu;
  uint32_t key = p[i] * 197u + p[i + 1] * 17u + p[i + 2];
  key *= 0x9e3779b9u;
  unsigned index = key >> (32 - bits);
  uint32_t tag = (key << 14) & ~mask;
  uint32_t prior = slots[index];
  slots[index] = tag | (unsigned)(i + 1);
  if ((prior & ~mask) != tag) return -1;
  return (int)(prior & mask) - 1;
}

static inline unsigned cache_slot(uint32_t x, int bits) {
  /* Rotate reversed RGBA bytes back to an ARGB word for the cache. */
  const uint32_t rgba = __builtin_bswap32(x);
  const uint32_t argb = (rgba >> 8) | (rgba << 24);
  return qw_cache_slot(argb, bits);
}

/* A pixel can only hit in its own colour-cache slot. Zero always
 * hashes to slot 0, and all ones always hashes to a nonzero slot. */
static inline void clear_cache(uint32_t *cache, int bits) {
  memset(cache, 0, sizeof(*cache) << bits);
  cache[0] = 0xffffffffu;
}

/* Three symbol indices fit into the 32-bit residual buffer. Keep the
 * optional alpha symbol in a separate plane. On a cache hit every symbol
 * except the cache index points to a zero-length entry. This keeps the
 * emission loop branch-free irrespective of the cache hit rate. */
static inline void packed_one(uint32_t *p, uint32_t x, uint32_t *h, uint32_t *cache, int bits,
                              uint16_t *alpha_symbols) {
  unsigned index = cache_slot(x, bits);
  if (cache[index] == x) {
    h[CACHE + index]++;
    if (alpha_symbols) *alpha_symbols = RED + 256;
    *p = (CACHE + index) | (256u << 12) | (256u << 21);
    return;
  }
  cache[index] = x;
  count_pixel(h, x, 1, alpha_symbols != NULL);
  if (alpha_symbols) *alpha_symbols = (uint16_t)(ALPHA + (x >> 24));
  const unsigned g = GREEN + ((x >> 8) & 255);
  *p = g | ((x & 255) << 12) | (((x >> 16) & 255) << 21);
}

static inline void cache_literal(Strip *st, const uint32_t *p, int i, uint32_t *h,
                                 int green_only, uint32_t *cache, int cache_bits,
                                 uint32_t *symbols) {
  if (symbols) {
    packed_one(symbols + i, p[i], h, cache, cache_bits, NULL);
    return;
  }
  if (cache_bits) {
    unsigned id = cache_slot(p[i], cache_bits);
    uint32_t prior = cache[id];
    cache[id] = p[i];
    if (prior == p[i]) {
      if (st->cursor) *st->cursor++ = (Command){i, id << 12};
      h[CACHE + id]++;
      return;
    }
  }
  count_pixel(h, p[i], !green_only, !green_only);
}

static inline int same_pair(const uint32_t *p, const uint32_t *q) {
  uint64_t a, b;
  memcpy(&a, p, sizeof(a));
  memcpy(&b, q, sizeof(b));
  return a == b;
}

WRITE_INLINE void sparse(Strip *st, const uint32_t *p, int width, int floor, uint32_t *slots,
                         int bits, int green_only, const Layout *fmt, uint32_t *symbols) {
  uint32_t *h = st->hist;
  uint32_t cache[2048];
  int cache_bits = fmt ? fmt->cache_bits : 0;
  if (cache_bits) clear_cache(cache, cache_bits);
  int limit = st->start;
  if (slots) memset(slots, 0, sizeof(*slots) << bits);
  int i = st->start;
  while (i < st->end) {
    if (fmt && fmt->regions && i >= limit) {
      int row = i / width, col = i - row * width;
      int bx = col >> fmt->tile_bits, by = row >> fmt->tile_bits;
      int region = fmt->regions[by * fmt->columns + bx];
      h = st->hist + region * (CACHE + (cache_bits ? 1 << cache_bits : 0));
      limit = row * width + qw_min(width, (bx + 1) << fmt->tile_bits);
    }
    if (i + 2 >= st->end) {
      cache_literal(st, p, i++, h, green_only, cache, cache_bits, symbols);
      continue;
    }
    int available = qw_min(st->end - i, 4096);
    int d = 0, len = 2;
    if (i > floor && same_four(p + i - 1)) {
      len = long_run(p + i, available);
      d = 1;
    }
    if (i - width >= floor && len < available && same_pair(p + i, p + i - width) &&
        p[i + len] == p[i + len - width]) {
      int n = repeat_length(p + i, p + i - width, available);
      if (n > len) len = n, d = width;
    }
    if (slots) {
      int prev = remember(slots, p, i, bits);
      if (prev >= 0 && i - prev <= MAX_COPY_DISTANCE && i - prev != d && len < available &&
          same_pair(p + i, p + prev) && p[i + len] == p[prev + len]) {
        int n = repeat_length(p + i, p + prev, available);
        if (n > len) {
          unsigned code = qw_near_code(i - prev, width);
          int penalty = code < 121 ? 0 : (green_only ? 2 : 1);
          if (n > len + penalty) len = n, d = i - prev;
        }
      }
    }
    if (!d) {
      cache_literal(st, p, i++, h, green_only, cache, cache_bits, symbols);
    } else {
      copy_pixels(st, h, i, len, qw_near_code(d, width));
      if (cache_bits) {
        /* For an overlapping copy the final period overwrites all
         * earlier insertions into the colour cache. */
        for (int j = i + qw_max(0, len - d); j < i + len; j++)
          cache[cache_slot(p[j], cache_bits)] = p[j];
      }
      i += len;
      if (slots && i + 1 < st->end) {
        remember(slots, p, i - 2, bits);
        remember(slots, p, i - 1, bits);
      }
    }
  }
}

#endif /* QUICKWEBP_NO_LOSSLESS */
#endif
