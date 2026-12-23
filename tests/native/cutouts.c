/* SPDX-License-Identifier: Apache-2.0 */
/* A fully clear macroblock can still tint visible pixels during 4:2:0
 * upsampling. Check the sides and all four corners of an opaque region. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "quickwebp.h"

enum { W = 81, H = 79, N = W * H * 4 };

static void square(qw_encoder *e, int left, int top, const uint8_t rgb[3],
                   int quality) {
  uint8_t src[N], *data = NULL;
  size_t size = 0;
  for (int pass = 0; pass < 2; ++pass) {
    for (int y = 0; y < H; ++y) {
      for (int x = 0; x < W; ++x) {
        uint8_t *p = src + 4 * (y * W + x);
        if ((unsigned)(x - left) < 32 && (unsigned)(y - top) < 32) {
          memcpy(p, rgb, 3);
          p[3] = 255;
        } else {
          p[0] = pass ? (uint8_t)(x * 99) : 0;
          p[1] = pass ? (uint8_t)(y * 17) : 255;
          p[2] = pass ? (uint8_t)(x ^ y) : 0;
          p[3] = 0;
        }
      }
    }
    assert(!qw_encoder_set_threads(e, pass));
    uint8_t *out;
    size_t n;
    assert(!qw_encoder_encode(e, src, W, H, 4 * W, &(qw_encode_options){0, quality, 1}, &out, &n));
    if (pass) {
      /* RGB under A=0 and the thread count must not affect this preset. */
      assert(n == size && !memcmp(data, out, n));
      qw_free(out);
    } else {
      data = out;
      size = n;
    }
  }
  int w, h;
  uint8_t *pixels;
  qw_decoder *decoder = qw_decoder_new();
  assert(decoder && !qw_decoder_decode_alloc(decoder, data, size, &pixels, &w, &h));
  qw_decoder_free(decoder);
  assert(w == W && h == H);
  for (int i = 0; i < N; i += 4) {
    assert(pixels[i + 3] == src[i + 3]);
    if (pixels[i + 3]) {
      for (int j = 0; j < 3; ++j) {
        int error = abs(pixels[i + j] - src[i + j]);
        assert(error <= (quality == 100 ? 3 : 15));
      }
    }
  }
  qw_free(pixels);
  qw_free(data);
}

static void set_size(uint8_t *p, size_t n) {
  for (int i = 0; i < 4; ++i) p[i] = (uint8_t)(n >> (8 * i));
}

/* Force color bands and alpha reconstruction to share a tight budget.
 * A raw, unfiltered plane also has to work with less than a full mask
 * worth of workspace. The output has guard bytes before and after each row. */
