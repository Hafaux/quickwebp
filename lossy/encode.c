/* Copyright 2011 Google Inc. All Rights Reserved.
 * Adapted for QuickWebP. See third_party/libwebp/COPYING and PATENTS. */

// Reuse the pinned private setup, segmentation and frame completion routines.
// Only these translation units are included here. The build skips their
// standalone objects so there is exactly one copy in the shared library.
#include <stdatomic.h>

#include "lossy/codec.h"
#include "lossy/parallel.h"
#include "src/enc/webp_enc.c"
#define GetPSNR GetPSNRFrame
#include "src/enc/frame_enc.c"
#undef GetPSNR
#include "src/enc/analysis_enc.c"

#include "lossy/analysis.h"
#undef MAX_ALPHA
#define clip qclip_cost
#include "src/enc/quant_enc.c"
#undef clip
#include "lossy/reconstruct.h"

int qw_to_yuva(WebPPicture* pic, const uint8_t* src, size_t stride,
               int threads);
int qw_alpha(VP8Encoder* enc, int threads);

// At most 25 blocks of 16 coefficients. Each coefficient uses up to
// three symbols and an EOB can only replace unused coefficients.
enum { MAX_TOKENS = 25 * 16 * 3 };
typedef struct {
  VP8ModeScore rd;
  uint32_t nz[3];  // left, top, and the previous intra16 DC on this row
} Macro;

typedef struct {
  _Atomic int done;
  uint16_t* sym;
  size_t used;
  uint8_t pad[104];  // isolate the per-row progress counter
} Row;
#include "lossy/entropy.h"
#include "lossy/modes.h"

// One row trails the row above by two blocks. Intra4 prediction reads
// top-right samples too. This also keeps writers away from all reads of the
// previous row's nz, prediction and boundary arrays. Claim rows dynamically:
// dispatch_apply is allowed to run all its jobs on the calling thread.
static int transform(VP8Encoder* enc, uint16_t* a, SymPart* parts, int jobs,
                     Row* rows, VP8EncIterator* iters, int first, int end,
                     size_t capacity) {
  const int w = enc->mb_w;
  // Reserve space for one worst-case row per worker on big frames.
  // Retain only actual symbols once the row is complete.
  __block _Atomic size_t offset = (size_t)jobs * w * MAX_TOKENS;
  for (int y = first; y < end; y++) atomic_init(&rows[y].done, 0);
  __block _Atomic int next = first;
  qw_apply(jobs, ^(size_t i) {
    VP8EncIterator* it = iters + i;
    SymPart* s = parts + i;
    Macro mb;
    Macro* m = &mb;
    for (;;) {
      int y = atomic_fetch_add_explicit(&next, 1, memory_order_relaxed);
      if (y >= end) break;
      VP8IteratorSetRow(it, y);
      Row* r = rows + y;
      uint16_t* d = r->sym =
          a + (capacity ? (int)i : y - first) * w * MAX_TOKENS;
      unsigned dc = 0;
      for (int x = 0; x < w; x++) {
        if (y > first)
          while (atomic_load_explicit(&r[-1].done, memory_order_acquire) <
                 qw_min(w, x + 2))
            qw_relax();
        VP8IteratorImport(it, NULL);
        fast_mb(it, &m->rd);
        m->nz[0] = it->nz[-1];
        m->nz[1] = it->nz[0];
        m->nz[2] = dc;
        if (it->mb->type) dc = m->rd.nz >> 24;
        it->nz[0] = m->rd.nz | (!it->mb->type ? (m->nz[1] & (1 << 24)) : 0);
        VP8IteratorSaveBoundary(it);
        atomic_store_explicit(&r->done, x + 1, memory_order_release);
        if (m->rd.nz)
          d = emit_macro(s, d, m, it->mb->type);
        else
          s->skips++;
        if (x + 1 < w) VP8IteratorNext(it);
      }
      r->used = (size_t)(d - r->sym);
      s->used += r->used;
      if (capacity) {
        size_t pos =
            atomic_fetch_add_explicit(&offset, r->used, memory_order_relaxed);
        if (pos + r->used <= capacity) {
          memcpy(a + pos, r->sym, r->used * sizeof(*a));
          r->sym = a + pos;
        }
      }
    }
  });
  return !capacity ||
         atomic_load_explicit(&offset, memory_order_relaxed) <= capacity;
}

// Small frames reserve a worst-case slice per row. Above the budget,
// pack the completed rows. Only replay if the packed symbols still do
// not fit. The replay uses stripes aligned with the partition count.
enum { BLOCK_BUDGET = 32768 };

