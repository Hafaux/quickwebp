/* Copyright 2010 Google Inc. All Rights Reserved.
 * Adapted for QuickWebP. See third_party/libwebp/COPYING and PATENTS. */

// Including these VP8 units here makes their private parsing, reconstruction
// and filtering functions available to the staged decoder.
#include <limits.h>
#include <stdatomic.h>
#if defined(__APPLE__)
#include <unistd.h>
#endif

#include "lossy/codec.h"
#include "lossy/parallel.h"
#include "src/dec/vp8_dec.c"
#if defined(__aarch64__)
#include "lossy/filter.h"
#endif
#include "src/dec/frame_dec.c"

#include "lossy/probabilities.h"
#include "lossy/reader.h"
#include "lossy/transitions.h"
#include "lossy/coefficients.h"
#include "lossy/pipeline.h"
#include "lossy/output.h"
#include "lossy/gradient.h"

static wll_status map_status(VP8StatusCode status) {
  switch (status) {
    case VP8_STATUS_OK:
      return WLL_OK;
    case VP8_STATUS_OUT_OF_MEMORY:
      return WLL_ERR_OUT_OF_MEMORY;
    case VP8_STATUS_UNSUPPORTED_FEATURE:
      return WLL_ERR_UNSUPPORTED;
    default:
      return WLL_ERR_INVALID_DATA;
  }
}

wll_status qw_vp8_info(const uint8_t* data, size_t size, int* width,
                       int* height) {
  WebPBitstreamFeatures f;
  const VP8StatusCode status = WebPGetFeatures(data, size, &f);
  if (status != VP8_STATUS_OK) return map_status(status);
  if (f.has_animation || f.format != 1) return WLL_ERR_UNSUPPORTED;
  if (width) *width = f.width;
  if (height) *height = f.height;
  return WLL_OK;
}

static wll_status get_mask(wll_decoder* dec, int workers, const uint8_t* data,
                           size_t n, uint8_t* out, int w, int h) {
  const int compressed = data[0] & 1;
  const int filter = (data[0] >> 2) & 3;
  const uint8_t* src = data + 1;
  if (compressed) {
    wll_status status = qw_decode_mask(dec, workers, src, n - 1, out, w, h);
    if (status != WLL_OK) return status;
    src = out;
  }
  if (filter) {
    VP8FiltersInit();
    WebPUnfilters[filter](NULL, src, out, w);
    if (filter == WEBP_FILTER_GRADIENT)
      qw_gradient_rows(src, out, w, h);
    else
      for (int y = 1; y < h; ++y)
        WebPUnfilters[filter](out + (y - 1) * w, src + y * w, out + y * w, w);
  }
  return WLL_OK;
}

#if defined(__APPLE__)

/* Multiple simultaneous dispatch_apply() calls can each start a full set
 * of readers. Once the runnable work exceeds the CPUs, a reader waiting
 * on a row can occupy the CPU needed by its predecessor. Use a snapshot
 * at frame entry, with one CPU of headroom for the rest of the process.
 * This is only a scheduling hint. No frame waits for another frame. */
static _Atomic unsigned active_frames;

static int frame_workers(int requested, unsigned active) {
  if (active <= 1) return requested;
  static _Atomic int cpu_count;
  int cpus = atomic_load_explicit(&cpu_count, memory_order_relaxed);
  if (!cpus) {
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    cpus = n > 0 ? (int)n : 1;
    atomic_store_explicit(&cpu_count, cpus, memory_order_relaxed);
  }
  return qw_min(requested, qw_max(1, (cpus - 1) / active));
}
#endif

