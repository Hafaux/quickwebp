/* SPDX-License-Identifier: Apache-2.0 */
/* Handwritten bitstreams for the QuickWebP lossless reader. These tests
 * deliberately exercise syntax independent of the choices of an encoder. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/frame.h"

/* Cross multiple Select tiles with an odd width, a short final tile
 * and a nonintegral number of SIMD row bands. */
enum { W = 769, H = 257, STRIDE = 4 * W + 7 };
static uint8_t input[1 << 20], expected[STRIDE * H];
#ifndef QUICKWEBP_NO_LOSSLESS
static _Alignas(uint32_t) uint8_t actual[STRIDE * H];
#endif
#ifndef QUICKWEBP_NO_LOSSY
static uint8_t mask[W * H];
#endif
static size_t position;
static qw_frame frame;
static qw_workspace mem;

static void put(unsigned value, int bits) {
  for (int i = 0; i < bits; ++i, ++position) {
    assert(position < 8 * sizeof(input));
    input[position >> 3] |= ((value >> i) & 1) << (position & 7);
  }
  frame.size = (position + 7) >> 3;
}

static void begin(int w, int h) {
  memset(input, 0, sizeof(input));
  memset(expected, 0xd7, sizeof(expected));
  frame = (qw_frame){.image = input, .width = w, .height = h, .lossless = 1};
  position = 0;
  put(47, 8);
  put(w - 1, 14);
  put(h - 1, 14);
  put(0, 4); /* Alpha is a hint. Test nonopaque pixels with it clear. */
}

static void simple(unsigned first, int second) {
  put(1, 1);
  put(second >= 0, 1);
  put(first > 1, 1);
  put(first, first > 1 ? 8 : 1);
  if (second >= 0) put((unsigned)second, 8);
}

static void fixed(int r, int g, int b, int a) {
  simple(g, -1);
  simple(r, -1);
  simple(b, -1);
  simple(a, -1);
  simple(0, -1);
}

static uint8_t *pixel(int x, int y) { return expected + y * STRIDE + 4 * x; }

static void check(void) {
  for (int path = 0; path < 3; ++path) {
    const int workers = path ? 16 : 1;
    mem.skip_optional = path == 2;
#ifndef QUICKWEBP_NO_LOSSLESS
    memset(actual, 0xd7, sizeof(actual));
    assert(qw_vp8l_read(&mem, workers, &frame, actual, STRIDE) == QW_OK);
    assert(!memcmp(expected, actual, sizeof(actual)));
    /* A tightly packed surface can double as the residual history.
     * Exercise both aligned storage and an unaligned byte buffer. */
    const int offset = path == 2, row = 4 * frame.width;
    memset(actual, 0xc3, sizeof(actual));
    assert(qw_vp8l_read(&mem, workers, &frame, actual + offset, row) == QW_OK);
    if (offset) assert(actual[0] == 0xc3);
    for (int y = 0; y < frame.height; ++y)
      assert(!memcmp(actual + offset + y * row, pixel(0, y), row));
    assert(actual[offset + frame.height * row] == 0xc3);
#endif
#ifndef QUICKWEBP_NO_LOSSY
    memset(mask, 0xc3, sizeof(mask));
    assert(qw_vp8l_mask(&mem, workers, input + 5, frame.size - 5, mask, frame.width,
                        frame.height) == QW_OK);
    for (int y = 0; y < frame.height; ++y)
      for (int x = 0; x < frame.width; ++x)
        assert(mask[y * frame.width + x] == pixel(x, y)[1]);
#endif
    assert(mem.cached == mem.allocated);
  }
  mem.skip_optional = 0;
}

/* A full ARGB allocation would exceed this budget. A declined
 * optional lookup table must leave the required decoder operational. */
static void bounded_mask(void) {
#ifndef QUICKWEBP_NO_LOSSY
  qw_workspace small;
  qw_workspace_init(&small, 0);
  small.budget = 8192;
  memset(mask, 0x4f, sizeof(mask));
  assert(qw_vp8l_mask(&small, 3, input + 5, frame.size - 5, mask, frame.width,
                      frame.height) == QW_OK);
  assert(!small.allocated && !small.exceeded);
  for (int y = 0; y < frame.height; ++y)
    for (int x = 0; x < frame.width; ++x)
      assert(mask[y * frame.width + x] == pixel(x, y)[1]);
#endif
}

/* Restrict the workspace to less than even one eighth of an RGBA
 * image. Both raw residuals and bundled indices can use the output. */
