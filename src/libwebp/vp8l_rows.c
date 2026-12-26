/* SPDX-License-Identifier: Apache-2.0 */
/* A VP8L reader that hands out rows while the file is still arriving. See RFC
 * 9649, section 3. Complete files normally use the faster loops of src/vp8l/read.c.
 * Both share the headers, the general pixel loop and the inverse transforms. This
 * one also reports the coding tools for WebPAuxStats. */
#include <arm_neon.h>
#include <stdlib.h>
#include <string.h>

#include "compat.h"
#include "core/frame.h"
#include "vp8l/read_stream.h"

enum { START = 5 }; /* bytes of signature and dimensions, checked by qwc_parse() */

struct qwc_vp8l {
  int width, height, coded_width;
  size_t tried; /* bytes at the last attempt to read the headers */
  int ready;
  Transform transforms[4];
  int count;
  Stream stream;
  size_t at; /* bits after START */
  uint32_t *pixels;
  int done; /* pixels */
  int rows;
  uint32_t *row[2]; /* the prediction needs the row above in front of each */
  uint32_t *upper;  /* the row above, before the transforms undone later */
};

qwc_vp8l *qwc_vp8l_new(int width, int height) {
  qwc_vp8l *d = calloc(1, sizeof(*d));
  if (d) {
    d->width = width;
    d->height = height;
  }
  return d;
}

static void release(qwc_vp8l *d) {
  for (int i = 0; i < d->count; ++i) free(d->transforms[i].values);
  stream_free(NULL, &d->stream);
  free(d->pixels);
  free(d->row[0]);
  free(d->row[1]);
  free(d->upper);
}

void qwc_vp8l_free(qwc_vp8l *d) {
  if (!d) return;
  release(d);
  free(d);
}

qwc_vp8l_info qwc_vp8l_describe(const qwc_vp8l *d) {
  qwc_vp8l_info info = {.histogram_bits = d->stream.scale, .cache_bits = d->stream.cache_bits,
                        .header_size = START + (d->at + 7) / 8};
  for (int i = 0; i < d->count; ++i) {
    const Transform *t = &d->transforms[i];
    info.features |= 1 << t->type;
    if (t->type == PREDICT) info.transform_bits = t->scale;
    if (t->type == CROSS_COLOR) info.cross_color_bits = t->scale;
    if (t->type == INDEX) info.palette_size = t->pitch;
  }
  return info;
}

/* More data can only help if the error was its end. */
static VP8StatusCode translate(qw_status status, const Bits *b, int whole) {
  if (!status) return VP8_STATUS_OK;
  if (status == QW_ERR_OUT_OF_MEMORY) return VP8_STATUS_OUT_OF_MEMORY;
  return b->cut && !whole ? VP8_STATUS_SUSPENDED : VP8_STATUS_BITSTREAM_ERROR;
}

VP8StatusCode qwc_vp8l_headers(qwc_vp8l *d, const uint8_t *image, size_t size,
                               size_t available) {
  if (d->ready) return VP8_STATUS_OK;
  /* Headers cannot be resumed. Wait for some more data between attempts to
   * keep the total work proportional to the size of the file. Retry on
   * the final word since the cropped output may already be complete. */
  const int whole = available >= size;
  if (!whole && size - available > 4 && available < d->tried + d->tried / 4)
    return VP8_STATUS_SUSPENDED;
  d->tried = available;
  Bits b = start_bits(image + START, available - START);
  d->coded_width = d->width;
  qw_status status =
      read_transforms(&b, NULL, d->transforms, &d->count, &d->coded_width, d->height);
  if (!status) {
    d->stream = (Stream){.width = d->coded_width, .height = d->height};
    status = parse_stream(&b, NULL, &d->stream, 1);
  }
  if (status) {
    release(d);
    *d = (qwc_vp8l){.width = d->width, .height = d->height, .tried = d->tried};
    return translate(status, &b, whole);
  }
  d->at = b.bit;
  d->ready = 1;
  return VP8_STATUS_OK;
}

static int allocate_rows(qwc_vp8l *d) {
  const size_t width = d->width;
  d->pixels = malloc((size_t)d->coded_width * d->height * sizeof(uint32_t));
  for (int i = 0; i < 2; ++i) d->row[i] = malloc(2 * width * sizeof(uint32_t));
  d->upper = malloc(width * sizeof(uint32_t));
  return d->pixels && d->row[0] && d->row[1] && d->upper;
}

static const uint32_t *undo_row(qwc_vp8l *d, int y) {
  uint32_t *p = d->row[0] + d->width, *other = d->row[1] + d->width;
  memcpy(p, d->pixels + (size_t)y * d->coded_width, (size_t)d->coded_width * sizeof(*p));
  for (int i = d->count; i--;) {
    const Transform *t = &d->transforms[i];
    const size_t row = (size_t)t->width * sizeof(*p);
    if (t->type == PREDICT) {
      if (y) memcpy(p - t->width, d->upper, row);
      prediction(p, t, y, 1);
      memcpy(d->upper, p, row);
    } else if (t->type == CROSS_COLOR) {
      cross_rows(p, t, y, 1);
    } else if (t->type == ADD_GREEN) {
      for (int x = 0; x < t->width; ++x) p[x] = plus_green(p[x]);
    } else {
      expand_indices(other, p, t);
      uint32_t *swap = p;
      p = other;
      other = swap;
    }
  }
  return p;
}

VP8StatusCode qwc_vp8l_feed(qwc_vp8l *d, const uint8_t *image, size_t size, size_t available,
                            qwc_row_fn *row, void *context) {
  VP8StatusCode status = qwc_vp8l_headers(d, image, size, available);
  if (status) return status;
  if (!d->upper && !allocate_rows(d)) return VP8_STATUS_OUT_OF_MEMORY;
  Bits b = start_bits(image + START, available - START);
  b.bit = d->at;
  status = translate(unpack(&b, &d->stream, d->pixels, &d->done), &b, available >= size);
  d->at = b.bit;
  for (const int end = d->done / d->coded_width; d->rows < end; ++d->rows)
    row(context, d->rows, undo_row(d, d->rows));
  return status;
}
