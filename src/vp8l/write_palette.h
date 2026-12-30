/* SPDX-License-Identifier: Apache-2.0 */
/* Solid colours and packed palette indices (RFC 9649, section 3.5.4). */
#ifndef QUICKWEBP_WRITE_PALETTE_H
#define QUICKWEBP_WRITE_PALETTE_H
#include "write_stream.h"

#ifndef QUICKWEBP_NO_LOSSLESS
static int one_colour(const uint8_t *rgba, int width, int height, size_t stride,
                      uint32_t pixel) {
  if (read_pixel(rgba + (size_t)(height - 1) * stride + 4 * (width - 1)) != pixel ||
      read_pixel(rgba + (size_t)(height / 2) * stride + 4 * (width / 2)) != pixel)
    return 0;
  uint8x16_t colour = vreinterpretq_u8_u32(vdupq_n_u32(pixel));
  for (int y = 0; y < height; y++) {
    const uint8_t *p = rgba + (size_t)y * stride;
    uint8x16_t diff = vdupq_n_u8(0);
    int x = 0;
    for (; x + 4 <= width; x += 4)
      diff = vorrq_u8(diff, veorq_u8(vld1q_u8(p + 4 * x), colour));
    if (vmaxvq_u8(diff)) return 0;
    for (; x < width; x++)
      if (read_pixel(p + 4 * x) != pixel) return 0;
  }
  return 1;
}

#endif

static uint8_t *solid(qw_workspace *mem, int w, int h, uint32_t x, int mask, size_t *size) {
  /* All five trees are singletons. No body bits are necessary. */
  uint8_t header[16];
  Sink s = {header, 0, 0, NULL};
  put(&s, 0, 3);
  static const int shift[4] = {8, 0, 16, 24};
  for (int i = 0; i < 4; i++) {
    int value = (x >> shift[i]) & 255;
    put(&s, value > 1 ? 5 : 1, 3);
    put(&s, value, value > 1 ? 8 : 1);
  }
  put(&s, 1, 4);
  size_t n = (bit_position(&s, header) + 7) >> 3;
  memcpy(s.dst, &s.bits, n);
  size_t total = mask ? n + 1 : (26 + n) & ~(size_t)1;
  if (mask && n >= (size_t)w * h) return NULL;
  uint8_t *file = mask ? malloc(total) : qw_output(mem, total);
  if (!file) return NULL;
  if (mask) file[0] = 1;
#ifndef QUICKWEBP_NO_LOSSLESS
  else {
    riff(file, total, n + 5, w, h, (x >> 24) != 255);
    file[total - 1] = 0;
  }
#endif
  memcpy(file + (mask ? 1 : 25), header, n);
  *size = total;
  return file;
}

#ifndef QUICKWEBP_NO_LOSSLESS
enum { PALETTE_BITS = 12, PALETTE_SLOTS = 1 << PALETTE_BITS };
typedef struct {
  uint32_t colours[256];
  uint32_t keys[PALETTE_SLOTS];
  uint16_t index[PALETTE_SLOTS];
  uint32_t repeated[(QW_MAX_DIMENSION + 31) / 32];
  int size, bits, dense;
} Palette;

static inline unsigned colour_hash(uint32_t pixel) {
  return (pixel * 0x9e3779b9u) >> (32 - PALETTE_BITS);
}

static inline unsigned colour_slot(const Palette *pal, uint32_t pixel) {
  unsigned slot = colour_hash(pixel);
  while (pal->keys[slot] != pixel && pal->index[slot])
    slot = (slot + 1) & (PALETTE_SLOTS - 1);
  return slot;
}

/* Place colours of similar brightness close together. This reduces both
 * palette deltas and spatial residuals in photographic indexed images. */
static void sort_palette(Palette *pal) {
  uint16_t prefix[256] = {0};
  uint8_t keys[256];
  uint32_t sorted[256];
  for (int i = 0; i < pal->size; i++) {
    uint32_t c = pal->colours[i];
    keys[i] = (uint8_t)(((c & 255) + ((c >> 8) & 255) + ((c >> 16) & 255)) / 3);
    prefix[keys[i]]++;
  }
  int total = 0;
  for (int i = 0; i < 256; i++) {
    int n = prefix[i];
    prefix[i] = (uint16_t)total;
    total += n;
  }
  for (int i = 0; i < pal->size; i++) sorted[prefix[keys[i]]++] = pal->colours[i];
  for (int i = 0; i < pal->size; i++) {
    pal->colours[i] = sorted[i];
    pal->index[colour_slot(pal, sorted[i])] = (uint16_t)(i + 1);
  }
}