static void bounded_rgba(size_t budget) {
#ifndef QUICKWEBP_NO_LOSSLESS
  qw_workspace small;
  qw_workspace_init(&small, 0);
  small.budget = budget;
  for (int workers = 1; workers <= 4; workers *= 4) {
    memset(actual, 0xc3, sizeof(actual));
    assert(qw_vp8l_read(&small, workers, &frame, actual, W * 4) == QW_OK);
    assert(!small.allocated && !small.exceeded);
    for (int y = 0; y < H; ++y) assert(!memcmp(actual + y * W * 4, pixel(0, y), W * 4));
    assert(actual[W * H * 4] == 0xc3);
  }
#endif
}

static void expect_error(qw_status status) {
#ifndef QUICKWEBP_NO_LOSSLESS
  assert(qw_vp8l_read(&mem, 16, &frame, actual, STRIDE) == status);
  assert(qw_vp8l_read(&mem, 1, &frame, actual, 4 * frame.width) == status);
#endif
#ifndef QUICKWEBP_NO_LOSSY
  assert(qw_vp8l_mask(&mem, 16, input + 5, frame.size - 5, mask, frame.width, frame.height) ==
         status);
#endif
  assert(mem.cached == mem.allocated);
}

static void reject(void) { expect_error(QW_ERR_INVALID_DATA); }

/* Simple four-bit prefix tree for the lengths 0 to 15. */
static void normal(const uint8_t *lengths, int n) {
  put(0, 1);
  put(15, 4);
  for (int i = 0; i < 19; ++i) put(i < 2 || i == 8 ? 0 : 4, 3);
  put(1, 1);
  put(4, 3);
  put(n - 2, 10);
  for (int i = 0; i < n; ++i)
    for (int j = 3; j >= 0; --j) put(lengths[i] >> j, 1);
}

/* Read all nineteen three-bit lengths at every bit offset. Repeat a
 * nonzero length across a zero run and reject every truncated input. */
static void packed_lengths(void) {
  unsigned offsets = 0;
  for (int extra = 0; extra < 8; ++extra) {
    begin(8, 1);
    put(0, 3);
    /* Green is 0 or 1. Vary the number of unused code lengths. */
    put(0, 1);
    put(extra, 4);
    for (int i = 0; i < 4 + extra; ++i) put(i == 3, 3);
    put(1, 1);
    put(0, 5);
    /* Red has eight three-bit codes for 138..141 and 152..155. */
    put(0, 1);
    put(15, 4);
    offsets |= 1u << (position & 7);
    for (int i = 0; i < 19; ++i) put(i < 2 || i == 8 || i == 18 ? 3 : i == 5, 3);
    put(1, 1);
    put(7, 3);
    put(4, 16);  /* Six instructions, longest limit field. */
    put(7, 3);   /* 18 */
    put(127, 7); /* 138 zeros */
    put(0, 1);   /* 3 */
    put(5, 3);   /* 16 */
    put(0, 2);   /* Repeat three times. */
    put(3, 3);   /* 17 */
    put(7, 3);   /* Ten zeros */
    put(5, 3);   /* 16 */
    put(1, 2);   /* Repeat four times. */
    put(7, 3);   /* 18 */
    put(89, 7);  /* 100 zeros */
    simple(34, -1);
    simple(255, -1);
    simple(0, -1);
    for (int i = 0; i < 8; ++i) {
      put(i, 1);
      for (int bit = 2; bit >= 0; --bit) put(i >> bit, 1);
      uint8_t rgba[] = {(uint8_t)(138 + i + (i >= 4 ? 10 : 0)), (uint8_t)(i & 1), 34, 255};
      memcpy(pixel(i, 0), rgba, 4);
    }
    check();
    while (--frame.size > 5) reject();
  }
  assert(offsets == 255);
}

static void byte_codes(void) {
  uint8_t lengths[256];
  memset(lengths, 8, sizeof(lengths));
  for (int channels = 1; channels <= 4; ++channels) {
    unsigned offsets = 0;
    for (int extra = 0; extra < 8; ++extra) {
      begin(W, H);
      put(0, 3);
      for (int c = 0; c < 4; ++c) {
        if (c < channels)
          normal(lengths, 256);
        else
          simple(21 + c, -1);
      }
      /* An unused distance tree encoded in eight different ways.
       * Each three-bit extension changes the phase of the first pixel. */
      put(0, 1);
      put(extra, 4);
      for (int j = 0; j < 4 + extra; ++j) put(j == 3, 3);
      put(1, 1);
      put(0, 5);
      offsets |= 1u << (position & 7);
      for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x)
          for (int c = 0; c < 4; ++c) {
            uint8_t v = c < channels ? 13 * x + y * 23 + 73 * c : 21 + c;
            pixel(x, y)[c < 2 ? 1 - c : c] = v;
            if (c < channels)
              for (int j = 7; j >= 0; --j) put(v >> j, 1);
          }
      check();
      --frame.size;
      reject();
    }
    assert(offsets == 255);
  }
}

