/* Exercise the installed API with no private definitions or example files. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "wll.h"

enum { W = 67, H = 51, N = W * H, ROW = W * 4 };
static uint8_t src[N * 4], dst[N * 4];

static void reject_incomplete(wll_decoder* dec, const uint8_t* file,
                              size_t size) {
  /* Reject common short reads before reusing the same decoder. */
  assert(size > 20);
  assert(wll_decoder_set_limits(dec, WLL_DEFAULT_MAX_PIXELS,
                                WLL_DEFAULT_MAX_INPUT_BYTES,
                                WLL_DEFAULT_MAX_WORKSPACE_BYTES) == WLL_OK);
  const size_t cuts[] = {4, 12, 19, size / 2, size - 1};
  for (size_t i = 0; i < sizeof(cuts) / sizeof(*cuts); ++i) {
    uint8_t* pixels = dst;
    assert(wll_decoder_decode_alloc(dec, file, cuts[i], &pixels, NULL, NULL)
           == WLL_ERR_INVALID_DATA);
    assert(pixels == NULL);
    assert(wll_decoder_decode(dec, file, cuts[i], dst, W, H, ROW)
           == WLL_ERR_INVALID_DATA);
  }
  assert(wll_decoder_decode(dec, file, size, dst, W, H, ROW) == WLL_OK);
}

static void limits(wll_decoder* dec, const uint8_t* file, size_t size,
                   int lossy) {
  reject_incomplete(dec, file, size);
  uint8_t* out = dst;
  int w, h;
  assert(wll_decoder_set_limits(dec, N - 1, size, SIZE_MAX) == WLL_OK);
  assert(wll_decoder_decode_alloc(dec, file, size, &out, &w, &h) == WLL_ERR_LIMIT);
  assert(out == NULL);
  assert(wll_decoder_decode(dec, file, size, dst, W, H, ROW) == WLL_ERR_LIMIT);
  assert(wll_decoder_set_limits(dec, N, size - 1, SIZE_MAX) == WLL_OK);
  assert(wll_decoder_decode_alloc(dec, file, size, &out, &w, &h) == WLL_ERR_LIMIT);
  assert(out == NULL);
  assert(wll_decoder_decode(dec, file, size, dst, W, H, ROW) == WLL_ERR_LIMIT);
  assert(wll_decoder_set_limits(dec, N, size, 1) == WLL_OK);
  assert(wll_decoder_decode_alloc(dec, file, size, &out, &w, &h) == WLL_ERR_LIMIT);
  assert(out == NULL);
  assert(wll_decoder_decode(dec, file, size, dst, W, H, ROW) == WLL_ERR_LIMIT);

  /* Invalid settings must leave the previous limits intact. */
  assert(wll_decoder_set_limits(dec, 0, size, SIZE_MAX) == WLL_ERR_INVALID_ARG);
  assert(wll_decoder_set_limits(dec, N, 0, SIZE_MAX) == WLL_ERR_INVALID_ARG);
  assert(wll_decoder_set_limits(dec, N, size, 0) == WLL_ERR_INVALID_ARG);
  assert(wll_decoder_decode(dec, file, size, dst, W, H, ROW) == WLL_ERR_LIMIT);
  assert(wll_decoder_set_limits(dec, N, size, WLL_DEFAULT_MAX_WORKSPACE_BYTES)
         == WLL_OK);
  assert(wll_decoder_decode(dec, file, size, dst, W, H, SIZE_MAX)
         == WLL_ERR_INVALID_ARG);
  assert(wll_decoder_decode(dec, file, size, dst, W, H, ROW - 1)
         == WLL_ERR_INVALID_ARG);
  assert(wll_decoder_decode(dec, file, size, dst, W, H, ROW) == WLL_OK);
  if (!lossy) assert(!memcmp(src, dst, sizeof(src)));
  for (int i = 3; i < N * 4; i += 4) assert(src[i] == dst[i]);

  assert(wll_decoder_set_cache_limit(dec, 0) == WLL_OK);
  assert(wll_decoder_decode_alloc(dec, file, size, &out, &w, &h) == WLL_OK);
  assert(w == W && h == H && !memcmp(dst, out, sizeof(dst)));
  wll_free(out);
  assert(wll_decoder_set_cache_limit(dec, WLL_DEFAULT_CACHE_LIMIT) == WLL_OK);
}

