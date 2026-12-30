/* SPDX-License-Identifier: Apache-2.0 */
/* End-to-end tests for lossless frame and headerless alpha writers. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/frame.h"

static uint32_t little32(const uint8_t *p) {
  return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint32_t noise(uint32_t *state) {
  *state = *state * 1664525u + 1013904223u;
  return *state;
}

/* Return RGBA in byte order. Positive kinds give a palette cardinality. */
static void fill(uint8_t *rgba, int width, int height, int kind) {
  uint32_t state = 0x7d3a18u;
  for (int y = 0; y < height; y++) {
    for (int x = 0; x < width; x++, rgba += 4) {
      uint32_t value = noise(&state);
      if (kind > 0) {
        unsigned i = (value >> 12) % (unsigned)kind;
        rgba[0] = (uint8_t)(i * 19);
        rgba[1] = (uint8_t)(i * 5);
        rgba[2] = (uint8_t)(i ^ (i >> 8));
        rgba[3] = i % 3 ? 255 : 0;
      } else if (kind == 0) {
        memcpy(rgba, &value, 4);
      } else if (kind == -1) {
        rgba[0] = rgba[1] = rgba[2] = (uint8_t)(value >> 24);
        rgba[3] = 255;
      } else if (kind == -2) {
        /* Long duplicate rows separated by a sparse diagonal trace. */
        rgba[0] = x == y ? 0 : (uint8_t)(x / 7);
        rgba[1] = (uint8_t)(x / 11);
        rgba[2] = (uint8_t)x;
        rgba[3] = y % 23 ? 0 : (uint8_t)(x % 97);
      } else if (kind == -4) {
        /* The small prediction errors form long, repeating sequences. */
        rgba[0] = (uint8_t)(x / 4);
        rgba[1] = (uint8_t)(y / 4);
        rgba[2] = (uint8_t)((x + y) / 4);
        rgba[3] = 255;
      } else if (kind == -5) {
        /* A grid of sharp edges over two shallow gradients. */
        rgba[0] = (uint8_t)(((x / 3 + y / 3) & 1) * 127);
        rgba[1] = (uint8_t)(x / 5);
        rgba[2] = (uint8_t)(y / 5);
        rgba[3] = 255;
      } else if (kind == -6) {
        /* Dense tiles alternate between opaque and mixed alpha, with
         * blank margins long enough to cross the 4096-pixel copy limit. */
        if (y % 80 >= 48) {
          memset(rgba, 0, 4);
        } else {
          rgba[0] = (uint8_t)(value >> 24);
          rgba[1] = (uint8_t)(x / 8);
          rgba[2] = (uint8_t)(value >> 16);
          rgba[3] = x & 32 ? 255 : (uint8_t)(x + y);
        }
      } else if (kind == -7) {
        /* Runs step across the path window just before, at and just
         * after its wrap point. Offset each group from the row start. */
        int i = y * width + x;
        int k = i / 12288 * 3 + (i % 12288 >= 4095) + (i % 12288 >= 8191);
        rgba[0] = (uint8_t)(k * 19);
        rgba[1] = (uint8_t)(k * 7);
        rgba[2] = (uint8_t)k;
        rgba[3] = k % 5 ? 255 : 0;
      } else {
        /* Correlated channels plus short, repeated prediction errors. */
        int v = (x ^ y) / 3 + (int)(value >> 29);
        rgba[0] = (uint8_t)v;
        rgba[1] = (uint8_t)(v + (x & y & 7));
        rgba[2] = (uint8_t)(v + (x / 8 & 15));
        rgba[3] = 255;
      }
    }
  }
}

/* One exact-sized, deliberately unaligned span. The callback must stay
 * on the caller's thread and run only for the chosen bit stream. */
typedef struct {
  uint8_t *base;
  size_t bytes;
  int calls;
} Output;
static _Thread_local Output *caller_output;

static uint8_t *reserve(void *context, size_t bytes) {
  Output *slot = context;
  assert(caller_output == slot && bytes == slot->bytes);
  ++slot->calls;
  assert(slot->calls == 1);
  return slot->base ? slot->base + 1 : NULL;
}