static void almost_bytes(void) {
  /* Codes 0..254 each take one byte. 255, 256 and 257 escape to
   * a nine-bit literal or a ten-bit length code. */
  begin(W, H);
  put(0, 3);
  uint8_t lengths[258];
  memset(lengths, 8, 255);
  lengths[255] = 9;
  lengths[256] = lengths[257] = 10;
  normal(lengths, 258);
  simple(17, -1);
  simple(77, -1);
  simple(121, -1);
  simple(1, -1); /* Previous pixel. */
  unsigned last = 0;
  for (int i = 0; i < W * H;) {
    unsigned code = (i * 193) % 258;
    int count = 1;
    if (i + 1 == W * H && code == 257) code = 256;
    if (code < 255) {
      for (int bit = 7; bit >= 0; --bit) put(code >> bit, 1);
      last = code;
    } else if (code == 255) {
      put(255, 9);
      last = code;
    } else {
      put(511, 9);
      put(code - 256, 1);
      count = (int)code - 255;
    }
    const uint8_t v[] = {17, last, 77, 121};
    for (int k = 0; k < count; ++k, ++i) memcpy(pixel(i % W, i / W), v, 4);
  }
  check();
  --frame.size;
  reject();
}

static void green_copies(void) {
  /* Distance 1 uses a short distance code. A second, overlapping
   * copy spans several rows and takes nine extra distance bits. */
  begin(W, H);
  put(0, 3);
  uint8_t lengths[280] = {0};
  lengths[1] = lengths[80] = lengths[258] = lengths[279] = 2;
  normal(lengths, 280);
  simple(17, -1);
  simple(21, -1);
  simple(11, -1);
  simple(1, 20);
  size_t events = position;
  for (int i = 0; i < W * H;) {
    if (i == 2056 || i == 2059) {
      int far = i == 2059, n = far ? 4096 : 3, d = far ? 1100 : 1;
      put(far ? 3 : 1, 2);
      if (far) put(1023, 10);
      put(far, 1);
      if (far) put(195, 9);
      for (int j = 0; j < n; ++j, ++i)
        memcpy(pixel(i % W, i / W), pixel((i - d) % W, (i - d) / W), 4);
    } else {
      int high = i % 7 < 2;
      put(2 * high, 2);
      const uint8_t v[] = {17, high ? 80 : 1, 21, 11};
      memcpy(pixel(i % W, i / W), v, 4);
      ++i;
    }
  }
  check();
  bounded_mask();
  bounded_rgba(32768);
  --frame.size;
  reject();
  ++frame.size;
  /* The first parallel range must not publish a deferred copy that
   * points before the image, even when later ranges decode cleanly. */
  input[events >> 3] |= 1u << (events & 7);
  reject();
}

static void binary_indices(void) {
  begin(W, H);
  put(7, 3);
  put(1, 8); /* Two colors, stored as deltas. */
  put(0, 1);
  simple(0, 255);
  for (int j = 0; j < 4; ++j) simple(0, -1);
  put(2, 2);
  put(0, 3);
  simple(90, 165);
  for (int j = 0; j < 4; ++j) simple(0, -1);
  for (int y = 0; y < H; ++y) {
    for (int x = 0; x < W; ++x) {
      unsigned bit = (y + x / 8) & 1;
      if (!(x & 7)) put(bit, 1);
      uint8_t v[] = {0, ((bit ? 165 : 90) >> (x & 7) & 1) * 255, 0, 0};
      memcpy(pixel(x, y), v, 4);
    }
  }
  check();
  bounded_mask();
  bounded_rgba(32768);
}

/* Top prediction changes the green residuals that later copies need.
 * The cache forces pipelined decoding. Exercise both short history and
 * a copy from halfway across the image, including a tight budget. */
