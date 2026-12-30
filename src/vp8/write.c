/* Still-image VP8 writer. The north-east prediction dependency permits
 * several rows in flight. Once the modes and residuals are known, each
 * coefficient partition can be written independently. */
#include <limits.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "vp8/analyze.h"
#include "vp8/convert.h"
#include "vp8/opacity.h"
#include "vp8/hidden.h"
#include "vp8/coverage.h"
#include "vp8/write_blocks.h"
#include "vp8/write_layout.h"
#include "vp8/write_planes.h"

typedef struct {
  atomic_int ready, taker;
  atomic_uint pace; /* of the worker that owns the row, or 0 if it is unknown */
  uint16_t *codes;
  size_t used;
  uint16_t *overflow;
  size_t cap;
  Border side;
  unsigned char padding[32];
} RowLog;

typedef struct {
  int jobs, plan;
  const Picture *pic;
  RowLog *rows;
  size_t capacity;
  Census *stats;
  atomic_int next, failed, active;
} Sweep;

static int grow_log(RowLog *r, size_t *capacity) {
  size_t next = 2 * *capacity;
  int first = !r->overflow;
  uint16_t *spill = realloc(r->overflow, next * sizeof(uint16_t));
  if (!spill) return 0;
  if (first) memcpy(spill, r->codes, r->used * sizeof(uint16_t));
  r->overflow = r->codes = spill;
  *capacity = next;
  return 1;
}

/* The single-caller path needs two rows of prediction boundaries and
 * never has to publish partial progress to another thread. */
static int serial_rows(const Picture *p, RowLog *rows, size_t capacity,
                       Census *stats, int plan) {
  const int w = p->cols;
  Levels levels;
  uint16_t *next = rows[0].codes;
  for (int y = 0; y < p->rows; ++y) {
    const Border *up = p->edge + (y & 1) * (w + 1) + 1;
    Border *bottom = p->edge + ((y + 1) & 1) * (w + 1) + 1;
    Border side = {0};
    memset(side.sample, 129, 32);
    memset(bottom[-1].sample, 129, 32);
    RowLog *r = rows + y;
    /* Pack rows contiguously. Each row has its own reservation plus
     * the space left unused by previous rows. */
    size_t cap = capacity + (size_t)(r->codes - next);
    uint16_t *dst = r->codes = next;
    for (int x = 0; x < w; ++x) {
      code_block(p, x, y, &side, up + x, bottom + x, &levels, plan);
      if ((size_t)(dst - r->codes) > cap - MAX_CODES) {
        r->used = (size_t)(dst - r->codes);
        if (!grow_log(r, &cap)) return 0;
        dst = r->codes + r->used;
      }
      bottom[x].nz = up[x].nz;
      dst = record_block_or_empty(dst, stats, &bottom[x].nz, &side.nz,
                                  &p->map[y * w + x], &levels, plan != 2);
    }
    r->used = (size_t)(dst - r->codes);
    /* A spill moved this entire row into a separate allocation. */
    if (!r->overflow) next = dst;
  }
  return 1;
}

#ifndef QUICKWEBP_NO_THREADS
/* ready always publishes the number of completed columns to the row
 * below. CLAIM protects the unfinished row's side and token buffer. */
enum {
  CLAIM = 1 << 16,
  COLUMNS = CLAIM - 1,
  MIN_REMAINING = 4,
  HANDOFF_SPINS = 4096
};

/* On asymmetric CPUs a slow worker near the top can stall all later rows.
 * Compare elapsed ticks per unit of work, excluding time spent waiting. */
typedef struct {
  uint64_t since, spent, units;
  unsigned value;
} Pace;

static inline unsigned block_units(const Prediction *m, const Picture *p) {
  /* 4x4 prediction costs more than a single mode. Skipped and fully
   * transparent blocks need little reconstruction work. */
  if (m->y == 4) return m->skip ? 12 : 38;
  if (!m->skip) return 12;
  return p->coverage && !p->coverage[m - p->map] ? 1 : 3;
}

