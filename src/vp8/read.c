/* QuickWebP VP8 key-frame reader. See RFC 6386 for the bitstream.
 *
 * One job reads prediction modes. Token partitions advance in a wave:
 * each macroblock needs just its predecessor and its upper neighbour.
 * With few partitions, separate workers reconstruct the pixels. With
 * many partitions they reconstruct inline. Filtering follows in scan
 * order. A copy of each unfiltered bottom edge keeps prediction free
 * to run ahead, and the previous row can be exported once its bottom
 * boundary has been filtered. */
#include "core/frame.h"
#include "core/parallel.h"

#include <arm_neon.h>
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>

#include "vp8/read_bits.h"
#include "vp8/read_blocks.h"
#include "vp8/read_filter.h"

#ifdef QUICKWEBP_X86_DISPATCH
#include "platform/x86/dispatch.h"
static ColorRows *const color_kernels[] = {
    qw_color_rows_base, qw_color_rows_sse41, qw_color_rows_avx2};
#endif

typedef struct {
  atomic_int tokens, pixels, filtered, busy;
  Neighbors side;
  Range state;
  /* Independent publishers should not share a cache line. */
  char pad[56];
} Progress;

typedef struct {
  Format fmt;
#ifdef QUICKWEBP_X86_DISPATCH
  ColorRows *convert;
#endif
  Table *tables;
  qw_alpha *alpha;
  qw_status alpha_status;
  atomic_int alpha_ready, pending;
  int width, height, pitch, cols, capacity;
  int start, rows, fused, paired;
  uint8_t *out;
  size_t stride;
  Progress *progress;
  Planes picture, edges;
  Residue *residue;
  Choice *choice;
  Neighbors *context;
  uint8_t *above;
  atomic_int prepare, ready;
  atomic_int jobs, read_row, draw_row, modes, next_filter, failed;
} Band;

static inline Planes line_at(Planes p, int step, int y, int pixels) {
  int dy = pixels ? 16 : 1, duv = pixels ? 8 : 1;
  return (Planes){p.y + step * y * dy, p.u + step / 2 * y * duv,
                  p.v + step / 2 * y * duv};
}

static inline Planes picture_at(const Band *b, int row) {
  return line_at(b->picture, b->pitch, row + 1, 1);
}

static inline Planes edge_at(const Band *b, int row) {
  return line_at(b->edges, b->pitch, row, 0);
}

static size_t space_needed(const Band *b) {
  int cols = b->cols, rows = b->capacity, pitch = b->pitch;
  size_t staging = b->fused ? 0 : sizeof(Residue);
  return rows * sizeof(Progress) +
         (size_t)(rows + 1) * (26 * pitch + cols * sizeof(Neighbors)) +
         (size_t)cols * rows * (staging + sizeof(Choice)) + 4 * cols;
}

static void setup(Band *b, void *memory) {
  const size_t n = b->capacity, count = n * b->cols;
  const int pitch = b->pitch;
  const size_t lines = (n + 1) * pitch;
  b->progress = memory;
  uint8_t *base = (uint8_t *)(b->progress + n);
  b->picture = (Planes){base + 16, base + 16 * lines + 16, base + 20 * lines + 16};
  base += 24 * lines;
  b->edges = (Planes){base + 16, base + lines + 16, base + lines + lines / 2 + 16};
  base += 2 * lines;
  b->residue = (Residue *)base;
  if (!b->fused) base += count * sizeof(Residue);
  b->choice = (Choice *)base;
  b->context = (Neighbors *)(b->choice + count);
  b->above = (uint8_t *)(b->context + count + b->cols);
  memset(b->above, 0, 4 * b->cols);
  memset(b->context, 0, b->cols * sizeof(Neighbors));
  memset(b->edges.y - 16, 127, pitch);
  memset(b->edges.u - 16, 127, pitch / 2);
  memset(b->edges.v - 16, 127, pitch / 2);
}