static void prediction_history(int prefix) {
  begin(W, H);
  put(1 | (3 << 3), 6); /* Predictor with 32-pixel tiles. */
  put(0, 1);
  fixed(0, 2, 0, 255);
  put(2, 2);
  put(1, 4);
  put(0, 1);
  uint8_t lengths[260] = {0};
  lengths[9] = lengths[242] = lengths[258] = lengths[259] = 2;
  normal(lengths, 260);
  for (int j = 0; j < 3; ++j) simple(0, -1);
  simple(prefix, -1);
  const int bits = prefix / 2 - 1;
  const int distance = (3 << bits) - 120;
  for (int i = 0; i < W * H;) {
    if (i >= distance && i + 3 <= W * H && !(i % 5)) {
      put(1, 2); /* Three pixels at the maximum distance for this prefix. */
      put((1 << bits) - 1, bits);
      for (int j = 0; j < 3; ++j, ++i) {
        int from = i - distance;
        pixel(i % W, i / W)[1] = pixel(from % W, from / W)[1];
      }
    } else {
      int bit = i % 11 < 4;
      put(bit << 1, 2);
      pixel(i % W, i / W)[1] = bit ? 242 : 9;
      ++i;
    }
  }
  for (int y = 0; y < H; ++y)
    for (int x = 0; x < W; ++x) {
      uint8_t *v = pixel(x, y);
      v[0] = v[2] = 0;
      v[1] += y ? pixel(x, y - 1)[1] : x ? pixel(x - 1, y)[1] : 0;
      v[3] = 255;
    }
  check();
  bounded_rgba(96 << 10);
  --frame.size;
  reject();
}

static void green_cache(int bits) {
  /* Green 1 and green 2 collide in a two-entry cache. Replaying a
   * copy of 1,2,1 must restore green 1 before the final cache hit.
   * In a 1024-entry cache these colors have distinct slots. */
  begin(7, 1);
  put(1, 6);
  put(0, 1);
  fixed(0, 1, 0, 255);
  put(2, 2);
  put(bits, 4);
  put(0, 1);
  int slot = bits == 1 ? 0 : 214;
  uint8_t lengths[495] = {0};
  lengths[1] = lengths[2] = lengths[258] = lengths[280 + slot] = 2;
  normal(lengths, 281 + slot);
  simple(0, -1);
  simple(0, -1);
  simple(0, 1);
  simple(4, -1);
  put(4, 3); /* Green 1, alpha 1. */
  put(0, 3);
  put(2, 3);
  put(5, 3); /* Length 3 at distance 2. */
  put(3, 2);
  const uint8_t green[] = {1, 2, 4, 5, 7, 8, 9};
  for (int x = 0; x < 7; ++x) {
    const uint8_t v[] = {0, green[x], 0, 0};
    memcpy(pixel(x, 0), v, 4);
  }
  check();
}

static void restart_cache(void) {
  /* A second nonzero channel at pixel 2 requires full ARGB history.
   * Cache slot 0 was previously filled with green 1, but must be
   * empty on restart for the first instruction. */
  begin(7, 1);
  put(1, 6);
  put(0, 1);
  fixed(0, 1, 0, 255);
  put(2, 2);
  put(1, 4);
  put(0, 1);
  uint8_t lengths[281] = {0};
  lengths[1] = lengths[2] = lengths[259] = lengths[280] = 2;
  normal(lengths, 281);
  simple(0, -1);
  simple(0, -1);
  simple(0, 1);
  simple(1, -1);
  put(3, 2); /* Read cold slot 0. */
  put(0, 3); /* Green 1. */
  put(6, 3); /* Green 2, alpha 1. */
  put(1, 2); /* Four copies of the previous pixel. */
  for (int x = 0; x < 7; ++x) {
    uint8_t v[] = {0, x ? 2 * x - 1 : 0, 0, x < 2 ? 255 : x - 2};
    memcpy(pixel(x, 0), v, 4);
  }
  check();
}

static void repeated_bytes(void) {
  uint8_t lengths[256];
  memset(lengths, 8, sizeof(lengths));
  begin(W, H);
  put(0, 3);
  fixed(22, 111, 87, 67);
  const uint8_t solid[] = {22, 111, 87, 67};
  for (int y = 0; y < H; ++y)
    for (int x = 0; x < W; ++x) memcpy(pixel(x, y), solid, 4);
  check();
  begin(W, H);
  put(5, 3); /* Subtract green with zero red and blue residuals. */
  put(0, 3);
  normal(lengths, 256);
  simple(0, -1);
  simple(0, -1);
  simple(149, -1);
  simple(0, -1);
  for (int y = 0; y < H; ++y)
    for (int x = 0; x < W; ++x) {
      uint8_t g = (uint8_t)(x + 31 * y);
      for (int bit = 7; bit >= 0; --bit) put(g >> bit, 1);
      memset(pixel(x, y), g, 3);
      pixel(x, y)[3] = 149;
    }
  check();
}