static inline void measure_pace(Pace *pace, unsigned units) {
  const uint64_t now = qw_ticks();
  if (now >= pace->since) {
    pace->spent += now - pace->since;
    pace->units += units;
  }
  pace->since = now;
  /* Without a clock the pace stays unknown and no row changes hands. */
  if (pace->units < 128 || !pace->spent) return;
  const uint64_t value = pace->spent * 256 / pace->units;
  pace->value = value >= UINT_MAX ? UINT_MAX : (unsigned)value + 1;
}

/* taker is zero when idle, +id while requesting the row, and -id once
 * its owner has published the partial row. Only the requester clears it.
 * A cancellation that lost the race must accept ownership. */
static int take_over(Sweep *work, RowLog *r, int id) {
  int none = 0;
  if (!atomic_compare_exchange_strong_explicit(&r->taker, &none, id, memory_order_relaxed,
                                                memory_order_relaxed))
    return -1;
  for (int spins = 0; spins < HANDOFF_SPINS; ++spins) {
    if (atomic_load_explicit(&r->taker, memory_order_acquire) == -id) goto accepted;
    if (!(atomic_load_explicit(&r->ready, memory_order_relaxed) & CLAIM) ||
        atomic_load_explicit(&work->failed, memory_order_relaxed))
      break;
    qw_relax();
  }
  int mine = id;
  if (atomic_compare_exchange_strong_explicit(&r->taker, &mine, 0, memory_order_acquire,
                                               memory_order_acquire))
    return -1;
accepted:
  atomic_store_explicit(&r->taker, 0, memory_order_relaxed);
  return atomic_load_explicit(&r->ready, memory_order_relaxed) & COLUMNS;
}

/* Prefer the earliest ready row. For each block we need the north-east
 * neighbor, except at the right edge where the last column suffices. */
static int claim_row(Sweep *work, int first, int id, unsigned pace, int *column, int *limit) {
  const int w = work->pic->cols, end = qw_min(first + work->jobs, work->pic->rows);
  for (int y = first; y < end; ++y) {
    RowLog *r = work->rows + y;
    int x = atomic_load_explicit(&r->ready, memory_order_relaxed);
    if (x == w) continue;
    if (x & CLAIM) {
      if (!pace || w - (x & COLUMNS) < MIN_REMAINING) continue;
      const unsigned other = atomic_load_explicit(&r->pace, memory_order_relaxed);
      /* Only interrupt a worker taking at least 50% longer per unit. */
      if (2 * (uint64_t)other < 3 * (uint64_t)pace) continue;
      x = take_over(work, r, id);
      if (x < 0) continue;
      *limit = y == first ? w : 0;
    } else {
      *limit = w;
      if (y != first) {
        *limit = atomic_load_explicit(&r[-1].ready, memory_order_acquire) & COLUMNS;
        if (!*limit) break;
        if (*limit < qw_min(x + 2, w)) continue;
      }
      if (!atomic_compare_exchange_strong_explicit(&r->ready, &x, x | CLAIM,
                                                    memory_order_acquire,
                                                    memory_order_relaxed))
        continue;
    }
    *column = x;
    return y;
  }
  return -1;
}

/* Several rows can complete before this task advances the window. */
static void retire_rows(Sweep *work) {
  int i = atomic_load_explicit(&work->next, memory_order_acquire);
  while (i < work->pic->rows &&
         atomic_load_explicit(&work->rows[i].ready, memory_order_acquire) == work->pic->cols) {
    if (atomic_compare_exchange_weak_explicit(&work->next, &i, i + 1,
                                               memory_order_release, memory_order_relaxed))
      ++i;
  }
}