static void alpha_workspace(qw_encoder *e, int w, int h, size_t small) {
  const int n = w * h, row = 4 * w, stride = row + 11;
  const size_t guarded = h * stride + 2;
  uint8_t *input = malloc(4 * n), *baseline = malloc(4 * n), *dst = malloc(guarded);
  assert(input && baseline && dst && (n & 1));
  for (int i = 0; i < n; ++i) {
    input[i * 4] = (uint8_t)(i % w * 31);
    input[i * 4 + 1] = (uint8_t)((i / w) ^ (i % w));
    input[i * 4 + 2] = (uint8_t)(i / w);
    input[i * 4 + 3] = (uint8_t)((i / w + i % w) * 7);
  }
  uint8_t *file;
  size_t size;
  assert(!qw_encoder_encode(e, input, w, h, row, &(qw_encode_options){0, 80, 0}, &file, &size));
  assert(size > 40 && !memcmp(file + 30, "ALPH", 4) && (file[38] & 3) == 1);
  size_t bytes = 0;
  for (int i = 0; i < 4; ++i) bytes |= (size_t)file[34 + i] << (8 * i);
  const size_t start = 38 + bytes + (bytes & 1);
  assert(start + 8 < size && !memcmp(file + start, "VP8 ", 4));
  const size_t raw_size = 39 + n + size - start;
  uint8_t *raw = malloc(raw_size);
  assert(raw);
  memcpy(raw, file, 38);
  set_size(raw + 4, raw_size - 8);
  set_size(raw + 34, n + 1);
  raw[38] = 0xd0; /* Ignore reserved bits and permit level reduction. */
  for (int i = 0; i < n; ++i) raw[39 + i] = input[i * 4 + 3];
  memcpy(raw + 39 + n, file + start, size - start);

  qw_decoder *d = qw_decoder_new();
  assert(d && !qw_decoder_set_threads(d, 1));
  assert(!qw_decoder_decode(d, file, size, baseline, w, h, row));
  for (int i = 3; i < 4 * n; i += 4) assert(baseline[i] == input[i]);
  const int workers[] = {1, 2, 4, 0, 3, 0};
  for (size_t k = 0; k < sizeof(workers) / sizeof(*workers); ++k) {
    assert(!qw_decoder_set_threads(d, workers[k]));
    for (int j = 0; j < 3; ++j) {
      const uint8_t *p = j ? file : raw;
      const size_t len = j ? size : raw_size;
      const size_t budget = j == 0 ? 32 << 10
                            : j == 1 ? small : QW_DEFAULT_MAX_WORKSPACE_BYTES;
      assert(!qw_decoder_set_limits(d, n, len, budget));
      memset(dst, 0x7b, guarded);
      assert(!qw_decoder_decode(d, p, len, dst + 1, w, h, stride));
      assert(dst[0] == 0x7b && dst[guarded - 1] == 0x7b);
      for (int y = 0; y < h; ++y) {
        const uint8_t *r = dst + 1 + y * stride;
        assert(!memcmp(r, baseline + y * row, row));
        for (int x = row; x < stride; ++x) assert(r[x] == 0x7b);
      }
    }
    /* Reject the alpha header while the color job is allowed to run.
     * The next call reuses the same decoder, buffers and worker pool. */
    uint8_t old = file[38];
    file[38] |= 0x20;
    assert(qw_decoder_decode(d, file, size, dst + 1, w, h, stride)
           == QW_ERR_INVALID_DATA);
    file[38] = old;
    assert(!qw_decoder_set_limits(d, n, raw_size, QW_DEFAULT_MAX_WORKSPACE_BYTES));
    set_size(raw + 34, n); /* One byte short, same padded chunk length. */
    assert(qw_decoder_decode(d, raw, raw_size, dst + 1, w, h, stride)
           == QW_ERR_INVALID_DATA);
    set_size(raw + 34, n + 1);
  }
  /* A compressed ALPH header with no bitstream must fail independently
   * of whether its color job has already emitted the last row. */
  raw[38] = 1;
  set_size(raw + 34, 1);
  memcpy(raw + 40, file + start, size - start);
  set_size(raw + 4, size - start + 32);
  assert(qw_decoder_decode(d, raw, size - start + 40, dst + 1, w, h, stride)
         == QW_ERR_INVALID_DATA);
  assert(!qw_decoder_decode(d, file, size, baseline, w, h, row));
  qw_decoder_free(d);
  qw_free(file);
  free(raw);
  free(dst);
  free(baseline);
  free(input);
}

int main(void) {
  qw_encoder *e = qw_encoder_new();
  assert(e);
  static const uint8_t colors[][3] = {{230, 20, 20}, {90, 177, 243}};
  for (int start = 8; start < 24; ++start) {
    for (int q = 80; q <= 100; q += 10) {
      for (int k = 0; k < 2; ++k)
        square(e, start, start, colors[k], q);
    }
  }
  square(e, 0, 0, colors[0], 90);
  square(e, W - 32, H - 32, colors[1], 90);
  alpha_workspace(e, 81, 79, 32 << 10);     /* Shared color and mask workers. */
  alpha_workspace(e, 259, 261, 128 << 10); /* Independent mask queue. */
  qw_encoder_free(e);
  puts("VP8 cutout edges, hidden RGB and bounded alpha decoding passed.");
  return 0;
}