static void repeated_rows(void) {
  /* Empty residuals repeat the previous row in Select mode. The
   * first pixel in the image starts with the opaque black predictor. */
  begin(W, H);
  put(1, 6);
  put(0, 1);
  fixed(0, 11, 0, 255);
  put(0, 3);
  fixed(0, 0, 0, 0);
  const uint8_t black[] = {0, 0, 0, 255};
  for (int y = 0; y < H; ++y)
    for (int x = 0; x < W; ++x) memcpy(pixel(x, y), black, 4);
  check();
}

static void ordered_colors(void) {
  begin(W, H);
  put(1, 6);
  put(0, 1);
  fixed(0, 2, 0, 255); /* Top prediction. */
  put(5, 3);           /* Subtract green. */
  put(3, 3);           /* Cross color. */
  put(1, 3);
  put(0, 1);
  fixed(17, 235, 119, 255);
  put(0, 1);
  put(1, 1); /* An active color cache keeps residual history live. */
  put(2, 4);
  put(0, 1);
  for (int c = 0; c < 4; ++c) simple(39, 197);
  simple(0, -1);
  for (int y = 0; y < H; ++y) {
    for (int x = 0; x < W; ++x) {
      int v = (9 * x + (x ^ y) + 3 * y) & 15;
      put(v, 4);
      int g = v & 1 ? 197 : 39;
      int r = v & 2 ? 197 : 39;
      int b = v & 4 ? 197 : 39;
      int a = v & 8 ? 197 : 39;
      r = (r + ((119 * (int8_t)g) >> 5)) & 255;
      b += ((-21 * (int8_t)g) >> 5) + ((17 * (int8_t)r) >> 5);
      int residual[] = {r + g, g, b + g, a};
      const uint8_t black[] = {0, 0, 0, 255};
      const uint8_t *base = y ? pixel(x, y - 1) : x ? pixel(x - 1, y) : black;
      for (int c = 0; c < 4; ++c) pixel(x, y)[c] = base[c] + residual[c];
    }
  }
  check();
  frame.size /= 2;
  reject();
}

static void deep_trees(void) {
  begin(W, H);
  put(0, 3); /* No transforms, no color cache, one prefix group. */
  uint8_t lengths[16];
  for (int i = 0; i < 16; ++i) lengths[i] = i < 15 ? i + 1 : 15;
  for (int c = 0; c < 4; ++c) normal(lengths, 16);
  simple(0, -1);
  for (int y = 0; y < H; ++y) {
    for (int x = 0; x < W; ++x) {
      unsigned value = (x + 5 * y) & 15;
      memset(pixel(x, y), value, 4);
      for (int c = 0; c < 4; ++c) {
        put(0x7fff, (int)value);
        if (value < 15) put(0, 1);
      }
    }
  }
  check();
  frame.size--;
  reject();
  frame.size++;
  qw_workspace_clear(&mem);
  mem.budget = 1;
  expect_error(QW_ERR_LIMIT);
  assert(mem.exceeded && !mem.allocated);
  mem.exceeded = 0;
  mem.budget = sizeof(expected) + 16384; /* Enough for mandatory buffers only. */
  check();
  qw_workspace_clear(&mem);
  mem.budget = QW_DEFAULT_MAX_WORKSPACE_BYTES;
}

static void palette(void) {
  begin(255, 31);
  put(7, 3); /* Color indexing, four 2-bit indices per residual. */
  put(2, 8);
  put(0, 1);
  fixed(11, 33, 99, 121);
  put(0, 3);
  fixed(0, 0xe4, 0, 255);
  for (int y = 0; y < frame.height; ++y)
    for (int x = 0; x < frame.width; ++x) {
      int n = (x + 1) & 3; /* The fourth index denotes transparent black. */
      uint8_t value[] = {11 * n, 33 * n, 99 * n, 121 * n};
      memcpy(pixel(x, y), value, 4);
    }
  check();
  while (frame.size > 5) {
    --frame.size;
    reject();
  }
}

static void bundled_prediction(void) {
  /* A predictor before indexing sees the full row. Expand a packed
   * palette at an odd width, then apply prediction to its four lanes. */
  begin(W, H);
  put(1, 6);
  put(0, 1);
  fixed(0, 2, 0, 255);
  put(7, 3);
  put(1, 8);
  put(0, 1);
  fixed(29, 31, 37, 41);
  put(0, 3);
  fixed(0, 0x55, 0, 255);
  for (int y = 0; y < H; ++y)
    for (int x = 0; x < W; ++x) {
      const uint8_t black[] = {0, 0, 0, 255};
      const uint8_t *base = y ? pixel(x, y - 1) : x ? pixel(x - 1, y) : black;
      const uint8_t delta[] = {29, 31, 37, 41};
      for (int j = 0; j < 4; ++j) pixel(x, y)[j] = base[j] + delta[j] * (2 - (x & 1));
    }
  check();
}