static void sweep_rows(void *context, size_t worker) {
  Sweep *work = context;
  const Picture *p = work->pic;
  const int w = p->cols, id = (int)worker + 1;
  Census *stats = work->stats + worker;
  Levels l;
  Pace pace = {0};
  int idle = 0;
  for (;;) {
    int first = atomic_load_explicit(&work->next, memory_order_acquire);
    if (first >= p->rows || atomic_load_explicit(&work->failed, memory_order_relaxed)) return;
    int x, limit;
    int y = claim_row(work, first, id, pace.value, &x, &limit);
    if (y < 0) {
      int active = atomic_load_explicit(&work->active, memory_order_relaxed);
      if (active > p->rows - first &&
          atomic_compare_exchange_strong_explicit(&work->active, &active, active - 1,
                                                   memory_order_relaxed, memory_order_relaxed))
        return;
      if (++idle > 5) {
        qw_yield();
        idle = 0;
      } else {
        qw_relax();
      }
      continue;
    }
    idle = 0;
    RowLog *r = work->rows + y;
    const Border *up = p->edge + y * (w + 1) + 1;
    Border *bottom = p->edge + (y + 1) * (w + 1) + 1;
    Border *side = &r->side;
    if (!x) {
      memset(side->sample, 129, 32);
      memset(bottom[-1].sample, 129, 32);
      r->cap = work->capacity;
    }
    atomic_store_explicit(&r->pace, pace.value, memory_order_relaxed);
    pace.since = qw_ticks();
    unsigned units = 0;
    int taker = 0;
    for (;;) {
      if (limit < qw_min(x + 2, w)) {
        limit = atomic_load_explicit(&r[-1].ready, memory_order_acquire) & COLUMNS;
        if (limit < qw_min(x + 2, w)) break;
      }
      code_block(p, x, y, side, up + x, bottom + x, &l, work->plan);
      if (r->used + MAX_CODES > r->cap && !grow_log(r, &r->cap)) {
        atomic_store_explicit(&work->failed, 1, memory_order_relaxed);
        return;
      }
      bottom[x].nz = up[x].nz;
      Prediction *mode = &p->map[y * w + x];
      uint16_t *tail = record_block_or_empty(r->codes + r->used, stats, &bottom[x].nz,
                                             &side->nz, mode, &l,
                                             work->plan != 2);
      r->used = (size_t)(tail - r->codes);
      units += block_units(mode, p);
      ++x;
      if (x == w) break;
      atomic_store_explicit(&r->ready, x | CLAIM, memory_order_release);
      if (units > 256) {
        measure_pace(&pace, units);
        atomic_store_explicit(&r->pace, pace.value, memory_order_relaxed);
        units = 0;
      }
      taker = atomic_load_explicit(&r->taker, memory_order_relaxed);
      if (__builtin_expect(taker > 0, 0) &&
          atomic_compare_exchange_strong_explicit(&r->taker, &taker, -taker,
                                                   memory_order_release, memory_order_relaxed))
        break;
      taker = 0;
    }
    measure_pace(&pace, units);
    if (taker) continue; /* Ownership passed directly to the requester. */
    atomic_store_explicit(&r->ready, x, memory_order_release);
    if (x == w) retire_rows(work);
  }
}

#endif

static void reduce_stats(Census *base, int workers) {
  for (int j = 1; j < workers; ++j) {
    base->skipped += base[j].skipped;
    for (int k = 0; k < 4; ++k) base->segment[k] += base[j].segment[k];
    for (int k = 0; k < VARIABLE; ++k) base->count[k] += base[j].count[k];
  }
}

static int choose_parts(int cols, int rows) {
  const int n = cols * rows;
  if (rows >= 8 && n >= 192) return 8;
  if (rows >= 4 && n >= 96) return 4;
  if (rows >= 2 && n >= 48) return 2;
  return 1;
}

typedef struct {
  const Picture *pic;
  const qw_settings *settings;
  const Alphabet *book;
  const RowLog *row;
  int count, jobs;
  Interval *modes, *streams;
} PackJob;