/* Retain a single macroblock row across band boundaries. Only this
 * row's filtered pixels and unfiltered lower edge remain live. */
static void carry(Band *b) {
  const int pitch = b->pitch;
  Planes last = picture_at(b, b->rows - 1), edge = edge_at(b, b->rows);
  memcpy(b->picture.y - 16, last.y - 16, pitch * 16);
  memcpy(b->picture.u - 16, last.u - 16, pitch * 4);
  memcpy(b->picture.v - 16, last.v - 16, pitch * 4);
  memcpy(b->edges.y - 16, edge.y - 16, pitch);
  memcpy(b->edges.u - 16, edge.u - 16, pitch / 2);
  memcpy(b->edges.v - 16, edge.v - 16, pitch / 2);
  memcpy(b->context, b->context + b->rows * b->cols, b->cols * sizeof(Neighbors));
}

static inline int wait_until(const Band *b, const atomic_int *p, int target) {
#ifndef __APPLE__
  unsigned spins = 0;
#endif
  while (atomic_load_explicit(p, memory_order_acquire) < target) {
    if (atomic_load_explicit(&b->failed, memory_order_relaxed)) return 0;
    qw_relax();
#ifndef __APPLE__
    if (!(++spins & 4095)) qw_yield();
#endif
  }
  return 1;
}

static inline void publish(atomic_int *p, int count) {
  atomic_store_explicit(p, count, memory_order_release);
}

static int read_modes(Band *b) {
  for (int y = 0; y < b->rows; ++y) {
    mode_row(&b->fmt, b->choice + y * b->cols, b->above, b->cols);
    if (b->fmt.modes.error) return 0;
    publish(&b->modes, y + 1);
  }
  return 1;
}

static inline void start_pixels(Planes p, Planes next, int pitch) {
  for (int i = 0; i < 16; ++i) p.y[i * pitch - 1] = 129;
  for (int i = 0; i < 8; ++i) p.u[i * pitch / 2 - 1] = p.v[i * pitch / 2 - 1] = 129;
  next.y[-1] = next.u[-1] = next.v[-1] = 129;
}

static inline void finish_block(Planes p, Planes next, int pitch, int x, int cols) {
  memcpy(next.y + x * 16, p.y + 15 * pitch + x * 16, 16);
  memcpy(next.u + x * 8, p.u + 7 * (pitch / 2) + x * 8, 8);
  memcpy(next.v + x * 8, p.v + 7 * (pitch / 2) + x * 8, 8);
  if (x + 1 == cols) memset(next.y + cols * 16, next.y[cols * 16 - 1], 4);
}

static void emit(Band *b, int y) {
  const int start = 16 * (b->start + y);
#ifdef QUICKWEBP_X86_DISPATCH
  ColorRows *color_rows = b->convert;
#endif
  const uint8_t *alpha = NULL;
  if (b->alpha) {
    if (atomic_load_explicit(&b->alpha_ready, memory_order_acquire)) {
      alpha = b->alpha->plane + start * b->width;
    } else {
      /* Keep moving while the mask is being decoded. Row 16k is
       * exported by the preceding group of rows. */
      int last = qw_min(start + 17, b->height);
      int old = atomic_load_explicit(&b->pending, memory_order_relaxed);
      while (old < last && !atomic_compare_exchange_weak_explicit(
          &b->pending, &old, last, memory_order_relaxed, memory_order_relaxed)) {}
    }
  }
  color_rows(picture_at(b, y), b->pitch, b->out + start * b->stride, b->stride,
             b->width, b->height, start, alpha);
}

/* A macroblock without coefficients can omit the filter at internal
 * boundaries, even if its mode record didn't explicitly signal a skip. */
static inline void read_one(Band *b, int i, Range *r, Neighbors *side, Residue *out) {
  Neighbors *above = b->context + i;
  Neighbors *below = above + b->cols;
  Choice *choice = b->choice + i;
  *below = *above;
  token_block(r, &b->fmt, choice, below, side, out);
  choice->skip = !(out->dc | out->ac);
}

