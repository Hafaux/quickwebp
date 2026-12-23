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

/* The Python and sprite APIs take a per-call alpha policy. */
static wll_status configure(wll_encoder* enc, int mode, const uint8_t* lut,
                            int levels, wll_mode* format) {
  if (mode >= 0 && mode <= 2) {
    if (lut || levels) return WLL_ERR_INVALID_ARG;
    int level = mode == 0 ? WLL_LEVEL_FAST
                : mode == 1 ? WLL_LEVEL_COMPACT : WLL_LEVEL_HIGH;
    *format = WLL_MODE_LOSSLESS;
    return wll_encoder_set_level(enc, level);
  }
  if (mode < 256 || mode > 612 || (mode & 255) > 100 || (lut && levels))
    return WLL_ERR_INVALID_ARG;
  *format = mode >= 512 ? WLL_MODE_LOSSY_COMPACT : WLL_MODE_LOSSY;
  if (lut) return wll_encoder_set_alpha_lut(enc, lut);
  if (levels) return wll_encoder_set_alpha_levels(enc, levels);
  return WLL_OK;
}

int qw_encode_status(wll_encoder* enc, int mode, const uint8_t* rgba,
                     int w, int h, size_t stride, const uint8_t* lut, int levels,
                     uint8_t** out, size_t* size) {
  *out = NULL;
  *size = 0;
  wll_mode format;
  wll_status status = configure(enc, mode, lut, levels, &format);
  if (status) return status;
  if (format == WLL_MODE_LOSSLESS)
    return wll_encoder_encode(enc, rgba, w, h, stride, out, size);
  status = format == WLL_MODE_LOSSY_COMPACT
      ? wll_encoder_encode_lossy_compact(enc, rgba, w, h, stride, mode & 255, out, size)
      : wll_encoder_encode_lossy(enc, rgba, w, h, stride, mode & 255, out, size);
  if (lut || levels) wll_encoder_set_alpha_lut(enc, NULL);
  return status;
}

typedef struct {
  uint8_t* dst;
  size_t capacity, required;
} Buffer;

static uint8_t* reserve_into(void* ctx, size_t n) {
  Buffer* b = ctx;
  b->required = n;
  return n <= b->capacity ? b->dst : NULL;
}

/* Buffer exports are pinned in Python until the call returns. A declined
 * reservation leaves every byte untouched and reports the exact size. */
int qw_encode_into(wll_encoder* enc, int mode, const uint8_t* rgba,
                   int w, int h, size_t stride, const uint8_t* lut, int levels,
                   uint8_t* dst, size_t capacity, size_t* size) {
  *size = 0;
  wll_mode format;
  wll_status status = configure(enc, mode, lut, levels, &format);
  if (status) return status;
  Buffer b = {dst, capacity, 0};
  status = wll_encoder_encode_to(enc, rgba, w, h, stride, format,
                                 format == WLL_MODE_LOSSLESS ? 0 : mode & 255,
                                 reserve_into, &b, size);
  if (lut || levels) wll_encoder_set_alpha_lut(enc, NULL);
  if (status == WLL_ERR_OUTPUT) *size = b.required;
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
