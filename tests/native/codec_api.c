/* Exercise the installed API with no private definitions or example files. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "webp/quickwebp.h"

enum { W = 67, H = 51, N = W * H, ROW = W * 4 };
static uint8_t src[N * 4], dst[N * 4];

static void reject_incomplete(qw_decoder* dec, const uint8_t* file,
                              size_t size) {
  /* Reject common short reads before reusing the same decoder. */
  assert(size > 20);
  assert(qw_decoder_set_limits(dec, QW_DEFAULT_MAX_PIXELS,
                                QW_DEFAULT_MAX_INPUT_BYTES,
                                QW_DEFAULT_MAX_WORKSPACE_BYTES) == QW_OK);
  const size_t cuts[] = {4, 12, 19, size / 2, size - 1};
  for (size_t i = 0; i < sizeof(cuts) / sizeof(*cuts); ++i) {
    uint8_t* pixels = dst;
    assert(qw_decoder_decode_alloc(dec, file, cuts[i], &pixels, NULL, NULL)
           == QW_ERR_INVALID_DATA);
    assert(pixels == NULL);
    assert(qw_decoder_decode(dec, file, cuts[i], dst, W, H, ROW)
           == QW_ERR_INVALID_DATA);
  }
  assert(qw_decoder_decode(dec, file, size, dst, W, H, ROW) == QW_OK);
}

static void limits(qw_decoder* dec, const uint8_t* file, size_t size,
                   int lossy) {
  reject_incomplete(dec, file, size);
  uint8_t* out = dst;
  int w, h;
  assert(qw_decoder_set_limits(dec, N - 1, size, SIZE_MAX) == QW_OK);
  assert(qw_decoder_decode_alloc(dec, file, size, &out, &w, &h) == QW_ERR_LIMIT);
  assert(out == NULL);
  assert(qw_decoder_decode(dec, file, size, dst, W, H, ROW) == QW_ERR_LIMIT);
  assert(qw_decoder_set_limits(dec, N, size - 1, SIZE_MAX) == QW_OK);
  assert(qw_decoder_decode_alloc(dec, file, size, &out, &w, &h) == QW_ERR_LIMIT);
  assert(out == NULL);
  assert(qw_decoder_decode(dec, file, size, dst, W, H, ROW) == QW_ERR_LIMIT);
  assert(qw_decoder_set_limits(dec, N, size, 1) == QW_OK);
  assert(qw_decoder_decode_alloc(dec, file, size, &out, &w, &h) == QW_ERR_LIMIT);
  assert(out == NULL);
  assert(qw_decoder_decode(dec, file, size, dst, W, H, ROW) == QW_ERR_LIMIT);

  /* Invalid settings must leave the previous limits intact. */
  assert(qw_decoder_set_limits(dec, 0, size, SIZE_MAX) == QW_ERR_INVALID_ARG);
  assert(qw_decoder_set_limits(dec, N, 0, SIZE_MAX) == QW_ERR_INVALID_ARG);
  assert(qw_decoder_set_limits(dec, N, size, 0) == QW_ERR_INVALID_ARG);
  assert(qw_decoder_decode(dec, file, size, dst, W, H, ROW) == QW_ERR_LIMIT);
  assert(qw_decoder_set_limits(dec, N, size, QW_DEFAULT_MAX_WORKSPACE_BYTES)
         == QW_OK);
  assert(qw_decoder_decode(dec, file, size, dst, W, H, SIZE_MAX)
         == QW_ERR_INVALID_ARG);
  assert(qw_decoder_decode(dec, file, size, dst, W, H, ROW - 1)
         == QW_ERR_INVALID_ARG);
  assert(qw_decoder_decode(dec, file, size, dst, W, H, ROW) == QW_OK);
  if (!lossy) assert(!memcmp(src, dst, sizeof(src)));
  for (int i = 3; i < N * 4; i += 4) assert(src[i] == dst[i]);

  assert(qw_decoder_set_cache_limit(dec, 0) == QW_OK);
  assert(qw_decoder_decode_alloc(dec, file, size, &out, &w, &h) == QW_OK);
  assert(w == W && h == H && !memcmp(dst, out, sizeof(dst)));
  qw_free(out);
  w = h = 0;
  assert(qw_decoder_check(dec, file, size, NULL, NULL) == QW_OK);
  assert(qw_decoder_check(dec, file, size, &w, &h) == QW_OK && w == W && h == H);
  assert(qw_decoder_set_cache_limit(dec, QW_DEFAULT_CACHE_LIMIT) == QW_OK);
}

