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
  VP8Decoder mode, coeff;
  VP8Decoder* out;
  VP8Io* io;
  QRow rows[BUFFER];
  _Atomic int error;
  int height;
  const void* tab;
  QStage stages[3];
} Pipeline;

// The mode reader can run ahead until the ring is full. Coefficients
// depend on modes, and rendering depends on coefficients. The renderer
// owns the original decoder, including deblocking and fancy upsampling.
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
static inline int completed(Pipeline* p, int j) {
  return atomic_load_explicit(&p->stages[j].done, memory_order_acquire) & (BUSY - 1);
}
static inline int available(Pipeline* p, int j) {
  return j ? completed(p, j - 1) : qw_min(completed(p, 2) + BUFFER, p->height);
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
    int ok = !j       ? modes(&p->mode, r, y)
             : j == 1 ? coeffs(&p->coeff, r, y, p->tab)
                      : recon(p->out, p->io, r, y);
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

#include "lossy/partitions.h"
static int pipeline(VP8Decoder* d, VP8Io* io, int threads, const Lookup* tab, uint8_t* mem) {
  const int w = d->mb_w, h = d->mb_h;
  if (threads == 1 || h < 3 || w * h < 80) return serial(d, io, tab);
  const size_t count = (BUFFER - 1) * w;
  if (!mem) return serial(d, io, tab);
  Pipeline stack;
  Pipeline* p = &stack;
  p->mode = p->coeff = *d;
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
  for (int j = 0; j < 3; j++) {
    atomic_init(&p->stages[j].done, 0);
  }
  if (!tab || !d->num_parts_minus_one || !wave(p, threads))
    qw_apply(2, ^(size_t k) {
      const int prev = k == 0 ? 1 : 2;
      while (completed(p, 2) < h && !atomic_load_explicit(&p->error, memory_order_relaxed)) {
        if (task(p, prev)) continue;
        if (prev != 1 && task(p, 1)) continue;
        if (prev != 2 && task(p, 2)) continue;
        if (!task(p, 0)) qw_relax();
      }
    });
  return !atomic_load(&p->error);
}
