/* SPDX-License-Identifier: Apache-2.0
 * Private Python and benchmark bridge. One handle per calling thread. */
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

#include "wll.h"

/* Linux starts with namespaced symbols. The pre-existing Mac and Windows
 * benchmark programs still load the original names by address. */
#if defined(__linux__)
#define create qw_create
#define destroy qw_destroy
#define encode_image qw_encode_image
#define decode_image qw_decode_image
#define release_image qw_release_image
#endif

typedef struct {
  wll_encoder* enc;
  wll_decoder* dec;
} Session;

void destroy(Session* s) {
  if (!s) return;
  if (s->enc) wll_encoder_free(s->enc);
  if (s->dec) wll_decoder_free(s->dec);
  free(s);
}

Session* create(int threads) {
  Session* s = calloc(1, sizeof(*s));
  if (!s) return NULL;
  s->enc = wll_encoder_new();
  s->dec = wll_decoder_new();
  if (!s->enc || !s->dec || wll_encoder_set_level(s->enc, WLL_LEVEL_FAST))
    goto fail;
  if (wll_decoder_set_threads(s->dec, threads) ||
      wll_encoder_set_threads(s->enc, threads))
    goto fail;
  return s;
fail:
  destroy(s);
  return NULL;
}

/* Match QS_WEBP_API for sprite plans with validated source sizes. */
wll_decoder* qw_sprite_decoder(void) {
  wll_decoder* dec = wll_decoder_new();
  if (dec)
    wll_decoder_set_limits(dec, SIZE_MAX, WLL_DEFAULT_MAX_INPUT_BYTES,
                           WLL_DEFAULT_MAX_WORKSPACE_BYTES);
  return dec;
}

/* Python checks its per-call pixel limit before allocating output. Keep
 * input and workspace limits in the native decoder as well. */
int qw_set_limits(Session* s, size_t max_input, size_t max_workspace,
                  size_t cache_limit) {
  if (!s) return WLL_ERR_INVALID_ARG;
  wll_status st = wll_decoder_set_limits(s->dec, SIZE_MAX, max_input,
                                         max_workspace);
  if (!st) st = wll_encoder_set_cache_limit(s->enc, cache_limit);
  if (!st) st = wll_decoder_set_cache_limit(s->dec, cache_limit);
  return st;
}

int qw_decode_status(Session* s, const uint8_t* data, size_t n, int w, int h,
                     uint8_t* out) {
  return wll_decoder_decode(s->dec, data, n, out, w, h, (size_t)w * 4);
}

wll_encoder* qw_session_encoder(Session* s) {
  return s->enc;
}

/* The Python and sprite APIs take a per-call alpha policy. Never let it
 * persist on a reused encoder, including after a failed encode. */
int qw_encode_status(wll_encoder* enc, int mode, const uint8_t* rgba,
                     int w, int h, size_t stride, const uint8_t* lut, int levels,
                     uint8_t** out, size_t* size) {
  *out = NULL;
  *size = 0;
  if (mode >= 0 && mode <= 2) {
    if (lut || levels) return WLL_ERR_INVALID_ARG;
    int level = mode == 0 ? WLL_LEVEL_FAST
                : mode == 1 ? WLL_LEVEL_COMPACT : WLL_LEVEL_HIGH;
    wll_status status = wll_encoder_set_level(enc, level);
    if (status) return status;
    return wll_encoder_encode(enc, rgba, w, h, stride, out, size);
  }
  const int compact = mode >= 512;
  if (mode < 256 || mode > 612 || (mode & 255) > 100 || (lut && levels))
    return WLL_ERR_INVALID_ARG;
  wll_status status = WLL_OK;
  if (lut) status = wll_encoder_set_alpha_lut(enc, lut);
  if (levels) status = wll_encoder_set_alpha_levels(enc, levels);
  if (status) return status;
  status = compact ? wll_encoder_encode_lossy_compact(
                         enc, rgba, w, h, stride, mode & 255, out, size)
                   : wll_encoder_encode_lossy(
                         enc, rgba, w, h, stride, mode & 255, out, size);
  if (lut || levels) wll_encoder_set_alpha_lut(enc, NULL);
  return status;
}

size_t encode_image(Session* s, int mode, const uint8_t* rgba, int w, int h,
                    uint8_t** out) {
  size_t size;
  int status = qw_encode_status(s->enc, mode, rgba, w, h, (size_t)w * 4,
                                NULL, 0, out, &size);
  return status == WLL_OK ? size : 0;
}

void release_image(int mode, uint8_t* out) {
  (void)mode;
  wll_free(out);
}

int decode_image(Session* s, int mode, const uint8_t* data, size_t n, int w,
                 int h, uint8_t* out) {
  (void)mode;
  return wll_decoder_decode(s->dec, data, n, out, w, h, (size_t)w * 4) == WLL_OK;
}
