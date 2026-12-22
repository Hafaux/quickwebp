/* Independent scalar checks of the lossy output stage. */
#include <arm_neon.h>
#include <assert.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lossy/parallel.h"
#include "src/dec/webpi_dec.h"
#define QI static inline
#include "lossy/output.h"

// Every possible 8-bit Y, U and V, including saturated corners.
static void colors(void) {
  uint8_t y[16], v[16], alpha[16], out[64], ref[64];
  for (int i = 0; i < 16; ++i) alpha[i] = 17 * i;
  for (int l = 0; l < 256; ++l) {
    memset(y, l, sizeof(y));
    for (int u = 0; u < 256; ++u) {
      for (int j = 0; j < 256; j += 16) {
        for (int i = 0; i < 16; ++i) {
          v[i] = j + i;
          VP8YuvToRgba(l, u, v[i], ref + 4 * i);
          ref[4 * i + 3] = alpha[i];
        }
        rgb16(y, vdupq_n_u8(u), vld1q_u8(v), out, alpha);
        assert(!memcmp(out, ref, sizeof(ref)));
      }
    }
  }
}

static uint8_t chroma(const uint8_t* src, int width, int height, int x, int y) {
  int i = x / 2, j = y / 2;
  int i1 = qw_max(0, qw_min(width - 1, i + ((x & 1) ? 1 : -1)));
  int j1 = qw_max(0, qw_min(height - 1, j + ((y & 1) ? 1 : -1)));
  return (9 * src[j * width + i] + 3 * src[j * width + i1] +
          3 * src[j1 * width + i] + src[j1 * width + i1] + 8) >>
         4;
}

static void picture(int w, int h, int ready_at) {
  const int cw = (w + 1) / 2, ch = (h + 1) / 2;
  const int pitch = 4 * w + 5;
  const size_t size = (size_t)pitch * h + 2;
  const size_t bytes = 2 * (w * h + cw * ch);
  uint8_t* src = malloc(bytes);
  uint8_t* got = malloc(size);
  uint8_t* want = malloc(size);
  uint8_t* row = malloc(w + 2 * cw);
  assert(src && got && want && row);
  uint32_t state = (unsigned)(w * h + 125);
  for (size_t i = 0; i < bytes; i++) {
    state = 1664525u * state + 1013904223u;
    src[i] = state >> 24;
  }
  const uint8_t* u = src + w * h;
  const uint8_t* v = u + cw * ch;
  const uint8_t* mask = v + cw * ch;
  memset(got, 0x69, size);
  memset(want, 0x69, size);
  WebPDecBuffer buffer = {0};
  buffer.u.RGBA.rgba = got + 1;
  buffer.u.RGBA.stride = pitch;
  QPixelOutput output = {0};
  atomic_init(&output.ready, NULL);
  output.deferred = h;
  output.params.output = &buffer;
  output.params.tmp_y = row;
  output.params.tmp_u = row + w;
  output.params.tmp_v = row + w + cw;
  VP8Io io = {0};
  io.y_stride = w;
  io.uv_stride = cw;
  io.mb_w = w;
  io.crop_bottom = h;
  int start = h, delivered = 0;
  for (int y = 0; y < h; y += io.mb_h) {
    if (y >= ready_at && start == h) {
      atomic_store(&output.ready, mask);
      start = delivered;
    }
    io.mb_y = y;
    io.mb_h = qw_min(y == 0 ? 8 : 16, h - y);
    io.y = src + y * w;
    io.u = u + (y / 2) * cw;
    io.v = v + (y / 2) * cw;
    delivered += q_emit(&io, &output.params);
  }
  assert(delivered == h && output.deferred == start);
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x) {
      uint8_t* p = want + 1 + y * pitch + 4 * x;
      VP8YuvToRgba(src[y * w + x], chroma(u, cw, ch, x, y),
                   chroma(v, cw, ch, x, y), p);
      if (y >= start) p[3] = mask[y * w + x];
    }
  assert(!memcmp(got, want, size));
  free(row);
  free(want);
  free(got);
  free(src);
}

int main(void) {
  colors();
  for (int w = 17; w <= 96; w++) {
    for (int h = 1; h <= 41; h++) {
      picture(w, h, 0);
      picture(w, h, h / 2);
      picture(w, h, h);
    }
  }
  puts(
      "Verified all 16,777,216 YUV triples and 9,840 padded and split RGBA "
      "outputs.");
  return 0;
}
