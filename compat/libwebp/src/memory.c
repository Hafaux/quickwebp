/* SPDX-License-Identifier: Apache-2.0 */
/* Versions, memory and the memory writer. */
#include <stdlib.h>
#include <string.h>

#include "compat.h"

int WebPGetEncoderVersion(void) { return QWC_VERSION; }
int WebPGetDecoderVersion(void) { return QWC_VERSION; }

void *WebPMalloc(size_t size) { return malloc(size ? size : 1); }
void WebPFree(void *ptr) { free(ptr); }

void WebPMemoryWriterInit(WebPMemoryWriter *w) { memset(w, 0, sizeof(*w)); }

void WebPMemoryWriterClear(WebPMemoryWriter *w) {
  if (!w) return;
  free(w->mem);
  WebPMemoryWriterInit(w);
}

int WebPMemoryWrite(const uint8_t *data, size_t size, const WebPPicture *picture) {
  WebPMemoryWriter *w = picture->custom_ptr;
  if (!w) return 1;
  if (size > SIZE_MAX - w->size) return 0;
  const size_t need = w->size + size;
  if (need > w->max_size) {
    size_t next = w->max_size > SIZE_MAX / 2 ? need : 2 * w->max_size;
    if (next < need) next = need;
    if (next < 8192) next = 8192;
    uint8_t *mem = realloc(w->mem, next);
    if (!mem) return 0;
    w->mem = mem;
    w->max_size = next;
  }
  if (size) memcpy(w->mem + w->size, data, size);
  w->size = need;
  return 1;
}