static void check_frame(qw_workspace *mem, int w, int h, int kind) {
  const size_t row = (size_t)w * 4, stride = row + 13;
  uint8_t *packed = malloc(row * h);
  uint8_t *padded = malloc(1 + stride * h);
  uint8_t *decoded = malloc(stride * h);
  assert(packed && padded && decoded);
  memset(padded, 0x9d, 1 + stride * h);
  fill(packed, w, h, kind);
  int alpha = 0;
  for (int y = 0; y < h; y++) {
    memcpy(padded + 1 + y * stride, packed + y * row, row);
    for (int x = 0; x < w; x++) alpha |= packed[y * row + x * 4 + 3] != 255;
  }
  static const int levels[] = {0, 1, 2};
  size_t compact = SIZE_MAX;
  for (int j = 0; j < 3; j++) {
    size_t n = 0, m = 0;
    uint8_t *a = NULL, *b = NULL;
    assert(qw_vp8l_write(mem, 1, levels[j], packed, w, h, row, &a, &n) == QW_OK);
    if (levels[j] == 1) compact = n;
    if (levels[j] == 2) assert(n <= compact);
    if ((kind == -4 || kind == -5) && levels[j] != 0)
      assert(n < (size_t)w * h / 32);
    Output slot = {malloc(n + 2), n, 0};
    assert(slot.base);
    memset(slot.base, 0xbe, n + 2);
    mem->reserve_context = caller_output = &slot;
    mem->reserve = reserve;
    assert(qw_vp8l_write(mem, QW_MAX_WORKERS, levels[j], padded + 1, w, h, stride, &b, &m) ==
           QW_OK);
    assert(slot.calls == 1 && b == slot.base + 1);
    assert(slot.base[0] == 0xbe && slot.base[n + 1] == 0xbe);
    assert(a && b && n == m && !memcmp(a, b, n));
    free(slot.base);
    if (w == 1 || w == 133) {
      slot.base = NULL;
      slot.calls = 0;
      b = NULL;
      assert(qw_vp8l_write(mem, QW_MAX_WORKERS, levels[j], padded + 1, w, h, stride, &b,
                           &m) == QW_ERR_OUT_OF_MEMORY);
      assert(!b && slot.calls == 1 && mem->refused);
      mem->refused = 0;
    }
    mem->reserve = NULL;
    mem->reserve_context = caller_output = NULL;

    assert(n >= 26 && !(n & 1) && !memcmp(a, "RIFF", 4));
    assert(little32(a + 4) == n - 8 && !memcmp(a + 8, "WEBPVP8L", 8));
    size_t chunk = little32(a + 16);
    assert(n == 20 + chunk + (chunk & 1) && a[20] == 47);
    assert(!(chunk & 1) || a[n - 1] == 0);
    uint32_t dims = (w - 1) | ((h - 1) << 14) | (alpha << 28);
    assert(little32(a + 21) == dims);
    qw_frame frame = {.image = a + 20, .size = chunk, .width = w, .height = h, .lossless = 1};
    memset(decoded, 0x9d, stride * h);
    assert(qw_vp8l_read(mem, QW_MAX_WORKERS, &frame, decoded, stride) == QW_OK);
    assert(!memcmp(decoded, padded + 1, stride * h));
    for (int y = 0; y < h; y++)
      assert(!memcmp(packed + y * row, padded + 1 + y * stride, row));
    free(a);
  }
  free(decoded);
  free(padded);
  free(packed);
}

/* Each row has distinct padding. A single altered pixel must rule out a
 * proposed period even if it is outside the initial sample positions. */
static void check_period(qw_workspace *mem, int w, int h, int k, int kind) {
  size_t row = 4 * (size_t)w, stride = row + 7;
  uint8_t *unit = malloc(row * k);
  uint8_t *src = malloc(stride * h);
  uint8_t *dst = malloc(row * h);
  assert(unit && src && dst);
  fill(unit, w, k, kind);
  for (int y = 0; y < h; y++) {
    memcpy(src + y * stride, unit + (y % k) * row, row);
    memset(src + y * stride + row, y, stride - row);
  }
  int pitch = kind > 0 && kind <= 16 ? (w + 1) / 2 : w;
  size_t seed = (size_t)pitch * k * (kind ? 1 : 4);
  int cases = w * h < 100000 ? 2 : 1;
  for (int change = 0; change < cases; change++) {
    if (change) src[(h - 1) * stride + 1] ^= 0x80;
    size_t n = 0;
    uint8_t *data = NULL;
    assert(qw_vp8l_write(mem, QW_MAX_WORKERS, 1, src, w, h, stride, &data,
                         &n) == QW_OK);
    /* One literal period plus room for prefix tables and copy commands. */
    if (!change && pitch * k <= (1 << 20) - 120) assert(n < seed + seed / 8 + 1024);
    qw_frame frame = {
        .image = data + 20, .size = little32(data + 16), .width = w, .height = h, .lossless = 1};
    assert(qw_vp8l_read(mem, QW_MAX_WORKERS, &frame, dst, row) == QW_OK);
    for (int y = 0; y < h; y++) assert(!memcmp(src + y * stride, dst + y * row, row));
    free(data);
  }
  free(dst);
  free(src);
  free(unit);
}