static wll_status render(wll_decoder* dec, wll_mem* mem, int threads,
                         const WebPHeaderStructure* hdr, VP8Decoder* d,
                         VP8Io* io, uint8_t* dst, int stride) {
  const int w = io->width, h = io->height;
  const uint8_t* alpha = hdr->alpha_data;
  const size_t alpha_size = hdr->alpha_data_size;
  const size_t pixels = (size_t)w * h;
  if (alpha && (alpha_size < 2 || (alpha[0] & 0xe2) ||
                (!(alpha[0] & 1) && alpha_size - 1 < pixels)))
    return WLL_ERR_INVALID_DATA;

  // A raw, unfiltered mask can be copied straight out of the ALPH chunk.
  const int unpack = alpha && (alpha[0] & 15);
  uint8_t* mask = unpack ? wll_mem_alloc(mem, pixels) : NULL;
  if (unpack && !mask) return WLL_ERR_OUT_OF_MEMORY;
#if defined(__APPLE__)
  const int share = threads > 1 && pixels >= 4096;
  if (share) {
    const unsigned active =
        atomic_fetch_add_explicit(&active_frames, 1, memory_order_relaxed) + 1;
    threads = frame_workers(threads, active);
  }
#endif
  // On tiny frames the table can cost more to construct than it saves.
  // Estimate the crossover in compressed bytes per updated context.
  size_t need = 336;
  if (hdr->compressed_size >= need && hdr->compressed_size < 2304) {
    for (int t = 0; t < 4; t++)
      for (int b = (t == 0); b < 8; b++)
        for (int c = 0; c < 3; c++)
          need +=
              memcmp(d->proba.bands[t][b].probas[c], CoeffsProba0[t][b][c], 5)
                  ? 24
                  : 0;
  }
  Lookup* table = !mem->skip_optional && hdr->compressed_size >= need
                      ? wll_mem_alloc(mem, sizeof(Lookup))
                      : NULL;
  const int concurrent = threads > 1 && d->mb_h >= 3 && d->mb_w * d->mb_h >= 12;
  uint8_t* ring = concurrent ? wll_mem_alloc(mem, ring_size(d)) : NULL;

  // Once all shared allocations are done the mask reader owns dec and
  // its work buffers until we join. For small, single-partition images,
  // use the second pipeline worker to avoid starting a separate queue.
  const int inline_mask =
      unpack && ring && !d->num_parts_minus_one && pixels <= 16384;
  dispatch_queue_t q = unpack && !inline_mask && threads >= 3 && pixels >= 4096
                           ? qw_queue("quickwebp.decode.alpha")
                           : NULL;
  const int mask_workers =
      q ? qw_min(threads - 2, pixels >= 1048576 ? 3 : 1) : 0;
  QPixelOutput* output = io->opaque;
  output->deferred = h;
  atomic_init(&output->ready, alpha && !unpack ? alpha + 1 : NULL);
  __block wll_status status = WLL_OK;
  const int mask_threads = inline_mask ? 1 : (q ? mask_workers : threads);
  void (^decode_mask)(void) = ^{
    status = get_mask(dec, mask_threads, alpha, alpha_size, mask, w, h);
    if (status == WLL_OK)
      atomic_store_explicit(&output->ready, mask, memory_order_release);
  };
  if (q)
    dispatch_async(q, decode_mask);
  else if (unpack && !inline_mask)
    decode_mask();
  // With one token partition, a dense stream or a light filter puts
  // most of the work in the serial coefficient reader. Two workers
  // usually suffice for the rest of the pipeline on those frames.
  int jobs = threads - mask_workers;
  if (!d->num_parts_minus_one && (pixels < 32768 || d->filter_type < 2 ||
                                  hdr->compressed_size * 15 > pixels))
    jobs = qw_min(jobs, 2);
  // For a light token stream, filtering and upsampling on a single
  // worker become the bottleneck. Move the filter to reconstruction
  // earlier when multiple partitions can supply coefficients in parallel.
  const unsigned factor = d->num_parts_minus_one ? 6 : 16;
  const int early_filter = jobs >= 3 && d->filter_type == 2 &&
                           pixels >= 65536 &&
                           hdr->compressed_size * factor <= pixels;
  // Only inspect status on this thread while no mask job is running.
  const int ok = (!q && status != WLL_OK) ||
                 pipeline(d, io, jobs, table, ring,
                          inline_mask ? decode_mask : NULL, early_filter);
  if (q) {
    dispatch_sync(q, ^{
                  });
    dispatch_release(q);
  }

  if (!ok) status = WLL_ERR_INVALID_DATA;
  if (status == WLL_OK && alpha && output->deferred) {
    int rows = output->deferred;
    WebPInitAlphaProcessing();
    const int jobs =
        qw_min(8, qw_min(rows, qw_workers(threads, rows * w, 98304)));
    qw_apply(jobs, ^(size_t k) {
      int y = rows * k / jobs;
      int end = rows * (k + 1) / jobs;
      WebPDispatchAlpha((unpack ? mask : alpha + 1) + (size_t)y * w, w, w,
                        end - y, dst + (size_t)y * stride + 3, stride);
    });
  }
#if defined(__APPLE__)
  if (share) atomic_fetch_sub_explicit(&active_frames, 1, memory_order_relaxed);
#endif
  wll_mem_free(mem, ring);
  wll_mem_free(mem, table);
  wll_mem_free(mem, mask);
  return status;
}