static int core(VP8Encoder* enc, int threads, wll_mem* mem) {
  const int w = enc->mb_w, h = enc->mb_h, n = w * h;
  const int p = n <= 80 || h < 2    ? 1
                : n <= 160 || h < 4 ? 2
                : n <= 360 || h < 8 ? 4
                                    : 8;
  enc->num_parts = p;
  VP8SetSegmentParams(enc, enc->config->quality);
  SetSegmentProbas(enc);
  const int stripe = qw_min(h, BLOCK_BUDGET / (p * w) * p);
  const size_t capacity = (size_t)qw_min(n, BLOCK_BUDGET) * MAX_TOKENS;
  const int k =
      qw_min(stripe, qw_min(qw_max(1, w / 2), qw_workers(threads, n, 30)));
  const int jobs = qw_min(threads, p);
  uint16_t* a = wll_mem_alloc(mem, capacity * sizeof(*a));
  Row* rows = wll_mem_alloc(mem, h * sizeof(*rows));
  VP8EncIterator* iters = wll_mem_alloc(mem, k * sizeof(*iters));
  SymPart* parts = wll_mem_calloc(mem, k, sizeof(*parts));
  const void* table[QEND];
  const void** tab = table;
  void* steps = NULL;
  QBits states[8] = {{0}};
  QBits* bits = states;
  int results[8];
  int* status = results;
  int ok = rows && iters && a && parts;
  for (int i = 0; i < p; i++) bits[i].r = 255;
  if (ok) {
    for (int i = 0; i < k; i++) VP8IteratorInit(enc, iters + i);
    int replay = !transform(enc, a, parts, k, rows, iters, 0, h,
                            n > BLOCK_BUDGET ? capacity : 0);
    enc->proba.nb_skip = 0;
    for (int i = 0; i < k; i++) enc->proba.nb_skip += parts[i].skips;
    // Skipped blocks have no coefficient tokens. Omit the skip map
    // entirely when every block contains at least one coefficient.
    if (enc->proba.nb_skip) {
      enc->proba.use_skip_proba = 1;
      enc->proba.skip_proba = CalcSkipProba(enc->proba.nb_skip, n);
    }
    steps = qmerge(enc, parts, k, tab, mem, jobs);
    ok = steps != NULL;
    if (replay)
      for (int i = 0; i < k; i++) VP8IteratorInit(enc, iters + i);
    const int step = replay ? stripe : h;
    for (int first = 0; ok && first < h; first += step) {
      const int end = qw_min(first + step, h);
      if (replay) transform(enc, a, parts, k, rows, iters, first, end, 0);
      qw_apply(jobs, ^(size_t slot) {
        for (int i = slot; i < p; i += jobs)
          status[i] = qout(enc->parts + i, bits + i, parts[0].simple, rows,
                           first + i, end, p, tab, end == h);
      });
      for (int i = 0; i < p; i++) ok &= status[i];
    }
  }
  if (ok) ok = PostLoopFinalize(iters, 1);
  for (int i = 0; i < p; i++) free(bits[i].base);
  wll_mem_free(mem, steps);
  wll_mem_free(mem, parts);
  wll_mem_free(mem, iters);
  wll_mem_free(mem, rows);
  wll_mem_free(mem, a);
  return ok;
}

static int frame(const WebPConfig* config, WebPPicture* pic, int threads,
                 wll_mem* mem) {
  VP8Encoder* enc = InitVP8Encoder(config, pic);
  if (!enc) return 0;
  __block int mask = 1;
  dispatch_queue_t q = NULL;
  const int p =
      enc->has_alpha && threads > 1 && pic->width * pic->height >= 16384
          ? (threads + 3) / 4
          : 0;
  if (p) {
    q = qw_queue("quickwebp.encode.alpha");
    if (q)
      dispatch_async(q, ^{
        mask = qw_alpha(enc, p);
      });
  }
  const int color_threads = q ? threads - p : threads;
  int ok = analysis(enc, color_threads) && core(enc, color_threads, mem);
  if (q) {
    dispatch_sync(q, ^{
                  });
    dispatch_release(q);
  } else if (ok && enc->has_alpha)
    mask = qw_alpha(enc, threads);
  ok = ok && mask && VP8EncWrite(enc);
  if (!ok) VP8EncFreeBitWriters(enc);
  ok &= DeleteVP8Encoder(enc);
  return ok;
}

// The first RIFF write gives the exact output length, including ALPH.
// Reserve it once to avoid reallocating and copying all prior partitions.
static int qwrite(const uint8_t* src, size_t size, const WebPPicture* pic) {
  WebPMemoryWriter* wr = pic->custom_ptr;
  if (!wr->mem) {
    if (size < 8) return 0;
    uint32_t len;
    memcpy(&len, src + 4, sizeof(len));
    wr->max_size = (size_t)len + 8;
    wr->mem = malloc(wr->max_size);
    if (!wr->mem) return 0;
  }
  if (size > wr->max_size - wr->size) return 0;
  if (size) memcpy(wr->mem + wr->size, src, size);
  wr->size += size;
  return 1;
}

wll_status qw_vp8_encode(wll_mem* mem, int workers, const uint8_t* rgba,
                         int width, int height, size_t stride, int quality,
                         uint8_t** out, size_t* out_size) {
  if (!out || !out_size) return WLL_ERR_INVALID_ARG;
  *out = NULL;
  *out_size = 0;
  if (!rgba || width < 1 || height < 1 || width > WLL_LOSSY_MAX_DIMENSION ||
      height > WLL_LOSSY_MAX_DIMENSION || stride < (size_t)width * 4 ||
      stride > SIZE_MAX / (size_t)height || quality < 0 || quality > 100)
    return WLL_ERR_INVALID_ARG;
  WebPConfig config;
  WebPPicture pic;
  WebPMemoryWriter wr;
  if (!WebPConfigInit(&config) || !WebPPictureInit(&pic))
    return WLL_ERR_UNSUPPORTED;
  config.quality = (float)quality;
  config.method = 0;
  pic.width = width;
  pic.height = height;
  pic.writer = qwrite;
  pic.custom_ptr = &wr;
  WebPMemoryWriterInit(&wr);
  const int threads = qw_min(workers, 8);
  int ok = qw_to_yuva(&pic, rgba, stride, threads) &&
           frame(&config, &pic, threads, mem);
  WebPPictureFree(&pic);
  if (!ok) {
    WebPMemoryWriterClear(&wr);
    return pic.error_code == VP8_ENC_ERROR_PARTITION0_OVERFLOW ||
                   pic.error_code == VP8_ENC_ERROR_PARTITION_OVERFLOW ||
                   pic.error_code == VP8_ENC_ERROR_FILE_TOO_BIG
               ? WLL_ERR_LIMIT
               : WLL_ERR_OUT_OF_MEMORY;
  }
  *out = wr.mem;
  *out_size = wr.size;
  return WLL_OK;
}