static void pack_job(void *context, size_t rank) {
  const PackJob *task = context;
  const Picture *pic = task->pic;
  const qw_settings *s = task->settings;
  const Alphabet *book = task->book;
  const RowLog *row = task->row;
  const int count = task->count, step = count > 1 ? 2 : 1;
  for (int k = (int)rank * step; k <= count; k += task->jobs * step) {
    if (k == count) {
      Interval modes;
      start_partition(&modes, pic->cols * pic->rows * 4 + 128);
      emit_settings(&modes, s, book, count);
      const size_t headers = modes.used + modes.pending / 8;
      emit_modes(&modes, s, book, pic->map, pic->cols, pic->rows);
      if (!finish_partition(&modes)) modes.failed = 1;
      /* The incremental decoder of libwebp rejects a file if its reader, which looks ahead,
       * has loaded this whole partition after the headers. That takes few blocks.
       * finish_partition() leaves room for one more byte. */
      else if (modes.used < headers + 4) modes.bytes[modes.used++] = 0;
      *task->modes = modes;
      continue;
    }
    /* Only publish the intervals after finishing, so adjacent pairs
     * processed by different workers never share live counters. */
    Interval stream[2];
    for (int i = 0; i < step; ++i) {
      size_t entries = 0;
      for (int y = k + i; y < pic->rows; y += count) entries += row[y].used;
      start_partition(stream + i, 64 + entries / 2);
    }
    for (int y = k; y < pic->rows; y += count) {
      if (step == 2 && y + 1 < pic->rows)
        stream_pair(stream, stream + 1, book, row[y].codes, row[y].used,
                    row[y + 1].codes, row[y + 1].used);
      else
        stream_codes(stream, book, row[y].codes, row[y].used);
    }
    for (int i = 0; i < step; ++i) {
      if (!finish_partition(stream + i)) stream[i].failed = 1;
      task->streams[k + i] = stream[i];
    }
  }
}

static qw_status pack_partitions(const Picture *pic, const qw_settings *s,
                                   const Alphabet *book, const RowLog *row,
                                   int count, int workers, Interval *modes,
                                   Interval *streams) {
  const int n = pic->cols * pic->rows;
  const int pairs = (count + 1) / 2;
  const int jobs = qw_min(pairs + 1, qw_workers(workers, n, 48));
  PackJob task = {pic, s, book, row, count, jobs, modes, streams};
  qw_parallel(jobs, &task, pack_job);
  if (modes->failed) return QW_ERR_OUT_OF_MEMORY;
  for (int i = 0; i < count; ++i)
    if (streams[i].failed) return QW_ERR_OUT_OF_MEMORY;
  return QW_OK;
}

static void drop_partitions(Interval *modes, Interval *streams, int count) {
  free(modes->bytes);
  *modes = (Interval){0};
  for (int i = 0; i < count; ++i) {
    free(streams[i].bytes);
    streams[i] = (Interval){0};
  }
}

/* Tests can reduce these limits in a private translation unit. The final
 * container writer always checks the real field widths independently. */
#ifndef QW_MODE_LIMIT
#define QW_MODE_LIMIT (1u << 19)
#endif
#ifndef QW_COEFF_LIMIT
#define QW_COEFF_LIMIT (1u << 24)
#endif

/* What qw_vp8_write_planes() can ask for. Zeros select the usual behavior. */
typedef struct {
  int parts, first_plan;
  qw_vp8_stage *stage;
  void *context;
  int stopped;
} Control;

