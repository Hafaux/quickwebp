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

int qw_to_yuva(WebPPicture* pic, const uint8_t* src, size_t stride, int threads,
               int dense);
int qw_alpha(VP8Encoder* enc, int threads, int dense);

// At most 25 blocks of 16 coefficients. Each coefficient uses up to
// three symbols and an EOB can only replace unused coefficients.
enum { MAX_TOKENS = 25 * 16 * 3 };
// A normal frame can exceed VP8's fixed-size index fields. First change
// only its representation. If the modes themselves do not fit, retry with
// larger prediction blocks while retaining the requested quantizer setting.
typedef enum { NORMAL, NO_UPDATES, INTRA16, DC_ONLY } Plan;
typedef struct {
  VP8ModeScore rd;
  uint32_t nz[3];  // left, top, and the previous intra16 DC on this row
} Macro;

typedef struct {
  _Atomic int done;
  uint16_t* sym;
  size_t used;
  unsigned dc;
  uint8_t pad[100];  // isolate the per-row progress counter
} Row;
#include "lossy/entropy.h"
#include "lossy/coverage.h"
#include "lossy/dense.h"
#include "lossy/modes.h"
#include "src/enc/syntax_enc.c"

// One row trails the row above by two blocks. Intra4 prediction reads
// top-right samples too. This also keeps writers away from all reads of the
// previous row's nz, prediction and boundary arrays. Claim rows dynamically:
// dispatch_apply is allowed to run all its jobs on the calling thread.
static int transform(VP8Encoder* enc, uint16_t* a, SymPart* parts, int jobs,
                     Row* rows, VP8EncIterator* iters, int first, int end,
                     size_t capacity, Plan plan, int dense,
                     const uint16_t* hidden) {
  const int w = enc->mb_w;
  // Reserve space for one worst-case row per worker on big frames.
  // Retain only actual symbols once the row is complete.
  __block _Atomic size_t offset = (size_t)jobs * w * MAX_TOKENS;
  for (int y = first; y < end; y++) atomic_init(&rows[y].done, 0);
  // [base, base + jobs) has distinct iterator and scratch slots. A worker
  // holds a row only while it can make progress. When the preceding row
  // falls behind, publish the cursor and let any worker resume. This also
  // keeps work moving when the scheduler preempts one of the callers.
  __block _Atomic int base = first;
  __block _Atomic int live = jobs;
  // Low bits count ready macroblocks, even while the row is held.
  enum { HELD = 65536 };
  qw_apply(jobs, ^(size_t i) {
    SymPart* s = parts + i;
    Macro mb;
    Macro* m = &mb;
    unsigned idle = 0;
    for (;;) {
      int start = atomic_load_explicit(&base, memory_order_acquire);
      if (start >= end) break;
      int stop = qw_min(start + jobs, end);
      int y = start, x = 0;
      for (; y < stop; y++) {
        Row* r = rows + y;
        x = atomic_load_explicit(&r->done, memory_order_relaxed);
        if (x >= w) continue;
        if (y > start) {
          int limit = atomic_load_explicit(&r[-1].done, memory_order_acquire) &
                      (HELD - 1);
          if (!limit) {
            y = stop;
            break;
          }
          if (limit < qw_min(w, x + 2)) continue;
        }
        if (atomic_compare_exchange_strong_explicit(&r->done, &x, x + HELD,
                                                    memory_order_acquire,
                                                    memory_order_relaxed))
          break;
      }
      if (y == stop) {
        int rem = end - start;
        int cur = atomic_load_explicit(&live, memory_order_relaxed);
        if (rem < cur && cur > 1 &&
            atomic_compare_exchange_strong_explicit(&live, &cur, cur - 1,
                                                    memory_order_relaxed,
                                                    memory_order_relaxed))
          break;
        if (++idle >= 4) {
          qw_yield();
          idle = 0;
        } else
          qw_relax();
        continue;
      }
      idle = 0;
      Row* r = rows + y;
      int j = (y - first) % jobs;
      VP8EncIterator* it = iters + j;
      if (x == 0) {
        VP8IteratorSetRow(it, y);
        r->sym = a + (capacity ? j : y - first) * w * MAX_TOKENS;
        r->used = 0;
        r->dc = 0;
      }
      uint16_t* d = r->sym + r->used;
      unsigned dc = r->dc;
      int prev_limit =
          y > start ? (atomic_load_explicit(&r[-1].done, memory_order_acquire) &
                       (HELD - 1))
                    : w;
      do {
        const uint16_t clear = hidden ? hidden[y * w + x] : 0;
        if (clear == UINT16_MAX) {
          clear_mb(it, &m->rd);
        } else {
          import_interior_mb(it);
          if (dense)
            dense_mb(it, &m->rd, plan < INTRA16, plan == DC_ONLY, dc, clear);
          else
            fast_mb(it, &m->rd, plan == DC_ONLY);
        }
        m->nz[0] = it->nz[-1];
        m->nz[1] = it->nz[0];
        m->nz[2] = dc;
        if (it->mb->type) dc = m->rd.nz >> 24;
        it->nz[0] = m->rd.nz | (!it->mb->type ? (m->nz[1] & (1 << 24)) : 0);
        VP8IteratorSaveBoundary(it);
        atomic_store_explicit(&r->done, HELD + x + 1, memory_order_release);
        if (m->rd.nz || plan == NO_UPDATES || plan == DC_ONLY)
          d = emit_macro(s, d, m, it->mb->type);
        else
          s->skips++;
        ++x;
        if (x == w) break;
        VP8IteratorNext(it);
        if (prev_limit < w && prev_limit < qw_min(w, x + 2)) {
          prev_limit = atomic_load_explicit(&r[-1].done, memory_order_acquire) &
                       (HELD - 1);
          if (prev_limit < qw_min(w, x + 2)) break;
        }
      } while (1);
      s->used += (size_t)(d - (r->sym + r->used));
      r->used = (size_t)(d - r->sym);
      if (x < w) {
        r->dc = dc;
        atomic_store_explicit(&r->done, x, memory_order_release);
        continue;
      }
      if (capacity) {
        size_t pos =
            atomic_fetch_add_explicit(&offset, r->used, memory_order_relaxed);
        if (pos + r->used <= capacity) {
          memcpy(a + pos, r->sym, r->used * sizeof(*a));
          r->sym = a + pos;
        }
      }
      atomic_store(&r->done, w);
      // Reuse a slot only after the row's token copy has finished.
      int done = atomic_load(&base);
      while (done < end && atomic_load(&rows[done].done) == w) {
        if (atomic_compare_exchange_strong(&base, &done, done + 1)) ++done;
      }
    }
  });
  return !capacity ||
         atomic_load_explicit(&offset, memory_order_relaxed) <= capacity;
}

