/* SPDX-License-Identifier: Apache-2.0 */
/* A spatial entropy map serializes prefix decoding. Overlap it with
 * prediction on a second worker. Preserve residuals in the main buffer
 * for back references, carrying one reconstructed row between batches. */
#ifndef QUICKWEBP_READ_PIPELINE_H
#define QUICKWEBP_READ_PIPELINE_H
#include "read_jump.h"
#include "read_pixels.h"

#ifndef QUICKWEBP_NO_THREADS
#include <stdatomic.h>
#include "read_slices.h"

/* Select needs the left, top and top-left pixels. Once residuals are
 * available, row bands can therefore progress in parallel, releasing
 * columns to the band below as soon as their last row is complete. */
enum { SELECT_JOBS = 8, SELECT_ROWS = 4 * DIAGS, SELECT_TILE = 128 };
typedef struct {
  atomic_int columns;
  unsigned char padding[128 - sizeof(atomic_int)];
} PredictionProgress;

typedef struct {
  PredictionProgress ready[SELECT_JOBS];
  atomic_int started;
  uint32_t *pixels;
  const View *view;
  int width, height, jobs;
} PredictionJob;

static void predict_strip(void *opaque, size_t task) {
  PredictionJob *job = opaque;
  (void)task;
  /* Claim bands in start order. Even a serialized thread pool only
   * waits for a predecessor that has already started. */
  int j = atomic_fetch_add_explicit(&job->started, 1, memory_order_relaxed);
  const int width = job->width, height = job->height;
  const int unit = SELECT_ROWS, bands = (height - 1) / unit;
  int begin = 1 + (bands * j / job->jobs) * unit;
  int end = j + 1 == job->jobs ? height : 1 + (bands * (j + 1) / job->jobs) * unit;
  uint32_t *p = job->pixels;
  for (int x = 0; x < width;) {
    int stop = x + SELECT_TILE;
    if (stop + unit + 4 > width) stop = width;
    if (j) {
      unsigned spins = 0;
      while (atomic_load_explicit(&job->ready[j - 1].columns, memory_order_acquire) < stop) {
        if (++spins % 512)
          qw_relax();
        else
          qw_yield();
      }
    }
    int y = begin;
    for (; y + unit <= end; y += unit) {
      uint32_t *row = p + y * width;
      /* Later tiles include one already predicted column as a seed. */
      int start = x ? x - 1 : 0;
      select_band(row + start, width, stop - start, DIAGS, !x);
    }
    for (; y < end; ++y) {
      uint32_t *row = p + y * width;
      if (!x) row[0] = add_pixel(row[0], row[-width]);
      predict_run(row, width, x ? x : 1, stop, 11);
    }
    atomic_store_explicit(&job->ready[j].columns, stop, memory_order_release);
    x = stop;
  }
  if (!j) begin = 0; /* The first job also emits the initial prefix row. */
  output_rows(p + begin * width, width, begin, end - begin, job->view,
              job->view->count == 2, 0);
}

static void parallel_predict(uint32_t *p, View *view, int w, int h, int workers) {
  const int jobs = qw_min(workers, qw_min(SELECT_JOBS, (h - 1) / (3 * SELECT_ROWS)));
  PredictionJob task = {.pixels = p, .view = view, .width = w, .height = h, .jobs = jobs};
  atomic_init(&task.started, 0);
  for (int j = 0; j < jobs; ++j) atomic_init(&task.ready[j].columns, 0);
  prefix_row(p, w, 0xff000000);
  qw_parallel(jobs, &task, predict_strip);
  view->emitted = 1;
}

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
  for (int first = 0; first < h;) {
    /* Row zero uses a horizontal prefix sum. Add it to the first
     * batch so the remaining rows still fill a complete SIMD band. */
    int lines = qw_min(h - first, step + !first);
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
    first = target;
  }
}

#endif

static qw_status decode_accel(Bits *b, const Stream *s, uint32_t *p, View *view, qw_workspace *m,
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
    /* A fixed pixel budget would leave fewer than SELECT_ROWS rows on
     * wide images, forcing scalar reconstruction for every batch. */
    for (int j = 0; j < n; ++j)
      if (t[j].type == PREDICT && t[j].uniform == 11)
        step = qw_max(1, step / SELECT_ROWS) * SELECT_ROWS;
    uint32_t *buf = accelerator(m, (size_t)(step + 2) * w * 4);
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
    qw_drop(m, buf);
  }
#endif
  if (!view->emitted) i = decode_span(b, s, p, i, total);
#ifndef QUICKWEBP_NO_THREADS
  int green = n > 0 && t[0].type == ADD_GREEN;
  if (!view->emitted && i == total && n == green + 1 && t[green].type == PREDICT &&
      t[green].uniform == 11 && workers > 1 && total >= 131072 && w >= 2 * SELECT_TILE &&
      h > 6 * SELECT_ROWS && !alpha_only(view))
    parallel_predict(p, view, w, h, workers);
#endif
  return i == total ? QW_OK : QW_ERR_INVALID_DATA;
}
#endif
