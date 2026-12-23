/* SPDX-License-Identifier: Apache-2.0 */
/* Short runs, row matches and substring search for sparse images. */
#ifndef QUICKWEBP_WRITE_SEARCH_H
#define QUICKWEBP_WRITE_SEARCH_H

/* The first 120 of the 20-bit distance codes describe nearby pixels. */
enum { MAX_COPY_DISTANCE = (1 << 20) - 120 };

/* Common members of the neighbourhood in RFC 9649, figure 20. */
static inline unsigned near_code(int d, int width) {
  if (d == width) return 1;
  if (d == 1) return 2;
  if (d == width + 1) return 3;
  if (d == width - 1) return 4;
  if (d == 2 * width) return 5;
  if (d == 2) return 6;
  if (d == 2 * width + 1) return 7;
  if (d == 2 * width - 1) return 8;
  if (d == width + 2) return 9;
  if (d == width - 2) return 10;
  if (d == 2 * width + 2) return 11;
  if (d == 2 * width - 2) return 12;
  if (d == 3 * width) return 13;
  if (d == 3) return 14;
  if (d == 4 * width) return 23;
  if (d == 4) return 24;
  if (d == 5 * width) return 35;
  if (d == 5) return 40;
  if (d == 6 * width) return 55;
  if (d == 6) return 56;
  if (d == 7 * width) return 73;
  if (d == 7) return 74;
  if (d == 8) return 97;
  return (unsigned)d + 120;
}

#ifndef QUICKWEBP_NO_LOSSLESS
static inline unsigned signature(const uint32_t *p, int bits) {
  uint32_t key = p[0] * 197u + p[1] * 17u + p[2];
  return (key * 0x9e3779b9u) >> (32 - bits);
}

static inline unsigned cache_slot(uint32_t x, int bits) {
  uint32_t argb = ((x & 255) << 16) | (x & 0xff00ff00u) | ((x >> 16) & 255);
  return (argb * 0x1e35a7bdu) >> (32 - bits);
}

static inline void cache_literal(Strip *st, const uint32_t *p, int i, uint32_t *h,
                                 int green_only, int *cache, int cache_bits) {
  if (cache_bits) {
    unsigned id = cache_slot(p[i], cache_bits);
    int prior = cache[id];
    cache[id] = i + 1;
    if (prior && p[prior - 1] == p[i]) {
      *st->cursor++ = (Command){i, id << 12};
      h[CACHE + id]++;
      return;
    }
  }
  count_pixel(h, p[i], !green_only, !green_only);
}

WRITE_INLINE void sparse(Strip *st, const uint32_t *p, int width, int floor, int *slots,
                         int bits, int green_only, const Layout *fmt) {
  uint32_t *h = st->hist;
  int cache[2048];
  int cache_bits = fmt ? fmt->cache_bits : 0;
  if (cache_bits) memset(cache, 0, sizeof(*cache) << cache_bits);
  int limit = st->start;
  if (slots) memset(slots, -1, sizeof(*slots) << bits);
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
      cache_literal(st, p, i++, h, green_only, cache, cache_bits);
      continue;
    }
    int available = qw_min(st->end - i, 4096);
    int d = 0, len = 2;
    if (i > floor && p[i] == p[i - 1] && p[i] == p[i + 1] && p[i] == p[i + 2]) {
      len = repeat_length(p + i, p + i - 1, available);
      d = 1;
    }
    if (i - width >= floor && len < available && p[i] == p[i - width] &&
        p[i + len] == p[i + len - width]) {
      int n = repeat_length(p + i, p + i - width, available);
      if (n > len) len = n, d = width;
    }
    if (slots) {
      unsigned index = signature(p + i, bits);
      int prev = slots[index];
      slots[index] = i;
      if (prev >= 0 && i - prev <= MAX_COPY_DISTANCE && i - prev != d && len < available &&
          p[i] == p[prev] && p[i + len] == p[prev + len]) {
        int n = repeat_length(p + i, p + prev, available);
        if (n > len) {
          unsigned code = near_code(i - prev, width);
          int penalty = code < 121 ? 0 : (green_only ? 2 : 1);
          if (n > len + penalty) len = n, d = i - prev;
        }
      }
    }
    if (!d) {
      cache_literal(st, p, i++, h, green_only, cache, cache_bits);
    } else {
      copy_pixels(st, h, i, len, near_code(d, width));
      if (cache_bits) {
        /* For an overlapping copy the final period overwrites all
         * earlier insertions into the colour cache. */
        for (int j = i + qw_max(0, len - d); j < i + len; j++)
          cache[cache_slot(p[j], cache_bits)] = j + 1;
      }
      i += len;
      if (slots && i + 1 < st->end) {
        slots[signature(p + i - 2, bits)] = i - 2;
        slots[signature(p + i - 1, bits)] = i - 1;
      }
    }
  }
}

#endif /* QUICKWEBP_NO_LOSSLESS */
#endif