// Small frames reserve a worst-case slice per row. Above the budget,
// pack the completed rows. Only replay if the packed symbols still do
// not fit. The replay uses stripes aligned with the partition count.
#ifndef QW_TOKEN_BLOCKS
#define QW_TOKEN_BLOCKS 32768
#endif
enum { BLOCK_BUDGET = QW_TOKEN_BLOCKS };
_Static_assert(BLOCK_BUDGET >= 8 * ((WLL_LOSSY_MAX_DIMENSION + 15) / 16),
               "room for one row per partition");

static int mode_partition(VP8Encoder* enc, size_t* bytes) {
  if (!GeneratePartition0(enc)) return 0;
  *bytes = VP8BitWriterSize(&enc->bw);
  if (*bytes >= VP8_MAX_PARTITION0_SIZE)
    return WebPEncodingSetError(enc->pic, VP8_ENC_ERROR_PARTITION0_OVERFLOW);
  return 1;
}

static int core(VP8Encoder* enc, int threads, wll_mem* mem, Plan plan,
                int single, size_t* mode_bytes, int available, int dense,
                int block_budget) {
  const int w = enc->mb_w, h = enc->mb_h, n = w * h;
  const int p = single || n <= 80 || h < 2 ? 1
                : n <= 160 || h < 4        ? 2
                : n <= 360 || h < 8        ? 4
                                           : 8;
  if (plan >= INTRA16) {
    for (int i = 0; i < n; ++i) {
      enc->mb_info[i].type = 1;
      if (plan == DC_ONLY) enc->mb_info[i].uv_mode = 0;
    }
  }
  enc->num_parts = p;
  uint16_t* hidden = NULL;
  if (dense && enc->has_alpha) {
    hidden = wll_mem_alloc(mem, (size_t)n * sizeof(*hidden));
    if (!hidden)
      return WebPEncodingSetError(enc->pic, VP8_ENC_ERROR_OUT_OF_MEMORY);
    coverage(enc, hidden, threads, plan < INTRA16 && enc->config->quality < 85);
  }
  VP8SetSegmentParams(enc, enc->config->quality);
  SetSegmentProbas(enc);
  const int stripe = qw_min(h, block_budget / (p * w) * p);
  const size_t capacity = (size_t)qw_min(n, block_budget) * MAX_TOKENS;
  // Top-right dependencies give a critical path of w + 2 * (h - 1).
  // Allow one extra row to absorb uneven work across columns.
  const int parallel = qw_min((w + 1) / 2, n / (w + 2 * h - 2) + 1);
  const int k =
      qw_min(stripe, qw_min(parallel, qw_workers(threads, n, dense ? 16 : 48)));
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
    int replay =
        !transform(enc, a, parts, k, rows, iters, 0, h,
                   n > block_budget ? capacity : 0, plan, dense, hidden);
    enc->proba.nb_skip = 0;
    size_t symbols = 0;
    for (int i = 0; i < k; i++) {
      enc->proba.nb_skip += parts[i].skips;
      symbols += parts[i].used;
    }
    // Skipped blocks have no coefficient tokens. Omit the skip map
    // entirely when every block contains at least one coefficient.
    if (enc->proba.nb_skip) {
      enc->proba.use_skip_proba = 1;
      enc->proba.skip_proba = CalcSkipProba(enc->proba.nb_skip, n);
    }
    steps = qmerge(enc, parts, k, tab, mem, jobs, plan != NO_UPDATES);
    ok = steps != NULL;
    // Let long partitions occupy separate cores when possible. For shorter
    // streams, sharing a writer saves dispatches and overlaps lookup latency.
    // Count symbols instead of pixels so uniform areas cost very little.
    enum { SYMBOLS_PER_WRITER = 96 * 1024 };
    const int pair =
        p > 1 && (jobs < p || symbols < (size_t)p * SYMBOLS_PER_WRITER);
    const int groups = pair ? p / 2 : p;
    const int writers = qw_min(jobs, groups);
    // A replay rewrites the prediction modes, so finish the header
    // before rewinding the iterators. Otherwise it can run alongside
    // token output when an additional worker is available.
    const int concurrent = !replay && n >= 512 && available > writers;
    __block int header_ok = 1;
    if (ok) {
      VP8AdjustFilterStrength(iters);
      if (!concurrent) ok = mode_partition(enc, mode_bytes);
    }
    if (ok && replay)
      for (int i = 0; i < k; i++) VP8IteratorInit(enc, iters + i);
    const int step = replay ? stripe : h;
    for (int first = 0; ok && first < h; first += step) {
      const int end = qw_min(first + step, h);
      if (replay)
        transform(enc, a, parts, k, rows, iters, first, end, 0, plan, dense,
                  hidden);
      qw_apply(writers + concurrent, ^(size_t slot) {
        if (slot == (size_t)writers) {
          header_ok = mode_partition(enc, mode_bytes);
          return;
        }
        for (int group = slot; group < groups; group += writers) {
          const int i = pair ? 2 * group : group;
          status[group] = qout(enc->parts + i, bits + i, rows, first + i, end, p,
                               tab, pair, end == h);
        }
      });
      for (int i = 0; i < groups; i++) ok &= status[i];
      ok &= header_ok;
    }
  }
  for (int i = 0; i < p; i++) free(bits[i].base);
  wll_mem_free(mem, steps);
  wll_mem_free(mem, parts);
  wll_mem_free(mem, iters);
  wll_mem_free(mem, rows);
  wll_mem_free(mem, a);
  wll_mem_free(mem, hidden);
  return ok;
}