/* Bound the pinned upstream frame_dec.c AllocateMemory() and io_dec.c
 * CustomSetup() before allowing either allocation. We use a single VP8
 * cache row, no rescaling and our own separate alpha decoder. Include
 * space for the strongest filter even when the frame uses a weaker one. */
static size_t frame_reservation(int width) {
  const size_t cols = ((size_t)width + 15) / 16;
  const size_t top = cols * sizeof(VP8TopSamples);
  const size_t cache_lines = (16 + kFilterExtraRows[2]) * 3 / 2;
  return sizeof(VP8Decoder) + 4 * cols + top + (cols + 1) * sizeof(VP8MB) +
         cols * (sizeof(VP8FInfo) + sizeof(VP8MBData)) + YUV_SIZE +
         cache_lines * top + WEBP_ALIGN_CST + (size_t)width * 2 + 1;
}

wll_status qw_vp8_decode(wll_decoder* dec, wll_mem* mem, int workers,
                         const uint8_t* data, size_t size, uint8_t* dst, int w,
                         int h, size_t stride) {
  WebPHeaderStructure hdr = {
      .data = data, .data_size = size, .have_all_data = 1};
  const VP8StatusCode parsed = WebPParseHeaders(&hdr);
  if (parsed != VP8_STATUS_OK) return map_status(parsed);
  if (hdr.is_lossless) return WLL_ERR_UNSUPPORTED;
  if (!dst || w < 1 || h < 1 || w > WLL_LOSSY_MAX_DIMENSION ||
      h > WLL_LOSSY_MAX_DIMENSION || stride < (size_t)w * 4 || stride > INT_MAX)
    return WLL_ERR_INVALID_ARG;
  VP8Io io;
  WebPDecBuffer out;
  QPixelOutput output = {0};
  if (!VP8InitIo(&io) || !WebPInitDecBuffer(&out)) return WLL_ERR_UNSUPPORTED;
  io.data = data + hdr.offset;
  io.data_size = hdr.compressed_size;
  out.colorspace = MODE_RGBA;
  out.is_external_memory = 1;
  out.width = w;
  out.height = h;
  out.u.RGBA.rgba = dst;
  out.u.RGBA.stride = (int)stride;
  out.u.RGBA.size = stride * (h - 1) + (size_t)w * 4;
  output.params.output = &out;
  WebPInitCustomIo(&output.params, &io);
  const size_t reserve = frame_reservation(w);
  if (!wll_mem_claim(mem, reserve)) return WLL_ERR_LIMIT;
  VP8Decoder* d = VP8New();
  if (!d) {
    wll_mem_unclaim(mem, reserve);
    return WLL_ERR_OUT_OF_MEMORY;
  }
  wll_status status;
  if (!VP8GetHeaders(d, &io))
    status = map_status(VP8Status(d));
  else if (io.width != w || io.height != h)
    status = WLL_ERR_INVALID_ARG;
  else {
    status = map_status(VP8EnterCritical(d, &io));
    if (status == WLL_OK) {
      if (w >= 17) output.params.emit = q_emit;
      if (VP8InitFrame(d, &io))
        status = render(dec, mem, workers, &hdr, d, &io, dst, (int)stride);
      else
        status = map_status(VP8Status(d));
      if (!VP8ExitCritical(d, &io)) status = WLL_ERR_INVALID_DATA;
    }
  }
  VP8Delete(d);
  WebPFreeDecBuffer(&out);
  wll_mem_unclaim(mem, reserve);
  return status;
}