static qw_status make_streams(qw_workspace *mem, int workers, const Picture *pic,
                               const qw_settings *s, Interval *modes,
                               Interval *streams, int *parts, int plan,
                               Control *control) {
  const int w = pic->cols, h = pic->rows, n = w * h;
  /* Independent of the worker limit, so changing the number of threads
   * leaves every output byte unchanged. Spare capacity covers one block. */
  const size_t initial = MAX_CODES + (size_t)w * (pic->quality >= 89 ? 240 : 124);
  const int concurrent = qw_min(h, 1 + n / (w + 2 * (h - 1)));
  const int jobs = qw_min(concurrent, qw_workers(workers, n, 40));
  RowLog *row = qw_scratch_zero(mem, h, sizeof(*row));
  uint16_t *codes = qw_scratch(mem, initial * h * sizeof(*codes));
  Census *stats = qw_scratch_zero(mem, jobs, sizeof(*stats));
  Alphabet *book = qw_scratch(mem, sizeof(*book));
  Transfers *bank = qw_scratch(mem, sizeof(*bank) * VARIABLE);
  qw_status status = QW_ERR_OUT_OF_MEMORY;
  if (row && codes && stats && book && bank) {
    for (int y = 0; y < h; ++y) {
      atomic_init(&row[y].ready, 0);
      atomic_init(&row[y].taker, 0);
      atomic_init(&row[y].pace, 0);
      row[y].codes = codes + initial * y;
    }
    memset(pic->edge, 0, (w + 1) * sizeof(Border));
    for (int x = 0; x <= w; ++x) memset(pic->edge[x].sample, 127, 32);
    int ok;
#ifndef QUICKWEBP_NO_THREADS
    if (jobs > 1) {
      Sweep tasks = {.jobs = jobs, .plan = plan, .pic = pic, .rows = row,
                     .capacity = initial, .stats = stats};
      atomic_init(&tasks.active, jobs);
      qw_parallel(jobs, &tasks, sweep_rows);
      ok = !atomic_load_explicit(&tasks.failed, memory_order_relaxed);
    } else
#endif
    {
      ok = serial_rows(pic, row, initial, stats, plan);
    }
    if (ok && control->stage && !control->stage(control->context)) {
      control->stopped = 1;
    } else if (ok) {
      reduce_stats(stats, jobs);
      fit_alphabet(book, bank, stats, n, workers, 1);
      *parts = control->parts ? control->parts : choose_parts(w, h);
      for (;;) {
        status = pack_partitions(pic, s, book, row, *parts, workers, modes, streams);
        if (status) break;
        if (modes->used >= QW_MODE_LIMIT) {
          status = QW_ERR_PARTITION;
          break;
        }
        int overflow = 0;
        for (int i = 0; i + 1 < *parts; ++i) overflow |= streams[i].used >= QW_COEFF_LIMIT;
        if (!overflow) break;
        /* The last partition is delimited by the image chunk, not a 24-bit field. */
        drop_partitions(modes, streams, *parts);
        *parts = 1;
      }
    }
    for (int j = 0; j < h; ++j) free(row[j].overflow);
  }
  qw_drop(mem, bank);
  qw_drop(mem, book);
  qw_drop(mem, stats);
  qw_drop(mem, codes);
  qw_drop(mem, row);
  return status;
}

static qw_status compress_planes(qw_workspace *mem, int workers, Picture *p,
                                  const qw_settings *s, Interval *modes,
                                  Interval *streams, int *parts,
                                  Control *control) {
  int n = p->cols * p->rows;
  p->prices = priority;
  p->map = qw_scratch(mem, n * sizeof(*p->map));
  const int edge_rows = workers == 1 ? 2 : p->rows + 1;
  p->edge = qw_scratch(mem, edge_rows * (p->cols + 1) * sizeof(*p->edge));
  qw_status st = QW_ERR_OUT_OF_MEMORY;
  if (p->dense) p->search = qw_scratch(mem, s->groups * sizeof(*p->search));
  if (p->map && p->edge && (!p->dense || p->search)) {
    for (int i = 0; i < s->groups; ++i) {
      p->scale[i] = prepare_scales(s, i);
      if (p->dense) prepare_search(&p->search[i], &p->scale[i], p->quality, mode_rate);
    }
    /* If the 19-bit header cannot fit all the 4x4 decisions, retry with
     * only macroblock predictions. A uniform mode is the final bound. */
    for (int plan = control->first_plan; plan <= 2; ++plan) {
      qw_settings settings = *s;
      if (plan == 2) {
        /* No segment or skip map. The four constant predictor decisions
         * per macroblock fit even at the 1024 x 1024 macroblock limit. */
        settings.groups = 1;
      }
      st = make_streams(mem, workers, p, &settings, modes, streams, parts, plan,
                        control);
      if (st != QW_ERR_PARTITION) break;
      drop_partitions(modes, streams, *parts);
    }
  }
  qw_drop(mem, p->search);
  qw_drop(mem, p->map);
  qw_drop(mem, p->edge);
  return st;
}