static inline void filter(Band *b, int y) {
  filter_row(&b->fmt, picture_at(b, y), b->pitch, b->cols, !(b->start + y),
             b->choice + y * b->cols);
}

static inline void output(Band *b, int y) {
  const int row = b->start + y;
  if (row) emit(b, y - 1);
  if (16 * (row + 1) >= b->height) emit(b, y);
}

/* With one or two partitions, keep their owners busy reading coefficients
 * and let other workers reconstruct pixels. A published block makes its
 * coefficients and the next row's context visible to both consumers. */
static int read_tokens(Band *b, int y) {
  const int cols = b->cols, parts = b->fmt.parts;
  const int lane = (b->start + y) & (parts - 1);
  Progress *p = b->progress + y;
  if (!wait_until(b, &b->modes, y + 1)) return 0;
  if (y >= parts && !wait_until(b, &p[-parts].tokens, cols)) return 0;
  Range range = b->fmt.tokens[lane];
  Neighbors side = {0};
  for (int x = 0; x < cols; ++x) {
    if (y && !wait_until(b, &p[-1].tokens, x + 1)) return 0;
    int i = y * cols + x;
    read_one(b, i, &range, &side, b->residue + i);
    if (range.error) return 0;
    if (x + 1 == cols) b->fmt.tokens[lane] = range;
    publish(&p->tokens, x + 1);
  }
  return 1;
}

static int draw_pixels(Band *b, int y) {
  int cols = b->cols;
  Progress *p = b->progress + y;
  Planes pic = picture_at(b, y), top = edge_at(b, y), next = edge_at(b, y + 1);
  start_pixels(pic, next, b->pitch);
  for (int x = 0; x < cols; ++x) {
    if (!wait_until(b, &p->tokens, x + 1)) return 0;
    int i = y * cols + x;
    int needed = qw_min(x + 1 + (b->choice[i].y == SPLIT), cols);
    if (y && !wait_until(b, &p[-1].pixels, needed)) return 0;
    reconstruct(pic, top, b->pitch, x, !(b->start + y), b->choice + i,
                b->residue + i);
    finish_block(pic, next, b->pitch, x, cols);
    publish(&p->pixels, x + 1);
  }
  if (y && !wait_until(b, &p[-1].filtered, 1)) return 0;
  filter(b, y);
  publish(&p->filtered, 1);
  output(b, y);
  return 1;
}

static inline int available_pixels(const Band *b, int y) {
  return y ? atomic_load_explicit(&b->progress[y - 1].pixels, memory_order_acquire)
           : b->cols;
}

/* With more partitions, a worker reads and immediately reconstructs
 * the longest available run of macroblocks. When it catches the row
 * above, save its left context and interval so any worker can resume.
 * Only 4x4 luma prediction needs the extra upper-right neighbour. */
static int advance(Band *b, int y) {
  const int cols = b->cols, row = b->start + y;
  const int lane = row & (b->fmt.parts - 1);
  Progress *p = b->progress + y;
  int idle = 0;
  if (!atomic_compare_exchange_strong_explicit(
          &p->busy, &idle, 1, memory_order_acquire, memory_order_relaxed))
    return 0;
  int x = atomic_load_explicit(&p->pixels, memory_order_relaxed);
  const int begin = x;
  if (x == cols) {
    publish(&p->busy, 0);
    return 0;
  }
  Planes pic = picture_at(b, y), top = edge_at(b, y), next = edge_at(b, y + 1);
  if (!x) start_pixels(pic, next, b->pitch);
  Range range = x ? p->state : b->fmt.tokens[lane];
  Neighbors side = x ? p->side : (Neighbors){0};
  Choice *m = b->choice + y * cols;
  int bound = available_pixels(b, y);
  while (x < cols) {
    int need = x + 1 + (m[x].y == SPLIT);
    if (bound != cols && bound < need) {
      bound = available_pixels(b, y);
      if (bound != cols && bound < need) break;
    }
    Residue dst;
    read_one(b, y * cols + x, &range, &side, &dst);
    if (range.error) return -1;
    reconstruct(pic, top, b->pitch, x, !row, m + x, &dst);
    finish_block(pic, next, b->pitch, x, cols);
    if (++x < cols) publish(&p->pixels, x);
  }
  if (x == cols) {
    b->fmt.tokens[lane] = range;
    publish(&p->pixels, cols);
    /* Rows must finish in order. This moves the window of available
     * partition readers forward by one, publishing the final range. */
    atomic_fetch_add_explicit(&b->draw_row, 1, memory_order_acq_rel);
  } else {
    p->state = range;
    p->side = side;
  }
  publish(&p->busy, 0);
  return x - begin;
}