#ifndef QUICKWEBP_NO_LOSSY
static void check_alpha(qw_workspace *mem) {
  enum { W = 513, H = 275, N = W * H };
  static uint8_t mask[N], original[N], decoded[N];
  uint32_t state = 66;
  for (int kind = 0; kind < 7; kind++) {
    for (int i = 0; i < N; i++) {
      int x = i % W, y = i / W;
      if (kind == 0)
        mask[i] = 77;
      else if (kind == 1)
        mask[i] = (uint8_t)(noise(&state) >> 24);
      else if (kind == 2)
        mask[i] = x + y < 176 ? (uint8_t)(x + y) : (uint8_t)((x / 7 + y / 3) & 31);
      else if (kind == 3 || kind == 4) {
        /* Binary packing must handle the final partial byte of every row
         * and reject a single nonbinary value even at the last pixel. */
        mask[i] = noise(&state) >> 31 ? 255 : 0;
        if (kind == 4 && i == N - 1) mask[i] = 254;
      } else if (kind == 5)
        mask[i] = (uint8_t)(((x + 5 * y / 7) % 31) < 3);
      else
        mask[i] = (uint8_t)(((x * 151 + (y % 7) * 67 + (y / 7) * 151 * 8) >> 1) & 63);
    }
    memcpy(original, mask, N);
    for (int s = QW_MASK_DICT; s <= QW_MASK_WHOLE; s++) {
      uint32_t n = 0, m = 0;
      uint8_t *a = qw_encode_mask(mask, W, H, 1, (qw_mask_search)s, 0, &n);
      uint8_t *b = qw_encode_mask(mask, W, H, QW_MAX_WORKERS, (qw_mask_search)s, 0, &m);
      assert(!memcmp(mask, original, N));
      if (!a) {
        assert(kind == 1 && !b);
        continue;
      }
      assert(b && n > 1 && n <= N && n == m && a[0] == 1 && !memcmp(a, b, n));
      uint32_t size = 0;
      assert(!qw_encode_mask(mask, W, H, 1, (qw_mask_search)s, n, &size) && !size);
      uint8_t *fit = qw_encode_mask(mask, W, H, 1, (qw_mask_search)s, n + 1, &size);
      assert(fit && size == n && !memcmp(fit, a, n));
      free(fit);
      if (kind == 3) assert(n < N / 7);
      assert(qw_vp8l_mask(mem, 1, a + 1, n - 1, decoded, W, H) == QW_OK);
      assert(!memcmp(mask, decoded, N));
      free(a);
      free(b);
    }
  }
}

#endif

int main(void) {
  qw_workspace mem;
  qw_workspace_init(&mem, 8 << 20);
  check_frame(&mem, 1, 1, 1);
  check_frame(&mem, 1, QW_MAX_DIMENSION, -3);
  check_frame(&mem, QW_MAX_DIMENSION, 1, 0);
  check_frame(&mem, 4099, 37, -2);
  check_frame(&mem, 779, 521, -3);
  check_frame(&mem, 513, 419, -4);
  check_frame(&mem, 513, 419, -5);
  check_frame(&mem, 512, 259, -6);
  check_frame(&mem, 4099, 65, -7);
  check_frame(&mem, 521, 281, 0);
  check_frame(&mem, 541, 293, -1);
  check_frame(&mem, 581, 219, 251);
  check_frame(&mem, 571, 239, 251);
  check_period(&mem, 67, 118, 3, 0);
  check_period(&mem, 101, 4352, 512, 0);
  check_period(&mem, 1, QW_MAX_DIMENSION, 37, 11);
  /* A long period that fits only after packing two palette indices per byte. */
  check_period(&mem, 2049, 1025, 512, 13);
  /* Exactly 4097 entropy pixels remain after the first copy and seam. */
  check_period(&mem, 4098, 2, 1, 0);
  check_period(&mem, 4097, 2, 1, 251);
  /* Last encodable distance (1048456), then one pixel too far. */
  check_period(&mem, 12632, 167, 83, 0);
  check_period(&mem, 14767, 143, 71, 0);
  static const int palette[] = {1, 2, 3, 4, 5, 16, 17, 256, 257};
  for (size_t i = 0; i < sizeof(palette) / sizeof(palette[0]); i++)
    check_frame(&mem, 133, 87, palette[i]);
#ifndef QUICKWEBP_NO_LOSSY
  check_alpha(&mem);
#endif
  qw_workspace_clear(&mem);
  puts("VP8L writer round trips and worker determinism passed");
  return 0;
}