int main(void) {
  qw_encoder* enc = qw_encoder_new();
  qw_decoder* dec = qw_decoder_new();
  assert(enc && dec);
  /* No output allocation for a large image, even with just a VP8L header. */
  const uint8_t huge[] = {0x2f, 0xff, 0xff, 0xff, 0x0f};
  uint8_t *one = NULL, *fresh = NULL, *fast = NULL;
  size_t n, count, bytes;
  assert(qw_decoder_decode_alloc(dec, huge, sizeof(huge), &one, NULL, NULL) == QW_ERR_LIMIT);
  assert(!one);
  /* Nor if the size is within the limits and the rest is damaged. */
  const uint8_t damaged[] = {
      0x52, 0x49, 0x46, 0x46, 0x14, 0x00, 0x00, 0x00, 0x57, 0x45, 0x42, 0x50, 0x56, 0x50,
      0x38, 0x4c, 0x08, 0x00, 0x00, 0x00, 0x2f, 0x87, 0xd3, 0xe1, 0x04, 0xff, 0xff, 0xff};
  int width = 1, height = 2;
  assert(qw_decoder_check(dec, damaged, sizeof(damaged), &width, &height) == QW_ERR_INVALID_DATA);
  assert(width == 1 && height == 2);
  assert(qw_decoder_decode_alloc(dec, damaged, sizeof(damaged), &one, NULL, NULL)
         == QW_ERR_INVALID_DATA);
  assert(!one);
  /* Only a still-image decoder is provided. */
  const uint8_t animation[] = "RIFF\x1e\0\0\0WEBPVP8X\x0a\0\0\0"
                              "\x02\0\0\0\0\0\0\0\0\0ANIM\0\0\0\0";
  assert(qw_decoder_decode_alloc(dec, animation, sizeof(animation) - 1, &one, NULL, NULL)
         == QW_ERR_UNSUPPORTED);
  assert(!one);
  qw_encode_options options = QW_ENCODE_OPTIONS_INIT;
  assert(qw_encoder_set_threads(enc, QW_MAX_WORKERS + 1) == QW_ERR_INVALID_ARG);
  assert(qw_decoder_set_threads(dec, QW_MAX_WORKERS + 1) == QW_ERR_INVALID_ARG);
  assert(qw_encoder_encode(enc, src, W, H, SIZE_MAX, NULL, &one, &n) == QW_ERR_INVALID_ARG);
  for (int i = 0; i < N * 4; ++i) src[i] = (uint8_t)(i * (i >> 4) + 71 * i);
  assert(qw_encoder_encode(enc, src, W, H, ROW, NULL, &one, &n) == QW_OK);
  assert(qw_encoder_encode(enc, src, W, H, ROW, &options, &fresh, &count) == QW_OK);
  assert(qw_encoder_set_threads(enc, 0) == QW_OK);
  assert(qw_encoder_encode(enc, src, W, H, ROW, NULL, &fast, &bytes) == QW_OK);
  assert(count == bytes && n == bytes);
  assert(!memcmp(one, fast, n) && !memcmp(fresh, fast, n));
  limits(dec, one, n, 1);
  qw_free(fast);
  qw_free(fresh);
  qw_free(one);
  for (int opaque = 0; opaque <= 1; ++opaque) {
    if (opaque)
      for (int i = 3; i < N * 4; i += 4) src[i] = 255;
    for (int lossless = 0; lossless <= 1; ++lossless) {
      options.lossless = lossless;
      options.quality = 100;
      for (int effort = 0; effort <= 1 + lossless; ++effort) {
        options.effort = effort;
        assert(!qw_encoder_encode(enc, src, W, H, ROW, &options, &one, &n));
        assert(n > 16 && ((memcmp(one + 12, "VP8L", 4) == 0) == lossless));
        limits(dec, one, n, !lossless);
        qw_free(one);
      }
    }
  }
  qw_decoder_free(dec);
  qw_encoder_free(enc);
  puts("Verified C defaults, decoder limits and recovery at all effort settings.");
  return 0;
}
