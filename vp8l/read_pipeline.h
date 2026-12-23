/* SPDX-License-Identifier: Apache-2.0 */
/* A spatial entropy map serializes prefix decoding. Overlap it with
 * prediction on a second worker. Preserve residuals in the main buffer
 * for back references, carrying one reconstructed row between batches. */
#ifndef QUICKWEBP_READ_PIPELINE_H
#define QUICKWEBP_READ_PIPELINE_H

#ifndef QUICKWEBP_NO_THREADS
#include <stdatomic.h>

typedef struct {
  Bits *bits;
  const Stream *stream;
  uint32_t *pixels, *buf;
  const View *view;
  int step;
  atomic_int started, ready;
} Pipeline;

static void pipeline_run(void *opaque, size_t job) {
  Pipeline *task = opaque;
  Bits *b = task->bits;
  const Stream *s = task->stream;
  const View *view = task->view;
  uint32_t *p = task->pixels, *buf = task->buf;
  const int step = task->step, w = s->width, h = s->height;
  const Transform *t = view->transforms;
  const int n = view->count, green = n > 0 && t[0].type == ADD_GREEN;
  (void)job;
  int consumer = atomic_fetch_add_explicit(&task->started, 1, memory_order_relaxed);
  int position = 0;
  for (int first = 0; first < h; first += step) {
    int lines = qw_min(h - first, step);
    int target = first + lines;
    if (!consumer) {
      position = decode_span(b, s, p, position, target * w);
      if (position < 0) {
        atomic_store_explicit(&task->ready, -1, memory_order_release);
        return;
      }
      atomic_store_explicit(&task->ready, target, memory_order_release);
    } else {
      int complete;
      while ((complete = atomic_load_explicit(&task->ready, memory_order_acquire)) < target) {
        if (complete < 0) return;
        qw_relax();
      }
      memcpy(buf + w, p + first * w, (size_t)lines * w * 4);
      for (int j = n - 1; j >= green; --j) {
        if (t[j].type == CROSS_COLOR) {
          cross_rows(buf + w, t + j, first, lines);
        } else if (t[j].type == ADD_GREEN) {
          for (int k = w; k < (lines + 1) * w; ++k) buf[k] = plus_green(buf[k]);
        } else {
          prediction(buf + w, t + j, first, lines);
          /* Keep the predictor's own output as the next top row,
           * before undoing any earlier color transforms. */
          memcpy(buf, buf + lines * w, (size_t)w * 4);
        }
      }
      output_rows(buf + w, w, first, lines, view, green, 0);
    }
  }
}

#endif

static wll_status decode_accel(Bits *b, const Stream *s, uint32_t *p, View *view, wll_mem *m,
                               int workers) {
  const int w = s->width, h = s->height, total = w * h;
#ifdef QUICKWEBP_NO_THREADS
  int i = 0;
  (void)m;
  (void)workers;
#else
  int i = split_stream(b, s, p, m, workers);
  const Transform *t = view->transforms;
  int n = view->count;
  unsigned present = 0;
  for (int j = 0; j < n; ++j) present |= 1u << t[j].type;
  if (workers > 1 && !i && b->end - b->bit > (size_t)total / 2 &&
      (present & (1u << PREDICT)) && !(present & (1u << INDEX)) && total >= 49152 && h >= 4) {
    int step = qw_max(1, 8192 / w);
    uint32_t *buf = accelerator(m, (size_t)(step + 1) * w * 4);
    if (buf) {
      /* The first worker to start is always the producer. This also
       * works if the thread pool serializes both jobs. */
      Pipeline task = {
          .bits = b, .stream = s, .pixels = p, .buf = buf, .view = view, .step = step};
      atomic_init(&task.started, 0);
      atomic_init(&task.ready, 0);
      qw_parallel(2, &task, pipeline_run);
      i = atomic_load_explicit(&task.ready, memory_order_relaxed) == h ? total : -1;
      view->emitted = 1;
    }
    wll_mem_free(m, buf);
  }
#endif
  if (!view->emitted) i = decode_span(b, s, p, i, total);
  return i == total ? WLL_OK : WLL_ERR_INVALID_DATA;
}
#endif
