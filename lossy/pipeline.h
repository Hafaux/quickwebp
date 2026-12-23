/* The filtered row output adapts libwebp's FinishRow().
 * Copyright 2010 Google Inc. All Rights Reserved.
 * See third_party/libwebp/COPYING and PATENTS. */

typedef struct {
  VP8MBData* blocks;
  VP8FInfo* filters;
} QRow;
// Each counter combines the number of published rows with a lock bit.
// Only its owner touches a stage's decoder state. All workers can claim
// any ready stage, so progress never relies on dispatching more workers.
typedef struct {
  _Atomic int done;
  char pad[124];
} QStage;
enum { BUFFER = 12, BUSY = 65536 };
typedef struct {
  VP8Decoder mode, coeff, rebuild;
  int early_filter;
  VP8Decoder* out;
  VP8Io* io;
  QRow rows[BUFFER];
  _Atomic int error, next_table, built;
  int height;
  Lookup* tab;
  QStage stages[4];
} Pipeline;

// The mode reader can run ahead until the ring is full. Coefficients
// depend on modes, and reconstruction depends on coefficients. The final
// stage owns the original decoder for deblocking and fancy upsampling.
static inline int modes(VP8Decoder* d, QRow r, int y) {
  d->mb_data = r.blocks;
  d->mb_y = y;
  memset(d->intra_l, B_DC_PRED, sizeof(d->intra_l));
  return VP8ParseIntraModeRow(&d->br, d);
}

static inline int coeffs(VP8Decoder* d, QRow r, int y, const Lookup* t) {
  d->mb_data = r.blocks;
  d->f_info = r.filters;
  d->mb_y = y;
  VP8InitScanline(d);
  VP8BitReader* br = &d->parts[y & d->num_parts_minus_one];
  if (!t) {
    for (int x = 0; x < d->mb_w; ++x) {
      d->mb_x = x;
      if (!VP8DecodeMB(d, br)) return 0;
    }
    return 1;
  }
  Reader q = from_br(br);
  q.tab = t;
  for (int x = 0; x < d->mb_w; ++x) {
    d->mb_x = x;
    if (!read_macro(d, &q)) return 0;
  }
  return save_br(br, &q);
}
static inline int recon(VP8Decoder* d, VP8Io* io, QRow r, int y) {
  d->mb_y = y;
  d->thread_ctx.mb_data = d->mb_data = r.blocks;
  d->thread_ctx.f_info = d->f_info = r.filters;
  return VP8ProcessRow(d, io);
}
static int serial(VP8Decoder* d, VP8Io* io, const Lookup* tab) {
  QRow r = {d->mb_data, d->f_info};
  for (int y = 0; y < d->mb_h; ++y) {
    if (!modes(d, r, y)) return 0;
    if (!coeffs(d, r, y, tab)) return 0;
    if (!recon(d, io, r, y)) return 0;
  }
  return 1;
}
static inline int materialize(VP8Decoder* d, QRow r, int y, int early_filter) {
  VP8ThreadContext* ctx = &d->thread_ctx;
  ctx->mb_y = y;
  ctx->id = y % BUFFER;
  ctx->mb_data = r.blocks;
  ReconstructRow(d, ctx);
  if (early_filter) {
    // FinishRow runs the filter and rotates the overlap on ring wrap.
    // Leaving put unset here lets the final worker emit RGBA separately.
    VP8Io sink = {0};
    ctx->filter_row = 1;
    ctx->f_info = r.filters;
    return FinishRow(d, &sink);
  }
  return 1;
}
// This is the uncropped, full-resolution output part of FinishRow.
// Keep the bottom overlap private to the filter until its next row
// completes. The last row flushes all remaining visible pixels.
static inline int emit_filtered(const VP8Decoder* d, VP8Io* io, int y) {
  const int extra = kFilterExtraRows[d->filter_type];
  const int top = y ? extra : 0;
  const int bottom = y + 1 == d->mb_h ? 0 : extra;
  const int start = 16 * y - top;
  const int end = qw_min(16 * (y + 1) - bottom, io->height);
  if (end <= start) return 1;
  const int offset = 16 * (y % BUFFER) - top;
  io->y = d->cache_y + offset * d->cache_y_stride;
  io->u = d->cache_u + (offset / 2) * d->cache_uv_stride;
  io->v = d->cache_v + (offset / 2) * d->cache_uv_stride;
  io->a = NULL;
  io->mb_y = start;
  io->mb_h = end - start;
  io->mb_w = io->width;
  return io->put(io);
}
static inline int finish_pixels(VP8Decoder* d, VP8Io* io, QRow r, int y) {
  VP8ThreadContext* ctx = &d->thread_ctx;
  ctx->mb_y = y;
  ctx->id = y % BUFFER;
  ctx->filter_row = d->filter_type > 0;
  ctx->f_info = r.filters;
  return FinishRow(d, io);
}
static inline int completed(Pipeline* p, int j) {
  return atomic_load_explicit(&p->stages[j].done, memory_order_acquire) & (BUSY - 1);
}
static inline int available(Pipeline* p, int j) {
  // Filtering reads across row boundaries, so retain the last completed
  // row of pixels until its successor has also passed through the filter.
  return j ? completed(p, j - 1) : qw_min(completed(p, 3) + BUFFER - 1, p->height);
}
static int task(Pipeline* p, int j) {
  QStage* s = &p->stages[j];
  int y = atomic_load_explicit(&s->done, memory_order_relaxed);
  if (y >= p->height || y >= available(p, j)) return 0;
  if (!atomic_compare_exchange_strong_explicit(&s->done, &y, y + BUSY, memory_order_acquire,
                                               memory_order_relaxed))
    return 0;
  do {
    QRow r = p->rows[y % BUFFER];
    int ok = !j                ? modes(&p->mode, r, y)
             : j == 1          ? coeffs(&p->coeff, r, y, p->tab)
             : j == 2          ? materialize(&p->rebuild, r, y, p->early_filter)
             : p->early_filter ? emit_filtered(p->out, p->io, y)
                               : finish_pixels(p->out, p->io, r, y);
    if (!ok) {
      atomic_store(&p->error, 1);
      return 1;
    }
    ++y;
    atomic_store_explicit(&s->done, y + BUSY, memory_order_release);
  } while (y < available(p, j));
  atomic_store_explicit(&s->done, y, memory_order_release);
  return 1;
}

