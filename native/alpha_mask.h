/* Copyright 2026 Anlatan Inc.
 * Adapted for QuickWebP. SPDX-License-Identifier: Apache-2.0
 *
 * In a VP8L-compressed ALPH chunk only the reconstructed green byte is
 * visible. With no color cache, LZ77 copies commute with a byte lookup.
 * Decode directly to the final mask when green is independent. A packed
 * palette instead expands in place, backwards, after all copies finish.
 */

static inline void mask_copy(uint8_t* d, size_t distance, size_t length) {
  if (distance == 1) {
    memset(d, d[-1], length);
  } else if (distance >= length) {
    memcpy(d, d - distance, length);
  } else {
    while (length > distance) {
      memcpy(d, d - distance, distance);
      d += distance;
      length -= distance;
      distance *= 2;
    }
    memcpy(d, d - distance, length);
  }
}

static inline __attribute__((always_inline)) int mask_run(
    const group* g, bitreader* b, uint8_t* dst, size_t* pos, size_t end,
    size_t n, int width, const uint8_t* colors) {
  size_t p = *pos;
  uint32_t single;
  if (single_literal(g, &single)) {
    memset(dst + p, colors[(single >> 8) & 255], end - p);
    *pos = end;
    return 1;
  }
  br_refill(b);
  while (p < end) {
    const uint32_t e = g->pair_tab ? g->pair_tab[b->buf & g->pair_mask] : 0;
    br_refill(b);
    size_t length, distance;
    if (e & GREEN_LITERAL) {
      dst[p++] = colors[(e >> 8) & 255];
      if (p < end) {
        dst[p] = colors[(e >> 16) & 255];
        p += (e >> 6) & 1;
        br_skip(b, e & 63);
      } else {
        br_skip(b, e >> 24);
      }
      continue;
    }
    if (e & GREEN_MATCH) {
      length = ((e >> 8) & 4095) + 1;
      distance = plane_code_to_distance(width, (e >> 20) & 2047);
      br_skip(b, e & 63);
    } else {
      int symbol;
      if (e & PAIR_GREEN) {
        symbol = (e >> 8) & 4095;
        br_skip(b, e & 63);
      } else {
        symbol = read_sym(g->tab[GREEN], g->mask[GREEN],
                          g->codes[GREEN].root_bits, b);
      }
      if (symbol < NUM_LITERALS) {
        dst[p++] = colors[symbol];
        continue;
      }
      if (symbol >= GREEN_ALPHABET) return 0;
      length = prefix_value(b, symbol - NUM_LITERALS);
      br_refill(b);
      int dist =
          read_sym(g->tab[DIST], g->mask[DIST], g->codes[DIST].root_bits, b);
      distance = plane_code_to_distance(width, prefix_value(b, dist));
      br_refill(b);
    }
    if (distance > p || length > n - p) return 0;
    mask_copy(dst + p, distance, length);
    p += length;
  }
  *pos = p;
  return !br_overrun(b);
}

static inline __attribute__((always_inline)) void expand_mask(
    uint8_t* dst, const uint32_t* palette, int w, int h, int pitch, int bits) {
  uint8_t values[256 * 8];
  const unsigned count = 1u << bits;
  for (unsigned i = 0; i < 256 * count; i++)
    values[i] = (uint8_t)(palette[i] >> 8);
  for (int y = h - 1; y >= 0; --y) {
    uint8_t* row = dst + y * w;
    const uint8_t* src = dst + y * pitch;
    int x = w >> bits;
    if (w & (count - 1))
      memcpy(row + x * count, values + src[x] * count, w & (count - 1));
    while (x > 0) {
      --x;
      memcpy(row + x * count, values + src[x] * count, count);
    }
  }
}

// Return -1 if the general path is needed, 0 on error, 1 on success.
static int mask_pixels(state* st, int w, int h, int groups,
                       const uint64_t* pixels) {
  const transform* t = st->num_transforms ? st->transforms : NULL;
  if (t && (st->num_transforms != 1 || t->type != COLOR_INDEXING_TRANSFORM))
    return -1;
  for (int i = 0; i < groups; i++)
    if (pixels[i] && !st->dec->groups[i].green_only) return -1;
  const int pack = t ? t->bits : 0;
  uint8_t colors[256];
  for (int i = 0; i < 256; i++)
    colors[i] = (t && !pack) ? (uint8_t)(t->data[i] >> 8) : (uint8_t)i;
  uint8_t* dst = st->rgba;
  size_t p = 0;
  const size_t n = (size_t)w * h;
  bitreader b = st->br;
  if (st->meta == NULL) {
    if (!mask_run(st->dec->groups, &b, dst, &p, n, n, w, colors)) return 0;
  } else {
    const int bits = st->meta_bits, tiles = st->meta_xsize;
    for (int y = 0; y < h; y++) {
      const uint32_t* ids = st->meta + (size_t)(y >> bits) * tiles;
      const size_t start = (size_t)y * w, finish = start + w;
      while (p < finish) {
        int tile = (int)(p - start) >> bits;
        const uint32_t id = ids[tile];
        while (++tile < tiles && ids[tile] == id) {
        }
        const size_t end = tile == tiles ? finish : start + (tile << bits);
        if (!mask_run(st->dec->groups + id, &b, dst, &p, end, n, w, colors))
          return 0;
      }
    }
  }
  if (pack == 1) expand_mask(dst, t->data, st->width, h, w, 1);
  if (pack == 2) expand_mask(dst, t->data, st->width, h, w, 2);
  if (pack == 3) expand_mask(dst, t->data, st->width, h, w, 3);
  return !br_overrun(&b);
}