/* Filtering must follow raster order. Release its turn before converting
 * to RGBA. The next filter can only change the bottom of the current
 * row, while conversion of the preceding row uses only its first line. */
static int try_filter(Band *b) {
  int y = atomic_load_explicit(&b->next_filter, memory_order_acquire);
  if (y < 0 || y >= b->rows) return 0;
  if (atomic_load_explicit(&b->progress[y].pixels, memory_order_acquire) < b->cols)
    return 0;
  if (!atomic_compare_exchange_strong_explicit(
          &b->next_filter, &y, -1, memory_order_acq_rel, memory_order_relaxed))
    return 0;
  filter(b, y);
  publish(&b->next_filter, y + 1);
  output(b, y);
  return 1;
}

static int scan(Band *b, int id) {
  int prefer = id - 1;
  const int parts = b->fmt.parts, cols = b->cols;
  for (;;) {
    if (atomic_load_explicit(&b->failed, memory_order_relaxed)) return 0;
    int first = atomic_load_explicit(&b->draw_row, memory_order_acquire);
    int modes = atomic_load_explicit(&b->modes, memory_order_acquire);
    if (first >= b->rows &&
        atomic_load_explicit(&b->next_filter, memory_order_acquire) == b->rows)
      return 1;
    int k;
    for (k = 0; k < parts; ++k) {
      int y = first + ((prefer - first + k) & (parts - 1));
      if (y >= modes) continue;
      Progress *p = b->progress + y;
      if (atomic_load_explicit(&p->busy, memory_order_relaxed)) continue;
      int x = atomic_load_explicit(&p->pixels, memory_order_relaxed);
      if (x == cols) continue;
      int last = available_pixels(b, y);
      if (last != cols && last < x + 1 + (b->choice[y * cols + x].y == SPLIT))
        continue;
      int count = advance(b, y);
      if (count < 0) return 0;
      if (count > 0) {
        prefer = y;
        break;
      }
    }
    if (k && !try_filter(b) && k == parts) {
      /* Reader IDs start at one. Once there are fewer rows than
       * readers, release surplus workers in descending order. Reader
       * one or the current filter owner can drain the remaining rows. */
      if (first + id > b->rows) return 1;
      qw_relax();
    }
  }
}

static void prepare_alpha(void *context) {
  Band *b = context;
  b->alpha_status = b->alpha->load(b->alpha->context);
  if (!b->alpha_status)
    atomic_store_explicit(&b->alpha_ready, 1, memory_order_release);
}

/* Claim work inside running jobs so a caller running alone can complete
 * every phase without waiting for an unstarted worker. */