void qw_vp8_hide(uint8_t *y, uint8_t *u, uint8_t *v, const uint8_t *alpha, int width,
                 int height, int workers, uint8_t *coverage) {
  if (coverage) cover_image(y, u, v, alpha, width, height, workers, coverage);
  else hide_colors(y, u, v, alpha, width, height, workers);
}

qw_planes_result qw_vp8_write_planes(int workers, const qw_vp8_planes *planes, uint8_t **out,
                                     size_t *out_size, qw_status *status) {
  init_writer();
  Picture p = {.y = planes->y, .u = planes->u, .v = planes->v,
               .width = planes->width, .height = planes->height,
               .cols = (planes->width + 15) / 16, .rows = (planes->height + 15) / 16,
               .dense = planes->dense, .quality = planes->quality,
               .choice = planes->blocks, .coverage = planes->coverage,
               .alpha = planes->alpha};
  Control control = {planes->parts, planes->one_mode, planes->stage, planes->context, 0};
  Interval modes = {0}, streams[8] = {0};
  int parts = 0;
  qw_planes_result result = QW_PLANES_OK;
  *status = compress_planes(NULL, workers, &p, planes->settings, &modes, streams, &parts,
                            &control);
  if (control.stopped) {
    result = QW_PLANES_STOPPED;
  } else if (*status) {
    result = *status == QW_ERR_PARTITION ? QW_PLANES_MODES_OVERFLOW : QW_PLANES_FAILED;
  } else {
    *status = wrap_webp(NULL, p.width, p.height, &modes, streams, parts, planes->alpha_chunk,
                        planes->alpha_chunk_size, out, out_size);
    if (*status) result = QW_PLANES_FAILED;
  }
  drop_partitions(&modes, streams, parts);
  return result;
}

typedef struct {
  const uint8_t *mask;
  int width, height, jobs;
  uint8_t *data;
  uint32_t size;
} AlphaJob;

static void compress_alpha(void *context) {
  AlphaJob *p = context;
  p->data = qw_opacity_pack(p->mask, p->width, p->height, p->jobs, &p->size);
}

#ifndef QUICKWEBP_NO_THREADS
static void alpha_barrier(void *context) { (void)context; }
#endif

typedef struct {
  const uint8_t *rgba;
  size_t stride;
  int workers;
  const uint8_t *alpha_lut;
} RgbaSource;

static int load_rgba(const void *source, int width, int height, uint8_t *y, uint8_t *u,
                     uint8_t *v, uint8_t *a) {
  const RgbaSource *s = source;
  return qw_import_mapped(s->rgba, s->stride, width, height, s->workers, y, u, v, a,
                          s->alpha_lut);
}

qw_status qw_vp8_write(qw_workspace *mem, int workers, int dense, const uint8_t *rgba,
                        int width, int height, size_t stride, int quality,
                        const uint8_t *alpha_lut, uint8_t **out, size_t *out_size) {
  const RgbaSource src = {rgba, stride, workers, alpha_lut};
  return qw_vp8_write_from(mem, workers, dense, &src, load_rgba, width, height, quality,
                           out, out_size);
}