// Assemble the already finalized partitions. Only non-final partitions
// need length fields in the index.
static int pack_frame(VP8Encoder* enc) {
  WebPPicture* pic = enc->pic;
  int p = enc->num_parts;
  const size_t size0 = VP8BitWriterSize(&enc->bw);
  size_t vp8 = VP8_FRAME_HEADER_SIZE + size0 + 3 * (p - 1);

  for (int i = 0; i < p; i++) {
    size_t bytes = VP8BitWriterSize(enc->parts + i);
    if (i + 1 < p && bytes >= VP8_MAX_PARTITION_SIZE)
      return WebPEncodingSetError(pic, VP8_ENC_ERROR_PARTITION_OVERFLOW);
    vp8 += bytes;
  }

  const size_t pad = vp8 & 1;
  vp8 += pad;
  size_t riff = TAG_SIZE + CHUNK_HEADER_SIZE + vp8;
  if (IsVP8XNeeded(enc)) riff += CHUNK_HEADER_SIZE + VP8X_CHUNK_SIZE;
  if (enc->has_alpha)
    riff +=
        CHUNK_HEADER_SIZE + enc->alpha_data_size + (enc->alpha_data_size & 1);
  if (riff > 0xfffffffeU)
    return WebPEncodingSetError(pic, VP8_ENC_ERROR_FILE_TOO_BIG);
  if (!PutWebPHeaders(enc, size0, vp8, riff) ||
      !pic->writer(VP8BitWriterBuf(&enc->bw), size0, pic) ||
      !EmitPartitionsSize(enc, pic))
    return 0;
  for (int i = 0; i < p; i++) {
    const VP8BitWriter* part = enc->parts + i;
    if (!pic->writer(VP8BitWriterBuf(part), VP8BitWriterSize(part), pic))
      return 0;
  }
  if (pad && !PutPaddingByte(pic)) return 0;
  const WebPMemoryWriter* wr = pic->custom_ptr;
  return wr->size == wr->max_size;
}