static int enumerate(Palette *pal, const uint8_t *rgba, int w, int h, size_t stride) {
  memset(pal, 0, sizeof(*pal));
  uint32_t previous = ~read_pixel(rgba);
  int grey = 1, changes = 0, within = 0;
  for (int y = 0; y < h; y++) {
    const uint8_t *p = rgba + y * stride;
    /* Repeated rows need no hash lookups. Keep the transition count,
     * including the edge between rows, for the dense palette decision. */
    int edge = read_pixel(p) != previous;
    if (y && read_pixel(p + 4 * (w / 2)) == read_pixel(p - stride + 4 * (w / 2)) &&
        !memcmp(p, p - stride, 4u * w)) {
      pal->repeated[y >> 5] |= 1u << (y & 31);
      changes += within + edge;
      continue;
    }
    int start = changes + edge;
    for (int x = 0; x < w; x++) {
      uint32_t value = read_pixel(p + 4 * x);
      changes += value != previous;
      previous = value;
      int i = colour_slot(pal, value);
      if (!pal->index[i]) {
        if (pal->size == 256) return 0;
        pal->keys[i] = value;
        pal->colours[pal->size] = value;
        pal->index[i] = (uint16_t)++pal->size;
        grey &= ((value & 255) * 0x10101u + 0xff000000u) == value;
      }
    }
    within = changes - start;
  }
  /* Greys already have one varying channel after subtracting green. */
  if (grey && pal->size > 16) return 0;
  /* Large indexed images can amortize regional prefix tables. For a
   * smaller image with few runs, predict the sorted indices directly. */
  pal->dense = w * h < 131072 && pal->size > 64 && changes * 5 > w * h * 3;
  if (pal->size > 16) sort_palette(pal);
  pal->bits = pal->size <= 2 ? 1 : pal->size <= 4 ? 2 : pal->size <= 16 ? 4 : 8;
  return 1;
}

static void pack(const Palette *pal, const uint8_t *rgba, int w, size_t stride, int first,
                 int last, uint32_t *p) {
  int bits = pal->bits;
  /* Every colour is known to be present. With one index per pixel
   * we can look it up directly without accumulating indices across pixels. */
  if (bits == 8) {
    for (int y = first; y < last; y++) {
      const uint8_t *line = rgba + y * stride;
      if (y > first && (pal->repeated[y >> 5] & (1u << (y & 31)))) {
        memcpy(p, p - w, 4u * w);
        p += w;
        continue;
      }
      for (int x = 0; x < w; x++) {
        uint32_t v = read_pixel(line + 4 * x);
        unsigned slot = colour_hash(v);
        while (pal->keys[slot] != v) slot = (slot + 1) & (PALETTE_SLOTS - 1);
        unsigned code = pal->index[slot] - 1u;
        *p++ = code << 8;
      }
    }
    return;
  }
  uint32_t prev = ~read_pixel(rgba + first * stride);
  unsigned code = 0;
  for (int y = first; y < last; y++) {
    const uint8_t *line = rgba + y * stride;
    if (y > first && (pal->repeated[y >> 5] & (1u << (y & 31)))) {
      int pitch = (w * bits + 7) >> 3;
      memcpy(p, p - pitch, 4u * pitch);
      p += pitch;
      continue;
    }
    unsigned byte = 0;
    int shift = 0;
    for (int x = 0; x < w; x++) {
      uint32_t pixel = read_pixel(line + 4 * x);
      if (pixel != prev) {
        code = pal->index[colour_slot(pal, pixel)] - 1u;
        prev = pixel;
      }
      byte |= code << shift;
      shift += bits;
      if (shift == 8) {
        *p++ = byte << 8;
        byte = 0;
        shift = 0;
      }
    }
    if (shift) *p++ = byte << 8;
  }
}

/* Work backward so the original left and upper neighbours remain live.
 * A strip's first row reads its upper neighbours from the source. */
static void predict_indices(const Palette *pal, const uint8_t *rgba, size_t stride,
                            uint32_t *p, int w, int first, int last) {
  for (int y = last - 1; y > first; y--) {
    uint32_t *row = p + y * w;
    int x = w;
    while (x >= 5) {
      x -= 4;
      uint32x4_t c = vld1q_u32(row + x);
      uint32x4_t l = vld1q_u32(row + x - 1);
      uint32x4_t u = vld1q_u32(row + x - w);
      uint32x4_t d = vld1q_u32(row + x - w - 1);
      uint32x4_t left = vcgtq_u32(vabdq_u32(l, d), vabdq_u32(u, d));
      uint32x4_t v = vsubq_u32(c, vbslq_u32(left, l, u));
      vst1q_u32(row + x, vandq_u32(v, vdupq_n_u32(0xff00u)));
    }
    while (--x > 0) {
      int l = row[x - 1], u = row[x - w], d = row[x - w - 1];
      row[x] = (row[x] - (abs(l - d) > abs(u - d) ? l : u)) & 0xff00u;
    }
    row[0] = (row[0] - row[-w]) & 0xff00u;
  }
  uint32_t *row = p + first * w;
  if (first == 0) {
    for (int x = w - 1; x > 0; x--) row[x] = (row[x] - row[x - 1]) & 0xff00u;
  } else {
    const uint8_t *top = rgba + (first - 1) * stride;
    int u = (pal->index[colour_slot(pal, read_pixel(top + 4 * w - 4))] - 1) << 8;
    for (int x = w - 1; x > 0; x--) {
      int l = row[x - 1];
      int d = (pal->index[colour_slot(pal, read_pixel(top + 4 * x - 4))] - 1) << 8;
      row[x] = (row[x] - (abs(l - d) > abs(u - d) ? l : u)) & 0xff00u;
      u = d;
    }
    row[0] = (row[0] - u) & 0xff00u;
  }
}

static void set_palette(Layout *fmt, const Palette *pal) {
  fmt->entries = pal->size;
  fmt->palette = pal->colours;
  for (int i = 0; i < pal->size; i++) fmt->transparency |= (pal->colours[i] >> 24) != 255;
}

#endif

#endif