static int run_jobs(Band *b) {
  int id = atomic_fetch_add_explicit(&b->jobs, 1, memory_order_relaxed);
  if (!id) {
    if (!read_modes(b)) return 0;
    id = atomic_fetch_add_explicit(&b->jobs, 1, memory_order_relaxed);
  }
  if (!b->start && b->tables) {
    for (;;) {
      int t = atomic_fetch_add_explicit(&b->prepare, 1, memory_order_relaxed);
      if (t >= 4) break;
      prepare_plane(&b->fmt, b->tables, t);
      atomic_fetch_add_explicit(&b->ready, 1, memory_order_acq_rel);
    }
    if (!wait_until(b, &b->ready, 4)) return 0;
  }
  if (b->paired && id == 2) prepare_alpha(b);
  if (b->fused) return scan(b, id);
  if (id <= b->fmt.parts) {
    for (;;) {
      int y = atomic_fetch_add_explicit(&b->read_row, 1, memory_order_relaxed);
      if (y >= b->rows) break;
      if (!read_tokens(b, y)) return 0;
    }
  }
  for (;;) {
    int y = atomic_fetch_add_explicit(&b->draw_row, 1, memory_order_relaxed);
    if (y >= b->rows) break;
    if (!draw_pixels(b, y)) return 0;
  }
  return 1;
}

static void decode_job(void *context, size_t index) {
  Band *b = context;
  (void)index;
  if (!run_jobs(b)) publish(&b->failed, 1);
}

static int decode_band(Band *b, int workers) {
  atomic_init(&b->failed, 0);
  atomic_init(&b->next_filter, 0);
  atomic_init(&b->jobs, 0);
  atomic_init(&b->modes, 0);
  atomic_init(&b->read_row, 0);
  atomic_init(&b->draw_row, 0);
  for (int i = 0; i < b->rows; ++i) {
    atomic_init(&b->progress[i].busy, 0);
    atomic_init(&b->progress[i].tokens, 0);
    atomic_init(&b->progress[i].pixels, 0);
    atomic_init(&b->progress[i].filtered, 0);
  }
  if (workers == 1 && b->fused) {
    if (!b->start && b->tables)
      for (int t = 0; t < 4; ++t) prepare_plane(&b->fmt, b->tables, t);
    if (!read_modes(b)) return 0;
    for (int y = 0; y < b->rows; ++y) {
      if (advance(b, y) != b->cols) return 0;
      filter(b, y);
      output(b, y);
    }
    return 1;
  }
  qw_parallel(workers, b, decode_job);
  return !atomic_load_explicit(&b->failed, memory_order_acquire);
}

#ifndef QUICKWEBP_NO_THREADS
static void alpha_done(void *unused) { (void)unused; }
#endif

qw_status qw_vp8_check(const qw_frame *frame) {
  Format fmt;
  return partition_header(&fmt, frame) ? QW_OK : QW_ERR_INVALID_DATA;
}

/* Whether `mem` allows an allocation without evicting anything in use. */
static int affordable(const qw_workspace *mem, size_t bytes) {
  return !mem || !mem->budget || bytes <= mem->budget - mem->allocated + mem->cached;
}

/* Chooses how to divide the work and how many rows to keep in memory. Returns the number of
 * jobs. */
static int plan(Band *b, const qw_workspace *mem, int workers, size_t bytes, int rows) {
  /* With few partitions it pays to overlap token reading and pixel
   * reconstruction even on small frames. With more partitions, limit
   * contention between workers catching up to the preceding row. */
  const int parts = b->fmt.parts, lean = mem && mem->skip_optional;
  const int limit = parts < 4 ? parts + 1 : qw_min(parts, bytes < 8192 ? 5 : 6);
  int jobs = qw_min(limit, qw_workers(workers, b->cols * rows, parts < 8 ? 24 : 48));
#ifdef QUICKWEBP_NO_THREADS
  b->paired = 0;
#else
  /* On small single-partition frames the second job can unpack alpha
   * while the first consumes tokens, then both can reconstruct pixels.
   * Reuse the worker reserved by the caller, avoiding a separate queue. */
  b->paired = parts == 1 && rows > 1 && b->cols * rows < 192 && b->alpha && b->alpha->load && !lean;
#endif
  b->fused = parts >= 4 || (jobs == 1 && !b->paired) || lean;
  b->capacity = qw_min(rows, (b->fused ? 24576 : 8192) / b->cols);
  if (mem && mem->budget) {
    while (b->capacity > 1 && !affordable(mem, space_needed(b)))
      b->capacity = (b->capacity + 1) / 2;
    if (b->capacity == 1) b->fused = 1;
  }
  if (b->capacity != rows) {
    b->paired = 0;
    if (jobs == 1) b->fused = 1;
  }
  if (b->paired) jobs = 2;
  return b->capacity == 1 || lean ? 1 : jobs;
}