static int frame(const WebPConfig* config, WebPPicture* pic, int threads,
                 wll_mem* mem, Plan plan, int single, size_t* mode_bytes,
                 int dense, int block_budget) {
  WebPConfig preset = *config;
  if (dense) {
    // At moderate quality the 4x4 search adapts to local activity.
    // Skip the separate image analysis. Only transparency edges can
    // add a segment here. Finer quantizers use the full spatial analysis.
    if (preset.quality < 85) preset.segments = 1;
    preset.filter_strength = 82;
  }
  VP8Encoder* enc = InitVP8Encoder(&preset, pic);
  if (!enc) return 0;
  __block int mask = 1;
  dispatch_queue_t q = NULL;
  const int p =
      enc->has_alpha && threads > 1 && pic->width * pic->height >= 16384
          ? (qw_min(16, threads) + 3) / 4
          : 0;
  if (p) {
    q = qw_queue("quickwebp.encode.alpha");
    if (q)
      dispatch_async(q, ^{
        mask = qw_alpha(enc, p, dense);
      });
  }
  const int available = threads - (q ? p : 0);
  const int color_threads = qw_min(available, 12);
  const int uniform = dense && preset.segments == 1;
  if (uniform) {
    ResetAllMBInfo(enc);
    enc->uv_alpha = MID_ALPHA;
  }
  int ok = (uniform || analysis(enc, color_threads, mem)) &&
           core(enc, color_threads, mem, plan, single, mode_bytes, available,
                dense, block_budget);
  if (q) {
    dispatch_sync(q, ^{
                  });
    dispatch_release(q);
  } else if (ok && enc->has_alpha)
    mask = qw_alpha(enc, threads, dense);
  ok = ok && mask && pack_frame(enc);
  VP8EncFreeBitWriters(enc);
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

wll_status qw_vp8_encode_mode(wll_mem* mem, int workers, const uint8_t* rgba,
                              int width, int height, size_t stride, int quality,
                              int dense, uint8_t** out, size_t* out_size) {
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
  const int threads = qw_min(workers, 12);
  int ok = qw_to_yuva(&pic, rgba, stride, threads, dense);
  Plan plan = NORMAL;
  int single = 0;
  size_t bytes = 0;
  while (ok) {
    if (frame(&config, &pic, workers, mem, plan, single, &bytes, dense,
              BLOCK_BUDGET))
      break;
    WebPMemoryWriterClear(&wr);
    if (pic.error_code == VP8_ENC_ERROR_PARTITION_OVERFLOW && !single) {
      // Only non-final partitions have a 24-bit length. Put all tokens
      // in the last one, with exactly the same reconstructed image.
      single = 1;
    } else if (pic.error_code == VP8_ENC_ERROR_PARTITION0_OVERFLOW &&
               plan < DC_ONLY) {
      const size_t n = (size_t)((width + 15) / 16) * ((height + 15) / 16);

      // The update flags and the optional skip map are dispensable.
      // Avoid that retry if the modes alone are already too large.
      if (plan == NORMAL &&
          bytes < VP8_MAX_PARTITION0_SIZE + 2048 + (n + 6) / 7)
        plan = NO_UPDATES;
      else if (plan < INTRA16)
        plan = INTRA16;
      else {
        plan = DC_ONLY;
        config.segments = 1;
      }
    } else {
      ok = 0;
      break;
    }
    pic.error_code = VP8_ENC_OK;
  }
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

wll_status qw_vp8_encode(wll_mem* mem, int workers, const uint8_t* rgba,
                         int width, int height, size_t stride, int quality,
                         uint8_t** out, size_t* out_size) {
  return qw_vp8_encode_mode(mem, workers, rgba, width, height, stride, quality,
                            0, out, out_size);
}
