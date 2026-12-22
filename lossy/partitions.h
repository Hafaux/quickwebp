// Token partition i supplies rows i, i+n, i+2n, ... . At most n rows
// may be live. Within that window a worker can take any row whose top
// context is ready. Save a partially decoded row before yielding so that
// one thread can complete the entire pipeline under scheduler pressure.
typedef struct {
  _Atomic int done;
  Reader q;
  VP8MB left;
  char pad[64];
} WaveRow;
typedef struct {
  Pipeline* pipe;
  WaveRow* rows;
  VP8MB* top;
  Reader part[8];
  int w, h, n;
} Wave;
static inline int remain(Wave* g, int y) {
  return y ? (atomic_load_explicit(&g->rows[y - 1].done, memory_order_acquire) & (BUSY - 1)) : g->w;
}
static inline int wavejob(Wave* g, VP8Decoder* d) {
  Pipeline* p = g->pipe;
  const int base = completed(p, 1);
  const int last = qw_min(base + g->n, completed(p, 0));
  for (int y = base; y < last; y++) {
    WaveRow* r = g->rows + y;
    int x = atomic_load_explicit(&r->done, memory_order_relaxed);
    if (x >= BUSY || x >= g->w) continue;
    int limit = remain(g, y);
    if (x >= limit) {
      if (limit == 0) return 0;
      continue;
    }
    if (!atomic_compare_exchange_strong_explicit(&r->done, &x, x + BUSY, memory_order_acquire,
                                                 memory_order_relaxed))
      continue;
    const int i = y & (g->n - 1);
    Reader q = x ? r->q : g->part[i];
    QRow slot = p->rows[y % BUFFER];
    d->mb_data = slot.blocks;
    d->f_info = slot.filters;
    d->mb_y = y;
    d->mb_info[-1] = x ? r->left : (VP8MB){0};
    for (;;) {
      do {
        d->mb_x = x;
        d->mb_info[x] = g->top[x];
        if (!read_macro(d, &q)) {
          atomic_store(&p->error, 1);
          return 1;
        }
        g->top[x] = d->mb_info[x];
        if (++x < g->w) atomic_store_explicit(&r->done, x + BUSY, memory_order_release);
      } while (x < limit);
      if (x == g->w) break;
      limit = remain(g, y);
      if (x == limit) break;
    }
    if (x == g->w)
      g->part[i] = q;
    else {
      r->q = q;
      r->left = d->mb_info[-1];
    }
    // A row releases its token reader before its successor can start
    // using that partition. Publish the completion before scanning for
    // a contiguous set of rows ready for reconstruction.
    atomic_store_explicit(&r->done, x, x == g->w ? memory_order_seq_cst : memory_order_release);
    if (x == g->w) {
      _Atomic int* cnt = &p->stages[1].done;
      int done = atomic_load(cnt);
      while (done < g->h && atomic_load(&g->rows[done].done) == g->w) {
        if (!atomic_compare_exchange_strong(cnt, &done, done + 1)) continue;
        ++done;
      }
    }
    return 1;
  }
  return 0;
}
static int wave(Pipeline* p, int threads) {
  const int w = p->coeff.mb_w, h = p->height, n = p->coeff.num_parts_minus_one + 1;
  Wave wave;
  Wave* g = &wave;
  g->pipe = p;
  g->w = w;
  g->h = h;
  g->n = n;
  g->rows = calloc(h, sizeof(*g->rows));
  if (!g->rows) return 0;
  g->top = p->coeff.mb_info;
  for (int y = 0; y < h; ++y) atomic_init(&g->rows[y].done, 0);
  for (int i = 0; i < n; ++i) {
    g->part[i] = from_br(&p->coeff.parts[i]);
    g->part[i].tab = p->tab;
  }
  const int count = qw_min(threads, qw_min(n + 2, w * h < 600 ? 4 : 6));
  __block _Atomic int live = count;
  qw_apply(count, ^(size_t k) {
    prepare_coefficients(p, k);
    VP8Decoder local = p->coeff;
    VP8MB info[1 + (WLL_LOSSY_MAX_DIMENSION + 15) / 16];
    local.mb_info = info + 1;
    while (completed(p, 3) < h && !atomic_load_explicit(&p->error, memory_order_relaxed)) {
      if (k == 1 && task(p, 2)) continue;
      if (k == 2 && task(p, 0)) continue;
      if (k == 3 && task(p, 3)) continue;
      if (wavejob(g, &local)) continue;
      if (task(p, 2)) continue;
      if (task(p, 3)) continue;
      if (task(p, 0)) continue;
      // Only retire idle workers. Once the last few coefficient rows are
      // in flight, further readers would spin until reconstruction ends.
      // Keep at least one worker to drain every remaining pipeline stage.
      const int left = h - completed(p, 1);
      if (left < count) {
        int cur = atomic_load_explicit(&live, memory_order_relaxed);
        if (cur > qw_max(1, left) &&
            atomic_compare_exchange_strong_explicit(&live, &cur, cur - 1,
                                                    memory_order_relaxed,
                                                    memory_order_relaxed))
          break;
      }
      qw_relax();
    }
  });
  free(g->rows);
  return 1;
}