/* 65 distinct prefix groups, averaging 4096 pixels per group. The
 * last map row is only four pixels tall and wraps back to group zero. */
static void many_groups(void) {
  enum { WIDTH = 1024, HEIGHT = 260, GROUPS = 65 };
  begin(WIDTH, HEIGHT);
  put(1, 6);
  put(0, 1);
  fixed(0, 0, 0, 255); /* Opaque black predictor. */
  put(4, 3);
  put(4, 3); /* 64 by 64 tiles. */
  put(0, 1);
  uint8_t lengths[GROUPS];
  memset(lengths, 6, 63);
  lengths[63] = lengths[64] = 7;
  normal(lengths, GROUPS);
  for (int i = 0; i < 4; ++i) simple(0, -1);
  for (int i = 0; i < 80; ++i) {
    int group = i % GROUPS;
    int code = group < 63 ? group : group + 63;
    for (int bit = group < 63 ? 5 : 6; bit >= 0; --bit) put(code >> bit, 1);
  }
  for (int i = 0; i < GROUPS; ++i) {
    simple(0, i + 1);
    simple(0, 255);
    for (int c = 0; c < 3; ++c) simple(0, -1);
  }
  for (int y = 0; y < HEIGHT; ++y)
    for (int x = 0; x < WIDTH; ++x) put(x && y ? x ^ y : 0, 2);

  uint8_t *out = malloc(WIDTH * HEIGHT * 4);
  assert(out);
  for (int path = 0; path < 3; ++path) {
    int workers = path ? 16 : 1;
    mem.skip_optional = path == 2;
#ifndef QUICKWEBP_NO_LOSSLESS
    assert(qw_vp8l_read(&mem, workers, &frame, out, WIDTH * 4) == QW_OK);
#endif
    for (int y = 0; y < HEIGHT; ++y) {
      for (int x = 0; x < WIDTH; ++x) {
        int group = (y / 64 * 16 + x / 64) % GROUPS;
        int code = x && y ? x ^ y : 0;
        int pos = y * WIDTH + x;
        uint8_t green = code & 1 ? group + 1 : 0;
#ifndef QUICKWEBP_NO_LOSSLESS
        uint8_t rgba[] = {code & 2 ? 255 : 0, green, 0, 255};
        assert(!memcmp(out + 4 * pos, rgba, 4));
#endif
        out[pos] = green; /* Reuse checked pixels as the mask reference. */
      }
    }
#ifndef QUICKWEBP_NO_LOSSY
    uint8_t *alpha = out + WIDTH * HEIGHT;
    assert(qw_vp8l_mask(&mem, workers, input + 5, frame.size - 5, alpha, WIDTH, HEIGHT) ==
           QW_OK);
    assert(!memcmp(out, alpha, WIDTH * HEIGHT));
#endif
    assert(mem.cached == mem.allocated);
  }
  mem.skip_optional = 0;
  --frame.size;
#ifndef QUICKWEBP_NO_LOSSLESS
  assert(qw_vp8l_read(&mem, 16, &frame, out, WIDTH * 4) == QW_ERR_INVALID_DATA);
#endif
#ifndef QUICKWEBP_NO_LOSSY
  assert(qw_vp8l_mask(&mem, 16, input + 5, frame.size - 5, out, WIDTH, HEIGHT) ==
         QW_ERR_INVALID_DATA);
#endif
  free(out);
}

static void groups(void) {
  begin(9, 5);
  put(4, 3); /* Prefix groups on a 4x4 grid. */
  put(0, 3);
  put(0, 1);
  simple(3, 1); /* Out of order. Canonical code 0 denotes the smaller symbol. */
  for (int c = 0; c < 4; ++c) simple(0, -1);
  put(42, 6);
  for (int i = 0; i < 4; ++i) fixed(1, i, 7, 5); /* Two groups are unused. */
  for (int y = 0; y < 5; ++y)
    for (int x = 0; x < 9; ++x) {
      uint8_t v[] = {1, ((x / 4 + y / 4) & 1) ? 3 : 1, 7, 5};
      memcpy(pixel(x, y), v, 4);
    }
  check();
}