qw_status qw_vp8_write_from(qw_workspace *mem, int workers, int dense, const void *source,
                            qw_vp8_import *load, int width, int height, int quality,
                            uint8_t **out, size_t *out_size) {
  init_writer();
  int cols = (width + 15) / 16, rows = (height + 15) / 16;
  size_t pixels = (size_t)width * height;
  size_t uv = (size_t)((width + 1) / 2) * ((height + 1) / 2);
  uint8_t *y = qw_scratch(mem, 2 * (pixels + uv) + (dense ? cols * rows : 0));
  const int uniform = dense && quality < 85;
  qw_choice *blocks = uniform ? NULL : qw_scratch(mem, cols * rows * sizeof(*blocks));
  if (!y || (!uniform && !blocks)) {
    qw_drop(mem, blocks);
    qw_drop(mem, y);
    return QW_ERR_OUT_OF_MEMORY;
  }
  uint8_t *u = y + pixels, *v = u + uv, *a = v + uv;
  const int active = load(source, width, height, y, u, v, a);
  if (active < 0) {
    qw_drop(mem, blocks);
    qw_drop(mem, y);
    return QW_ERR_OUT_OF_MEMORY;
  }
  Picture p = {.y = y, .u = u, .v = v,
               .width = width, .height = height, .cols = cols, .rows = rows,
               .dense = dense, .quality = quality, .choice = blocks};
  AlphaJob alpha = {a, width, height, workers, NULL, 0};
  int jobs = workers;
#ifndef QUICKWEBP_NO_THREADS
  dispatch_queue_t q = NULL;
  if (active && workers > 1 && pixels >= 16384) {
    q = dispatch_queue_create("quickwebp.alpha",
          dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL,
                                                  QOS_CLASS_USER_INITIATED, 0));
    if (q) {
      alpha.jobs = (workers + 3) / 4;
      jobs -= alpha.jobs;
      dispatch_async_f(q, &alpha, compress_alpha);
    }
  }
#endif
  if (active) {
    uint8_t *coverage = dense ? a + pixels : NULL;
    qw_vp8_hide(y, u, v, a, width, height, jobs, coverage);
    if (dense) {
      p.coverage = coverage;
      p.alpha = a;
    }
  }
  qw_settings settings;
  qw_status st = QW_OK;
  const int strength = quality >= 65 ? 24 : 22;
  if (uniform) {
    double linear = quality < 75 ? quality / 150. : (2 * quality - 100) / 100.;
    int qi = (int)(127 * (1 - pow(linear, 1. / 3.)));
    int filter_level = qw_min(63, (strength * (qw_qac[qi] / 4) + 8) / 16);
    settings = (qw_settings){.groups = 1, .uvdc = -2};
    for (int i = 0; i < 4; ++i) {
      settings.q[i] = qi;
      settings.filter[i] = filter_level < 2 ? 0 : filter_level;
    }
  } else {
    st = qw_analyze(mem, jobs, y, u, v, width, height, quality, &settings, blocks);
    if (!st && dense) {
      for (int i = 0; i < 4; ++i) {
        int base = qw_qac[settings.q[i]] / 4;
        int level = base <= 1 ? 0 : qw_min(63, (14 * base + 8) / (10 + 3 * i));
        settings.filter[i] = level < 2 ? 0 : level;
      }
    }
  }
  if (uniform && active) {
    settings.groups = 2;
    settings.q[1] = qw_min(127, settings.q[0] + qw_max(10, (qw_qac[settings.q[0]] + 1) / 3));
    settings.filter[1] = qw_min(63, (strength*(qw_qac[settings.q[1]] / 4) + 8) / 16);
  }
  Interval modes = {0}, streams[8] = {0};
  int parts = 0;
  Control control = {0};
  if (!st) st = compress_planes(mem, jobs, &p, &settings, &modes, streams, &parts, &control);
#ifndef QUICKWEBP_NO_THREADS
  if (q) {
    dispatch_sync_f(q, NULL, alpha_barrier);
    dispatch_release(q);
  } else
#endif
  if (active && !st) compress_alpha(&alpha);
  if (!st && active && !alpha.data) st = QW_ERR_OUT_OF_MEMORY;
  if (!st) st = wrap_webp(mem, width, height, &modes, streams, parts, alpha.data,
                           alpha.size, out, out_size);
  drop_partitions(&modes, streams, parts);
  free(alpha.data);
  qw_drop(mem, blocks);
  qw_drop(mem, y);
  return st;
}
