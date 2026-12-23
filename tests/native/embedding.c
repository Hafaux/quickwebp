/* SPDX-License-Identifier: Apache-2.0 */
/* A consumer with its own output storage. Also used for stripped builds. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <webp/quickwebp.h>

enum { W = 67, H = 49, PITCH = W * 4 + 7, GUARD = 17 };
typedef struct {
  uint8_t *base;
  size_t requested;
  int refuse;
} Output;

static uint8_t *reserve(void *ctx, size_t bytes) {
  Output *o = ctx;
  assert(bytes >= 20 && !o->requested && !o->base);
  o->requested = bytes;
  if (o->refuse) return NULL;
  o->base = malloc(bytes + 2 * GUARD);
  assert(o->base);
  memset(o->base, 0x5c, bytes + 2 * GUARD);
  return o->base + GUARD;
}

static uint32_t digest = 17;
static void check(qw_encoder *enc, qw_encode_options options, const uint8_t *source,
                  const uint8_t *expected) {
  Output o = {0};
  size_t n = 1;
  o.refuse = 1;
  assert(qw_encoder_encode_to(enc, source, W, H, PITCH, &options, reserve,
                               &o, &n) == QW_ERR_OUTPUT);
  assert(o.requested && !n && !o.base);
  const size_t requested = o.requested;
  o = (Output){0};
  assert(!qw_encoder_encode_to(enc, source, W, H, PITCH, &options,
                                reserve, &o, &n));
  assert(n == requested && n == o.requested && o.base);
  for (size_t i = 0; i < GUARD; i++) {
    assert(o.base[i] == 0x5c);
    assert(o.base[GUARD + n + i] == 0x5c);
  }
  uint8_t *p = o.base + GUARD;
  int w, h;
  assert(!qw_get_info(p, n, &w, &h) && w == W && h == H);
  for (size_t i = 0; i < n; ++i) digest = 31 * digest + p[i];

  /* Clear the table and compare with caller-side alpha preprocessing.
   * Equality checks color weighting as well as the final alpha values. */
  assert(!qw_encoder_set_alpha_lut(enc, NULL));
  uint8_t *copy = NULL;
  size_t len = 0;
  assert(!qw_encoder_encode(enc, expected, W, H, PITCH, &options, &copy, &len));
  assert(n == len && !memcmp(copy, p, n));
  qw_free(copy);
#ifndef QUICKWEBP_NO_DECODE
  uint8_t *out;
  qw_decoder *decoder = qw_decoder_new();
  assert(decoder && !qw_decoder_decode_alloc(decoder, p, n, &out, &w, &h));
  qw_decoder_free(decoder);
  for (int y = 0; y < H; ++y) {
    for (int x = 0; x < W; ++x) {
      const uint8_t *a = expected + y * PITCH + 4 * x;
      const uint8_t *b = out + (y * W + x) * 4;
      assert(a[3] == b[3]);
      if (options.lossless) assert(!memcmp(a, b, 4));
    }
  }
  qw_free(out);
#endif
  free(o.base);
}

int main(void) {
  qw_encoder *e = qw_encoder_new();
  assert(e && !qw_encoder_set_threads(e, 0));
  for (unsigned i = 0; i <= QW_ERR_OUTPUT; ++i) {
    const char *s = qw_status_str((qw_status)i);
    assert(s && *s && !strstr(s, "Unknown"));
  }
  assert(strstr(qw_status_str((qw_status)10000), "Unknown"));
  uint8_t source[H * PITCH], before[H * PITCH], mapped[H * PITCH];
  uint32_t seed = 41;
  for (size_t i = 0; i < sizeof(source); ++i) {
    seed = seed * 1664525u + 1013904223u;
    source[i] = (uint8_t)(seed >> 24);
  }
  memcpy(before, source, sizeof(before));
  Output o = {0};
  size_t n = 7;
  qw_encode_options options = QW_ENCODE_OPTIONS_INIT;
  assert(qw_encoder_encode_to(e, source, 16384, 1, PITCH, &options,
                               reserve, &o, &n) == QW_ERR_DIMENSIONS);
  assert(!o.requested && !n);
  const qw_encode_options bad[] = {
    {0, -1, 0}, {0, 101, 0}, {0, 75, -1}, {0, 75, 2}, {1, 75, 3}, {2, 75, 0}
  };
  for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); ++i) {
    assert(qw_encoder_encode_to(e, source, W, H, PITCH, &bad[i],
                                 reserve, &o, &n) == QW_ERR_INVALID_ARG);
    assert(!o.requested && !n);
  }
  assert(qw_encoder_set_alpha_levels(e, 1) == QW_ERR_INVALID_ARG);
  assert(qw_encoder_set_alpha_levels(e, 257) == QW_ERR_INVALID_ARG);
#ifndef QUICKWEBP_NO_LOSSY
  for (int m = 0; m <= 1; m++) {
    options.effort = m;
    check(e, options, source, source);
    for (int l = 2; l <= 256; l *= 2) {
      memcpy(mapped, source, sizeof(mapped));
      for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
          uint8_t *p = &mapped[y * PITCH + 4 * x + 3];
          int j = (*p * (l - 1) + 127) / 255;
          *p = (uint8_t)((j * 255 + (l - 1) / 2) / (l - 1));
        }
      assert(!qw_encoder_set_alpha_levels(e, l));
      check(e, options, source, mapped);
    }
    uint8_t table[256];
    for (int i = 0; i < 256; ++i) table[i] = (uint8_t)(i ^ 0xad);
    for (int y = 0; y < H; ++y)
      for (int x = 0; x < W; ++x) mapped[y * PITCH + x * 4 + 3] ^= 0xad;
    assert(!qw_encoder_set_alpha_lut(e, table));
    memset(table, 0, sizeof(table));
    check(e, options, source, mapped);
  }
#else
  (void)mapped;
  assert(qw_encoder_encode_to(e, source, W, H, PITCH, &options,
                               reserve, &o, &n) == QW_ERR_UNSUPPORTED);
  assert(!o.requested && !n);
#endif
  options.lossless = 1;
#ifndef QUICKWEBP_NO_LOSSLESS
  for (int level = 0; level <= 2; ++level) {
    options.effort = level;
    assert(!qw_encoder_set_alpha_levels(e, 2));
    check(e, options, source, source);
  }
#else
  assert(qw_encoder_encode_to(e, source, W, H, PITCH, &options,
                               reserve, &o, &n) == QW_ERR_UNSUPPORTED);
  assert(!o.requested && !n);
#endif
  assert(!memcmp(source, before, sizeof(source)));
  qw_encoder_free(e);
  printf("Caller-owned output and alpha controls passed (%08x).\n", digest);
  return 0;
}