static void untouched_cache(void) {
  /* Green literal 1 hashes to slot 0. An untouched cache slot
   * produces transparent black, whose hash is also zero. */
  begin(W, H);
  put(2, 2);
  put(1, 4);
  put(0, 1);
  uint8_t lens[282] = {0};
  lens[1] = lens[259] = lens[280] = lens[281] = 2;
  normal(lens, 282);
  for (int i = 0; i < 4; ++i) simple(0, -1);
  for (int i = 0; i < W * H; ++i) {
    int op = i % 3;
    put(op == 0 ? 0 : op == 1 ? 3 : 1, 2);
    uint8_t v[] = {0, op == 0, 0, 0};
    memcpy(pixel(i % W, i / W), v, 4);
  }
  check();
}

static void reuse(void) {
  begin(8, 1);
  put(2, 2);
  put(1, 4);
  put(0, 1);
  uint8_t lens[282] = {0};
  int a = 1, b = 2;
  while (((a * 0x1e35a7bdu << 8) >> 31) != 0) ++a;
  while (b <= a || ((b * 0x1e35a7bdu << 8) >> 31) != 1) ++b;
  lens[a] = lens[b] = lens[259] = lens[280] = 2;
  normal(lens, 281);
  for (int i = 0; i < 3; ++i) simple(0, -1);
  simple(1, 1); /* Duplicated symbol, distance 1 without consuming bits. */
  size_t events = position;
  put(0, 2); /* literal a */
  put(3, 2); /* cache 0 */
  put(2, 2); /* literal b */
  put(1, 2); /* length 4 */
  put(3, 2); /* cache 0 */
  for (int x = 0; x < 8; ++x) {
    uint8_t v[] = {0, (x < 2 || x == 7) ? a : b, 0, 0};
    memcpy(pixel(x, 0), v, 4);
  }
  check();
  input[events >> 3] |= 1u << (events & 7); /* Copy before the first pixel. */
  reject();
}

static int mean(int a, int b) { return (a + b) / 2; }
static int clamp(int x) { return x < 0 ? 0 : x > 255 ? 255 : x; }

static int estimate(int mode, int l, int t, int c, int r, int prefer_left) {
  switch (mode) {
    case 1:
      return l;
    case 2:
      return t;
    case 3:
      return r;
    case 4:
      return c;
    case 5:
      return mean(mean(l, r), t);
    case 6:
      return mean(l, c);
    case 7:
      return mean(l, t);
    case 8:
      return mean(c, t);
    case 9:
      return mean(t, r);
    case 10:
      return mean(mean(l, c), mean(t, r));
    case 11:
      return prefer_left ? l : t;
    case 12:
      return clamp(l + t - c);
    default: {
      int avg = mean(l, t);
      return clamp(avg + (avg - c) / 2);
    }
  }
}

/* Six tiles of Select, then two of Top. Shift the run by one tile
 * at each band of eight rows. */
static int mixed(int x, int y) { return ((x / 8 + y / 8) & 7) < 6 ? 11 : 2; }

static void predict(int mode, int w, int h, int gray, int cache) {
  begin(w, h);
  put(1, 3);
  put(1, 3);
  put(0, 1);
  if (mode >= 0) {
    fixed(0, mode, 0, 255);
  } else {
    simple(2, 11);
    for (int j = 0; j < 4; ++j) simple(0, -1);
    for (int y = 0; y < h; y += 8)
      for (int x = 0; x < w; x += 8) put(mixed(x, y) == 11, 1);
  }
  put(cache ? 2 : 0, 2);
  if (cache) put(cache, 4);
  put(0, 1);
  simple(9, 242);
  for (int j = 1; j < 4; ++j) {
    if (cache && j == 3)
      simple(0, 1);
    else if (gray)
      simple(0, -1);
    else
      simple(9, 242);
  }
  simple(0, -1);
  unsigned seed = 907;
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x) {
      uint8_t *dst = pixel(x, y);
      const uint8_t *l = x ? pixel(x - 1, y) : NULL;
      const uint8_t *t = y ? pixel(x, y - 1) : NULL;
      const uint8_t *c = x && y ? pixel(x - 1, y - 1) : NULL;
      const uint8_t *r = x + 1 == w ? pixel(0, y) : y ? pixel(x + 1, y - 1) : NULL;
      int score = 0;
      if (c)
        for (int j = 0; j < 4; ++j) score += abs(l[j] - c[j]) - abs(t[j] - c[j]);
      seed = 1103515245u * seed + 12345;
      put(seed >> 28, gray ? 1 : 4);
      if (cache) put(!x && !y, 1);
      int m = mode < 0 ? mixed(x, y) : mode;
      for (int j = 0; j < 4; ++j) {
        int base = j == 3 ? 255 : 0;
        if (!x || !y)
          base = l ? l[j] : t ? t[j] : base;
        else if (m)
          base = estimate(m, l[j], t[j], c[j], r[j], score > 0);
        int bit = j < 2 ? 1 - j : j;
        int residual = (seed >> (28 + bit)) & 1 ? 242 : 9;
        if (gray && j != 1) residual = cache && j == 3 && !x && !y;
        dst[j] = base + residual;
      }
    }
  check();
  if (cache && mode > 0) bounded_mask();
}

