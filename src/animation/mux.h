/* SPDX-License-Identifier: Apache-2.0 */
#ifndef QUICKWEBP_MUX_INTERNAL_H
#define QUICKWEBP_MUX_INTERNAL_H
#include "webp/mux.h"
#include "core/assembly.h"

struct WebPMux {
  QwFile file;
  size_t capacity, chunk_capacity;
  uint8_t *owned;
  WebPData original;
  QwMetadata anim, vp8x;
  uint8_t header[10], params[6];
  int width, height;
};
#endif