// The mode reader does not use coefficient probabilities. Let one
// worker start it immediately while the others build the four block
// types. A worker can claim every type itself if it is the only one
// scheduled. The acquire/release increments publish the four disjoint
// regions before a coefficient reader can use any of them.
static void prepare_coefficients(Pipeline* p, size_t worker) {
  if (!p->tab) return;
  if (worker == 1) task(p, 0);
  for (;;) {
    int i = atomic_fetch_add_explicit(&p->next_table, 1, memory_order_relaxed);
    if (i >= 4) break;
    build_type(&p->coeff, p->tab, 3 - i);
    if (atomic_fetch_add_explicit(&p->built, 1, memory_order_acq_rel) == 3) return;
  }
  while (atomic_load_explicit(&p->built, memory_order_acquire) < 4) {
    if (!task(p, 0)) qw_relax();
  }
}

#include "lossy/partitions.h"
/* Reserve the wave metadata in the ring before starting the alpha job.
 * The alpha job may use the same allocator on another worker. */
static size_t wave_bytes(const VP8Decoder* d) {
  if (!d->num_parts_minus_one) return 0;
  return ((size_t)d->mb_h * sizeof(WaveRow) + 15) & ~(size_t)15;
}

static size_t ring_size(const VP8Decoder* d) {
  const size_t count = (BUFFER - 1) * d->mb_w;
  const size_t lines = BUFFER * 16 + kFilterExtraRows[d->filter_type];
  // The decoder already owns space for one row of blocks and filters.
  // The three sample planes share one aligned allocation, including the
  // padding above row zero for the filter when the buffer wraps around.
  return wave_bytes(d) + count * (sizeof(VP8MBData) + sizeof(VP8FInfo)) + WEBP_ALIGN_CST +
         lines * (d->cache_y_stride + d->cache_uv_stride);
}
static int pipeline(VP8Decoder* d, VP8Io* io, int threads, Lookup* tab, uint8_t* mem,
                    void (^decode_mask)(void), int early_filter) {
  const int w = d->mb_w, h = d->mb_h;
  if (!mem) {
    if (tab) build_table(d, tab);
    return serial(d, io, tab);
  }
  WaveRow* wave_rows = (WaveRow*)mem;
  mem += wave_bytes(d);
  const size_t count = (BUFFER - 1) * w;
  const int extra = kFilterExtraRows[d->filter_type];
  uint8_t* cache = (uint8_t*)WEBP_ALIGN(mem + count * (sizeof(VP8MBData) + sizeof(VP8FInfo)));
  d->num_caches = BUFFER;
  d->cache_y = cache + extra * d->cache_y_stride;
  d->cache_u = d->cache_y + BUFFER * 16 * d->cache_y_stride + (extra / 2) * d->cache_uv_stride;
  d->cache_v = d->cache_u + BUFFER * 8 * d->cache_uv_stride + (extra / 2) * d->cache_uv_stride;
  Pipeline stack;
  Pipeline* p = &stack;
  p->mode = p->coeff = p->rebuild = *d;
  p->early_filter = early_filter;
  p->out = d;
  p->io = io;
  p->height = h;
  p->tab = tab;
  p->rows[0] = (QRow){d->mb_data, d->f_info};
  for (int i = 1; i < BUFFER; i++) {
    p->rows[i].blocks = (VP8MBData*)mem + (i - 1) * w;
    p->rows[i].filters = (VP8FInfo*)(mem + count * sizeof(VP8MBData)) + (i - 1) * w;
  }
  atomic_init(&p->error, 0);
  atomic_init(&p->next_table, 0);
  atomic_init(&p->built, 0);
  for (int j = 0; j < 4; j++) {
    atomic_init(&p->stages[j].done, 0);
  }
  if (tab && d->num_parts_minus_one) {
    wave(p, threads, wave_rows);
  } else {
    qw_apply(qw_min(threads, 3), ^(size_t k) {
      prepare_coefficients(p, k);
      // A late start is fine. Any rows emitted early get their alpha at the join.
      if (k == 1 && decode_mask) decode_mask();
      const int prev = (k + 1) % 4;
      while (completed(p, 3) < h && !atomic_load_explicit(&p->error, memory_order_relaxed)) {
        if (task(p, prev)) continue;
        if (prev != 1 && task(p, 1)) continue;
        if (prev != 2 && task(p, 2)) continue;
        if (prev != 3 && task(p, 3)) continue;
        if (!task(p, 0)) qw_relax();
      }
    });
  }
  return !atomic_load(&p->error);
}