int main(void) {
  /* No output allocation for a large image, even with just a VP8L header. */
  const uint8_t huge[] = {0x2f, 0xff, 0xff, 0xff, 0x0f};
  uint8_t *one = NULL, *fresh = NULL, *fast = NULL;
  size_t n, count, bytes;
  assert(wll_decode_rgba(huge, sizeof(huge), &one, NULL, NULL) == WLL_ERR_LIMIT);
  assert(!one);
  /* Only a still-image decoder is provided. */
  const uint8_t animation[] = "RIFF\x1e\0\0\0WEBPVP8X\x0a\0\0\0"
                              "\x02\0\0\0\0\0\0\0\0\0ANIM\0\0\0\0";
  assert(wll_decode_rgba(animation, sizeof(animation) - 1, &one, NULL, NULL)
         == WLL_ERR_UNSUPPORTED);
  assert(!one);
  wll_encoder* enc = wll_encoder_new();
  wll_decoder* dec = wll_decoder_new();
  assert(enc && dec);
  assert(WLL_LEVEL_HIGH == WLL_LEVEL_DEFAULT && WLL_LEVEL_DEFAULT == 1);
  assert(wll_encoder_set_threads(enc, WLL_MAX_WORKERS + 1) == WLL_ERR_INVALID_ARG);
  assert(wll_decoder_set_threads(dec, WLL_MAX_WORKERS + 1) == WLL_ERR_INVALID_ARG);
  assert(wll_encode_rgba(src, W, H, SIZE_MAX, &one, &n) == WLL_ERR_INVALID_ARG);
  assert(wll_encode_lossy_rgba(src, W, H, SIZE_MAX, 75, &one, &n)
         == WLL_ERR_INVALID_ARG);
  for (int i = 0; i < N * 4; ++i) src[i] = (uint8_t)(i * (i >> 4) + 71 * i);
  assert(wll_encode_rgba(src, W, H, ROW, &one, &n) == WLL_OK);
  assert(wll_encoder_encode(enc, src, W, H, ROW, &fresh, &count) == WLL_OK);
  assert(wll_encoder_set_threads(enc, 0) == WLL_OK);
  assert(wll_encoder_set_level(enc, WLL_LEVEL_FAST) == WLL_OK);
  assert(wll_encoder_encode(enc, src, W, H, ROW, &fast, &bytes) == WLL_OK);
  assert(count == bytes && n == bytes);
  assert(!memcmp(one, fast, n) && !memcmp(fresh, fast, n));
  limits(dec, one, n, 0);
  wll_free(fast);
  wll_free(fresh);
  wll_free(one);
  for (int i = 1; i <= 2; ++i) {
    assert(wll_encoder_set_level(enc, i) == WLL_OK);
    assert(wll_encoder_encode(enc, src, W, H, ROW, &one, &n) == WLL_OK);
    limits(dec, one, n, 0);
    wll_free(one);
  }
  for (int opaque = 0; opaque <= 1; ++opaque) {
    if (opaque)
      for (int i = 3; i < N * 4; i += 4) src[i] = 255;
    assert(wll_encode_lossy_rgba(src, W, H, ROW, 75, &one, &n) == WLL_OK);
    limits(dec, one, n, 1);
    wll_free(one);
    assert(wll_encode_lossy_compact_rgba(src, W, H, ROW, 75, &one, &n)
           == WLL_OK);
    limits(dec, one, n, 1);
    wll_free(one);
  }
  wll_decoder_free(dec);
  wll_encoder_free(enc);
  puts("Verified C defaults, decoder limits and recovery across all modes.");
  return 0;
}