/* The frame in bands of `capacity` rows, with its alpha on another thread. */
static qw_status decode_bands(Band *b, int jobs, int rows) {
#ifndef QUICKWEBP_NO_THREADS
  dispatch_queue_t q = NULL;
  if (b->alpha && b->alpha->load && !b->paired) {
    q = dispatch_queue_create("quickwebp.alpha.read",
        dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL,
                                                QOS_CLASS_USER_INITIATED, 0));
    if (q) dispatch_async_f(q, b, prepare_alpha);
    else prepare_alpha(b);
  }
#endif
  qw_status status = QW_OK;
  for (b->start = 0; b->start < rows; b->start += b->rows) {
    b->rows = qw_min(b->capacity, rows - b->start);
    if (!decode_band(b, qw_min(jobs, b->rows + 1))) {
      status = QW_ERR_INVALID_DATA;
      break;
    }
    if (b->start + b->rows < rows) carry(b);
  }
#ifndef QUICKWEBP_NO_THREADS
  if (q) {
    dispatch_sync_f(q, NULL, alpha_done);
    dispatch_release(q);
  }
  if (!status) status = b->alpha_status;
#endif
  return status;
}

qw_status qw_vp8_read(qw_workspace *mem, int workers, const qw_frame *frame,
                       uint8_t *rgba, size_t stride, qw_alpha *alpha) {
  Band band;
  Band *b = &band;
  b->width = frame->width;
  b->height = frame->height;
  if (b->width < 1 || b->width > QW_LOSSY_MAX_DIMENSION || b->height < 1 ||
      b->height > QW_LOSSY_MAX_DIMENSION || !partition_header(&b->fmt, frame))
    return QW_ERR_INVALID_DATA;
  b->out = rgba;
  b->stride = stride;
#ifdef QUICKWEBP_X86_DISPATCH
  b->convert = color_kernels[qw_x86_level()];
#endif
  b->cols = (b->width + 15) / 16;
  b->pitch = b->cols * 16 + 64;
  b->alpha = alpha;
  b->alpha_status = QW_OK;
  const int rows = (b->height + 15) / 16;
  const int jobs = plan(b, mem, workers, frame->size, rows);
  void *memory = qw_scratch(mem, space_needed(b));
  if (!memory) return mem && mem->exceeded ? QW_ERR_LIMIT : QW_ERR_OUT_OF_MEMORY;
  setup(b, memory);
  /* The tables only speed up larger images. */
  const size_t extra = 32 * sizeof(Table);
  const int tables = frame->size >= 3400 && !(mem && mem->skip_optional) && affordable(mem, extra);
  b->tables = tables ? qw_scratch(mem, extra) : NULL;
  if (!b->tables) memset(b->fmt.fast, 0, sizeof(b->fmt.fast));
  atomic_init(&b->prepare, 0);
  atomic_init(&b->ready, 0);
  atomic_init(&b->alpha_ready, alpha && !alpha->load);
  atomic_init(&b->pending, 0);
  /* Color now owns all of its scratch. Until this returns only the alpha
   * job may use mem, so the two planes share a single budget. */
  const qw_status status = decode_bands(b, jobs, rows);
  if (alpha) alpha->pending = atomic_load_explicit(&b->pending, memory_order_relaxed);
  qw_drop(mem, b->tables);
  qw_drop(mem, memory);
  return status;
}
