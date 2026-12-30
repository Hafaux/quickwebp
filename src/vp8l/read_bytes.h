/* SPDX-License-Identifier: Apache-2.0 */
/* A complete 8-bit alphabet in canonical order encodes each byte with
 * its bits reversed. Verify the whole alphabet before bypassing the
 * prefix loop. All other components must be constant literal values. */
#ifndef QUICKWEBP_READ_BYTES_H
#define QUICKWEBP_READ_BYTES_H
#include "read_pixels.h"
#include "read_stream.h"

static int byte_alphabet(const Code *c) {
  if (c->depth != 8) return 0;
  for (unsigned j = 0; j < 256; ++j)
    if (c->table[j] != (reverse_code(j, 8) << 8 | 8)) return 0;
  return 1;
}

typedef struct {
  const Bits *bits;
  const View *view;
  const uint8_t *map;
  QwPixel *pixels;
  uint32_t constant;
  int width, height, step, direct, green, jobs;
} BytesJob;

static void read_bytes(void *opaque, size_t job) {
  const BytesJob *task = opaque;
  const Bits *b = task->bits;
  const View *view = task->view;
  const uint8_t *map = task->map;
  QwPixel *p = task->pixels;
  uint32_t constant = task->constant;
  const int width = task->width, height = task->height, total = width * height;
  const int jobs = task->jobs, step = task->step, direct = task->direct, green = task->green;
  const uint8x16_t gather = vld1q_u8(map);
  const uint8x16_t addend = vreinterpretq_u8_u32(vdupq_n_u32(constant));
  const uint8x16_t spread = {1, 16, 1, 16, 5, 16, 5, 16, 9, 16, 9, 16, 13, 16, 13, 16};
  const int offset = (int)(b->bit & 7);
  const uint8_t *base = b->src + (b->bit >> 3);
  const int safe = step ? total - (16 / step + 1) : 0;
  const int contiguous = !direct || view->stride == (size_t)width * 4;
  int unit = contiguous ? total : height;
  int start = (int)(job * unit / jobs), stop = (int)((job + 1) * unit / jobs);
  for (int y = start; y < stop; y += contiguous ? unit : 1) {
    int first = contiguous ? y : y * width;
    int span = contiguous ? stop - start : width;
    size_t row_offset = contiguous ? (size_t)y * 4 : y * view->stride;
    uint8_t *row = direct ? view->dst + row_offset : (uint8_t *)(p + first);
    if (!step) {
      uint32_t value = direct && green ? plus_green(constant) : constant;
      uint8x16_t solid = vreinterpretq_u8_u32(vdupq_n_u32(value));
      int x = 0;
      for (; x + 16 <= span; x += 16) {
        for (int k = 0; k < 4; ++k) vst1q_u8(row + x * 4 + 16 * k, solid);
      }
      for (; x < span; ++x) memcpy(row + 4 * x, &value, 4);
      continue;
    }
    int x = 0;
    /* Reading both the current and shifted vector requires 17 bytes.
     * The last samples use checked lookahead, even at aligned offsets. */
    int last = qw_min(span - 4, safe - first);
    if (!offset && !(direct && green)) {
      for (; x + 12 <= last; x += 16) {
        const uint8_t *q = base + (x + first) * step;
        for (int k = 0; k < 4; ++k) {
          uint8x16_t bytes = vrbitq_u8(vld1q_u8(q + 4 * k * step));
          uint8x16_t out = vorrq_u8(vqtbl1q_u8(bytes, gather), addend);
          vst1q_u8(row + x * 4 + 16 * k, out);
        }
      }
    }
    for (; x <= last; x += 4) {
      const uint8_t *q = base + (x + first) * step;
      uint8x16_t bytes = vld1q_u8(q);
      if (offset) {
        bytes = vorrq_u8(vshlq_u8(bytes, vdupq_n_s8(-offset)),
                         vshlq_u8(vld1q_u8(q + 1), vdupq_n_s8(8 - offset)));
      }
      uint8x16_t out = vorrq_u8(vqtbl1q_u8(vrbitq_u8(bytes), gather), addend);
      if (direct && green) out = vaddq_u8(out, vqtbl1q_u8(out, spread));
      vst1q_u8(row + x * 4, out);
    }
    for (; x < span; ++x) {
      size_t at = b->bit + (size_t)(x + first) * step * 8;
      unsigned data = __builtin_bswap32(reverse_bits((unsigned)look(b, at)));
      uint32_t v = constant;
      for (int k = 0; k < 4; ++k)
        if (map[k] < 4) v |= ((data >> (8 * map[k])) & 255) << (8 * k);
      if (direct && green) v = plus_green(v);
      memcpy(row + 4 * x, &v, 4);
    }
  }
}

static qw_status byte_image(Bits *b, const Stream *s, QwPixel *p, View *view, int workers) {
  const Code *c = s->groups->tree;
  int width = s->width, height = s->height, total = width * height;
  int green = view->count == 1 && view->transforms->type == ADD_GREEN;
  const int direct = !alpha_only(view) && (!view->count || green);
  uint8_t map[16], fixed[4] = {0};
  int step = 0;
  for (int i = GREEN; i <= ALPHA; ++i) {
    int channel = i == GREEN  ? 1
                  : i == RED  ? (direct ? 0 : 2)
                  : i == BLUE ? (direct ? 2 : 0)
                              : 3;
    if (!c[i].depth && (c[i].table[0] >> 8) < 256) {
      fixed[channel] = (uint8_t)(c[i].table[0] >> 8);
      map[channel] = 16;
    } else if (byte_alphabet(c + i)) {
      map[channel] = (uint8_t)step++;
    } else {
      return QW_ERR_UNSUPPORTED;
    }
  }
  /* A single green component plus zero red and blue residuals
   * can be expanded directly to grayscale during the byte shuffle. */
  if (direct && green && map[0] == 16 && map[2] == 16 && !fixed[0] && !fixed[2] &&
      map[1] < 4) {
    map[0] = map[2] = map[1];
    green = 0;
  }
  size_t need = (size_t)total * step * 8;
  if (need > b->end - b->bit) return QW_ERR_INVALID_DATA;
  for (int i = 4; i < 16; ++i) map[i] = map[i - 4] + step;
  uint32_t constant;
  memcpy(&constant, fixed, 4);
  /* Filling constant words is typically faster than queueing extra
   * jobs until several megabytes of output are available. */
  const int jobs = qw_workers(workers, total, step ? 131072 : 524288);
  BytesJob task = {b, view, map, p, constant, width, height, step, direct, green, jobs};
  qw_parallel(jobs, &task, read_bytes);
  b->bit += need;
  view->emitted = direct;
  return QW_OK;
}
#endif
