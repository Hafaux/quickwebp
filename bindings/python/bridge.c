/* SPDX-License-Identifier: Apache-2.0
 * Private Python and benchmark bridge. One handle per calling thread. */
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

#include "webp/quickwebp.h"

typedef struct {
  qw_encoder* enc;
  qw_decoder* dec;
} Session;

void qw_destroy(Session* s) {
  if (!s) return;
  if (s->enc) qw_encoder_free(s->enc);
  if (s->dec) qw_decoder_free(s->dec);
  free(s);
}

Session* qw_create(int threads) {
  Session* s = calloc(1, sizeof(*s));
  if (!s) return NULL;
  s->enc = qw_encoder_new();
  s->dec = qw_decoder_new();
  if (!s->enc || !s->dec)
    goto fail;
  if (qw_decoder_set_threads(s->dec, threads) ||
      qw_encoder_set_threads(s->enc, threads))
    goto fail;
  return s;
fail:
  qw_destroy(s);
  return NULL;
}

/* Python checks its per-call pixel limit before allocating output. Keep
 * input and workspace limits in the native decoder as well. */
int qw_set_limits(Session* s, size_t max_input, size_t max_workspace,
                  size_t cache_limit) {
  if (!s) return QW_ERR_INVALID_ARG;
  qw_status st = qw_decoder_set_limits(s->dec, SIZE_MAX, max_input,
                                         max_workspace);
  if (!st) st = qw_encoder_set_cache_limit(s->enc, cache_limit);
  if (!st) st = qw_decoder_set_cache_limit(s->dec, cache_limit);
  return st;
}

int qw_check_status(Session* s, const uint8_t* data, size_t n) {
  return qw_decoder_check(s->dec, data, n, NULL, NULL);
}

int qw_decode_status(Session* s, const uint8_t* data, size_t n, int w, int h,
                     uint8_t* out) {
  return qw_decoder_decode(s->dec, data, n, out, w, h, (size_t)w * 4);
}

qw_encoder* qw_session_encoder(Session* s) {
  return s->enc;
}

/* Translate the private benchmark selector into per-call options. */
static qw_status configure(qw_encoder* enc, int key, const uint8_t* lut,
                            int levels, qw_encode_options* options) {
  *options = (qw_encode_options)QW_ENCODE_OPTIONS_INIT;
  if (key >= 0 && key <= 2) {
    if (lut || levels) return QW_ERR_INVALID_ARG;
    options->lossless = 1;
    options->effort = key;
    return QW_OK;
  }
  if (key < 256 || key > 612 || (key & 255) > 100 || (lut && levels))
    return QW_ERR_INVALID_ARG;
  options->quality = key & 255;
  options->effort = key >= 512;
  if (lut) return qw_encoder_set_alpha_lut(enc, lut);
  if (levels) return qw_encoder_set_alpha_levels(enc, levels);
  return QW_OK;
}

int qw_encode_status(qw_encoder* enc, int mode, const uint8_t* rgba,
                     int w, int h, size_t stride, const uint8_t* lut, int levels,
                     uint8_t** out, size_t* size) {
  *out = NULL;
  *size = 0;
  qw_encode_options options;
  qw_status status = configure(enc, mode, lut, levels, &options);
  if (status) return status;
  status = qw_encoder_encode(enc, rgba, w, h, stride, &options, out, size);
  if (lut || levels) qw_encoder_set_alpha_lut(enc, NULL);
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
int qw_encode_into(qw_encoder* enc, int mode, const uint8_t* rgba,
                   int w, int h, size_t stride, const uint8_t* lut, int levels,
                   uint8_t* dst, size_t capacity, size_t* size) {
  *size = 0;
  qw_encode_options options;
  qw_status status = configure(enc, mode, lut, levels, &options);
  if (status) return status;
  Buffer b = {dst, capacity, 0};
  status = qw_encoder_encode_to(enc, rgba, w, h, stride, &options,
                                 reserve_into, &b, size);
  if (lut || levels) qw_encoder_set_alpha_lut(enc, NULL);
  if (status == QW_ERR_OUTPUT) *size = b.required;
  return status;
}

size_t qw_encode_image(Session* s, int mode, const uint8_t* rgba, int w, int h,
                    uint8_t** out) {
  size_t size;
  int status = qw_encode_status(s->enc, mode, rgba, w, h, (size_t)w * 4,
                                NULL, 0, out, &size);
  return status == QW_OK ? size : 0;
}

void qw_release_image(int mode, uint8_t* out) {
  (void)mode;
  qw_free(out);
}

int qw_decode_image(Session* s, int mode, const uint8_t* data, size_t n, int w,
                 int h, uint8_t* out) {
  (void)mode;
  return qw_decoder_decode(s->dec, data, n, out, w, h, (size_t)w * 4) == QW_OK;
}
