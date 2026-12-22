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

int qw_to_yuva(WebPPicture* pic, const uint8_t* src, size_t stride,
               int threads);
int qw_alpha(VP8Encoder* enc, int threads);

typedef struct {
  VP8ModeScore rd;
  uint32_t nz[3];  // left, top, and the previous intra16 DC on this row
} Macro;

#include "lossy/entropy.h"

typedef struct {
  _Atomic int done;
  uint8_t pad[124];
} Row;

// One row trails the row above by two blocks. Intra4 prediction reads
// top-right samples too. This also keeps writers away from all reads of the
// previous row's nz, prediction and boundary arrays. Claim rows dynamically:
// dispatch_apply is allowed to run all its jobs on the calling thread.
static void transform(VP8Encoder* enc, Macro* a, int jobs, Row* rows,
                      VP8EncIterator* iters, int first, int end) {
  const int w = enc->mb_w;
  for (int y = first; y < end; y++) atomic_init(&rows[y].done, 0);
  __block _Atomic int next = first;
  qw_apply(jobs, ^(size_t i) {
    VP8EncIterator* it = iters + i;
    for (;;) {
      int y = atomic_fetch_add_explicit(&next, 1, memory_order_relaxed);
      if (y >= end) break;
      VP8IteratorSetRow(it, y);
      Row* r = rows + y;
      Macro* m = a + (y - first) * w;
      unsigned dc = 0;
      for (int x = 0; x < w; x++, m++) {
        if (y > first)
          while (atomic_load_explicit(&r[-1].done, memory_order_acquire) <
                 qw_min(w, x + 2))
            qw_relax();
        VP8IteratorImport(it, NULL);
        VP8Decimate(it, &m->rd, RD_OPT_NONE);
        m->nz[0] = it->nz[-1];
        m->nz[1] = it->nz[0];
        m->nz[2] = dc;
        if (it->mb->type) dc = m->rd.nz >> 24;
        it->nz[0] = m->rd.nz | (!it->mb->type ? (m->nz[1] & (1 << 24)) : 0);
        VP8IteratorSaveBoundary(it);
        if (x + 1 < w) VP8IteratorNext(it);
        atomic_store_explicit(&r->done, x + 1, memory_order_release);
      }
    }
  });
}

// Keep the expensive coefficient and symbol buffers bounded on large
// canvases. A single stripe only transforms each block once. Larger images
// repeat the transform after collecting statistics across the whole frame.
enum { BLOCK_BUDGET = 16384 };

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
  const int passes = stripe < h ? 2 : 1;
  const int k =
      qw_min(stripe, qw_min(qw_max(1, w / 2), qw_workers(threads, n, 30)));
  const int jobs = qw_min(threads, p);
  Macro* a = wll_mem_alloc(mem, (size_t)w * stripe * sizeof(*a));
  Row* rows = wll_mem_alloc(mem, h * sizeof(*rows));
  VP8EncIterator* iters = wll_mem_alloc(mem, k * sizeof(*iters));
  SymPart* parts = wll_mem_calloc(mem, p, sizeof(*parts));
  QWord table[QEND];
  QWord* tab = table;
  QBits states[8] = {{0}};
  QBits* bits = states;
  int results[8];
  int* status = results;
  int ok = rows && iters && a && parts;
  for (int i = 0; ok && i < p; ++i) {
    SymPart* s = parts + i;
    const size_t est = 60 + 8 * (int)enc->config->quality;
    s->cap = (size_t)w * ((stripe - i + p - 1) / p) * est + 8192;
    s->sym = wll_mem_alloc(mem, s->cap * sizeof(*s->sym));
    ok = s->sym != NULL;
    bits[i].r = 255;
  }
  // With multiple stripes, skip flags must be chosen before tallying.
  // Empty blocks can always be signalled by a flag, even at probability 255.
  enc->proba.use_skip_proba = passes > 1;
  enc->proba.nb_skip = 0;
  for (int pass = 0; ok && pass < passes; ++pass) {
    for (int i = 0; i < k; ++i) VP8IteratorInit(enc, iters + i);
    for (int first = 0; ok && first < h; first += stripe) {
      const int end = qw_min(h, first + stripe);
      transform(enc, a, k, rows, iters, first, end);
      if (!pass) {
        for (int j = first * w; j < end * w; ++j)
          enc->proba.nb_skip += enc->mb_info[j].skip;
        if (passes == 1)
          FinalizeSkipProba(enc);
        else if (end == h)
          enc->proba.skip_proba = CalcSkipProba(enc->proba.nb_skip, n);
      }
      qw_apply(jobs, ^(size_t slot) {
        for (int i = slot; i < p; i += jobs)
          status[i] = qtally(parts + i, enc, a, i, first, end);
      });
      for (int i = 0; i < p; ++i) ok &= status[i];
      if (!ok) break;
      if (!pass && end == h) qmerge(enc, parts, tab);
      if (pass + 1 == passes) {
        qw_apply(jobs, ^(size_t slot) {
          for (int i = slot; i < p; i += jobs)
            status[i] =
                qout(enc->parts + i, bits + i, parts + i, tab, end == h);
        });
        for (int i = 0; i < p; ++i) ok &= status[i];
      }
    }
  }
  if (ok) ok = PostLoopFinalize(iters, 1);
  if (parts)
    for (int i = 0; i < p; ++i) {
      free(bits[i].base);
      wll_mem_free(mem, parts[i].sym);
    }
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
  pic.writer = WebPMemoryWrite;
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