/* Two variable-depth groups alternate every 32 pixels. Varying blank
 * margins test Select when the reconstructed edge stays constant and
 * when a new nonzero residual disrupts that run. */
static void cutout(void) {
  begin(W, H);
  put(1, 6);
  put(0, 1);
  fixed(0, 11, 0, 255);
  put(4, 3);
  put(3, 3);
  put(0, 1);
  simple(0, 1);
  for (int c = 0; c < 4; ++c) simple(0, -1);
  for (int y = 0; y < H; y += 32)
    for (int x = 0; x < W; x += 32) put((x ^ y) >> 5, 1);
  for (int group = 0; group < 2; ++group) {
    uint8_t lens[256] = {0};
    for (int i = 0; i < 14; ++i) lens[i] = i + 1;
    lens[group ? 254 : 14] = lens[group ? 255 : 15] = 15;
    for (int i = 0; i < 4; ++i) normal(lens, group ? 256 : 16);
    simple(0, -1);
  }
  unsigned seed = 391;
  const uint8_t start[] = {0, 0, 0, 255};
  for (int y = 0; y < H; ++y) {
    for (int x = 0; x < W; ++x) {
      const uint8_t *base = y ? pixel(x, y - 1) : x ? pixel(x - 1, y) : start;
      if (x && y) {
        const uint8_t *left = pixel(x - 1, y), *corner = pixel(x - 1, y - 1);
        int score = 0;
        for (int c = 0; c < 4; ++c)
          score += abs(left[c] - corner[c]) - abs(base[c] - corner[c]);
        if (score > 0) base = left;
      }
      seed = 1103515245u * seed + 12345;
      int edge = 2 * abs(y - 127);
      int active = (x > 145 + edge && x < 640 - edge) || (x == 733 && y == 133);
      for (int c = 0; c < 4; ++c) {
        int symbol = active ? (seed >> (16 + 4 * c)) & (x & 1 ? 15 : 3) : 0;
        put(0x7fff, symbol);
        if (symbol < 15) put(0, 1);
        if (((x ^ y) & 32) && symbol >= 14) symbol += 240;
        int j = c < 2 ? 1 - c : c;
        pixel(x, y)[j] = base[j] + symbol;
      }
    }
  }
  check();
  --frame.size;
  reject();
}

static void malformed(void) {
  begin(1, 1);
  put(5, 3);
  put(5, 3); /* Duplicate transform. */
  reject();
  begin(1, 1);
  put(2, 2);
  put(12, 4); /* Invalid color cache size. */
  reject();
  begin(1, 1);
  put(0, 3);
  uint8_t oversubscribed[] = {1, 1, 1}, incomplete[] = {2, 2};
  normal(oversubscribed, 3);
  reject();
  begin(1, 1);
  put(0, 3);
  normal(incomplete, 2);
  reject();
}

int main(void) {
  qw_workspace_init(&mem, 4 << 20);
  mem.budget = QW_DEFAULT_MAX_WORKSPACE_BYTES;
  cutout();
  deep_trees();
  packed_lengths();
  byte_codes();
  almost_bytes();
  green_copies();
  binary_indices();
  prediction_history(24);
  prediction_history(32);
  green_cache(1);
  green_cache(10);
  restart_cache();
  repeated_bytes();
  repeated_rows();
  ordered_colors();
  palette();
  bundled_prediction();
  groups();
  many_groups();
  reuse();
  untouched_cache();
  for (int i = 0; i < 14; ++i) {
    predict(i, 1, 3, 0, 0);
    predict(i, 37, 29, 0, 0);
    predict(i, 67, 37, 1, 10);
  }
  predict(11, W, H, 0, 0);
  /* A color cache forces the two-stage pipeline. This row width
   * would underfill a diagonal group with a fixed pixel budget. */
  predict(11, W, 77, 1, 1);
  predict(-1, W, H, 0, 0);
  predict(-1, W, H, 1, 0);
  predict(-1, W, H, 1, 3);
  malformed();
  qw_workspace_clear(&mem);
  assert(!mem.allocated);
  puts("Verified VP8L syntax, reconstruction and memory limits.");
  return 0;
}
