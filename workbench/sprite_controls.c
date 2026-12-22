/* Independent native controls for turn, copy and source-over measurements.
 * The harness supplies disjoint, equally sized square sources for parallel
 * draws. Overlapping draws are submitted in order. */
#include <Accelerate/Accelerate.h>
#include <dispatch/dispatch.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#ifndef QS_CALLER_CPU
#include "libyuv/rotate_argb.h"
#include "libyuv/scale_argb.h"

int scale_yuv(const uint8_t* src, uint8_t* dst, int w, int h, int tw, int th,
              int linear) {
  return ARGBScale(src, 4 * w, w, h, dst, 4 * tw, tw, th,
                   linear ? kFilterBilinear : kFilterNone);
}
#endif

enum { APPLE, YUV, ROWS, CUTOUT, COMPRESSED_LAYERS };
typedef struct {
  uint8_t* src;
  int x, y, turns;
} placement;

typedef struct {
  int method, side, count, stripes, threads, blend, width, height;
  const placement* jobs;
  uint8_t* out;
  uint8_t* scratch;
  atomic_int failed;
} job;

/* Specialized control for independent sprites over transparent black.
 * The layout covers the whole sheet. A branch-free scalar expression lets
 * the compiler vectorize the rows without calling a general blend routine. */
static void cutout(const uint8_t* restrict src, uint8_t* restrict dst, int n) {
  for (int i = 0; i < n; ++i) {
    uint32_t s;
    memcpy(&s, src + 4 * i, 4);
    s = (s >> 24) ? s : 0;
    memcpy(dst + 4 * i, &s, 4);
  }
}

static int place(const job* p, int lane, int index) {
  const placement* op = p->jobs + index;
  const int w = p->side, stride = 4 * p->width;
  uint8_t* to = p->out + (size_t)stride * op->y + 4 * op->x;
#ifndef QS_CALLER_CPU
  if (p->method == YUV)
    return ARGBRotate(op->src, w * 4, to, stride, w, w,
                      (enum RotationMode)(90 * op->turns));
#endif
  if (p->method == CUTOUT) {
    if (op->turns) return -1;
    for (int y = 0; y < w; y++) cutout(op->src + 4 * w * y, to + y * stride, w);
    return 0;
  }
  if (p->method == ROWS) {
    for (int y = 0; y < w; y++)
      memcpy(to + y * stride, op->src + 4 * w * y, (size_t)4 * w);
    return 0;
  }
  vImage_Buffer source = {op->src, w, w, (size_t)4 * w};
  vImage_Buffer dest = {to, w, w, (size_t)stride};
#ifdef QS_CALLER_CPU
  const vImage_Flags flags = kvImageDoNotTile;
#else
  const vImage_Flags flags =
      p->threads == 1 ? kvImageNoFlags : kvImageDoNotTile;
#endif
  Pixel_8888 zero = {0};
  if (!p->blend) {
    if (!op->turns) return (int)vImageCopyBuffer(&source, &dest, 4, flags);
    return (int)vImageRotate90_ARGB8888(&source, &dest, (4 - op->turns) & 3,
                                        zero, flags);
  }
  /* vImage's straight-alpha API takes ARGB. The caller arranges that format
   * outside the timed interval. Reuse the scratch block across draws. */
  vImage_Buffer rotated = {p->scratch + lane * (size_t)4 * w * w, w, w,
                           (size_t)4 * w};
  if (op->turns) {
    vImage_Error err = vImageRotate90_ARGB8888(
        &source, &rotated, (4 - op->turns) & 3, zero, flags);
    if (err) return (int)err;
    source = rotated;
  }
  return (int)vImageAlphaBlend_ARGB8888(&source, &dest, &dest, flags);
}

static void span(void* state, size_t lane) {
  job* p = state;
  if (p->stripes) {
    int a = (int)lane * p->height / p->threads;
    int b = ((int)lane + 1) * p->height / p->threads;
    memset(p->out + 4 * p->width * a, 0, (size_t)4 * (b - a) * p->width);
    for (int i = 0; i < p->count; i++) {
      const placement* op = p->jobs + i;
      int first = op->y > a ? op->y : a;
      int last = op->y + p->side < b ? op->y + p->side : b;
      if (first >= last) continue;
      int n = last - first;
      int size = p->side * 4;
      uint8_t* to = p->out + 4 * (first * p->width + op->x);
      uint8_t* src = op->src;
      Pixel_8888 zero = {0};
      if (op->turns) {
        vImage_Buffer input = {src, p->side, p->side, (size_t)size};
        src = p->scratch + lane * (size_t)size * p->side;
        vImage_Buffer rotated = {src, p->side, p->side, (size_t)size};
        if (vImageRotate90_ARGB8888(&input, &rotated, (4 - op->turns) & 3, zero,
                                    kvImageDoNotTile))
          atomic_store(&p->failed, 1);
      }
      vImage_Buffer input = {src + (first - op->y) * size, n, p->side,
                             (size_t)size};
      vImage_Buffer dest = {to, n, p->side, (size_t)4 * p->width};
      if (vImageAlphaBlend_ARGB8888(&input, &dest, &dest, kvImageDoNotTile))
        atomic_store(&p->failed, 1);
    }
    return;
  }
  const int a = (int)(p->count * lane / p->threads),
            b = (int)(p->count * (lane + 1) / p->threads);
  for (int i = a; i < b; ++i)
    if (place(p, (int)lane, i)) atomic_store(&p->failed, 1);
}

int measure_draw(int method, int threads, int blend, const placement* ops,
                 int count, int side, uint8_t* out, int width, int height,
                 uint8_t* scratch) {
  if (threads < 1 || threads > 16 || method < 0 || method > CUTOUT ||
      (blend && method != APPLE))
    return -1;
  job p = {.method = method,
           .threads = threads,
           .blend = blend,
           .jobs = ops,
           .count = count,
           .side = side,
           .out = out,
           .width = width,
           .height = height,
           .scratch = scratch,
           .stripes = blend && threads > 1,
           .failed = 0};
  if (threads == 1) {
    if (blend) memset(out, 0, (size_t)width * height * 4);
    span(&p, 0);
  } else
    dispatch_apply_f(threads,
                     dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), &p,
                     span);
  return atomic_load(&p.failed);
}

#ifndef QS_CALLER_CPU
/* Multi-image control. Decode in parallel across distinct inputs into
 * reusable worker buffers, then rotate straight into the final sheet.
 * The caller owns the decoder sessions, source buffers and encoder. */
typedef struct {
  const uint8_t* bytes;
  size_t size;
  int x, y, turns;
} compressed;

typedef int (*decode_fn)(void*, int, const uint8_t*, size_t, int, int,
                         uint8_t*);
typedef struct {
  int method, threads, mode, count, side, width;
  const compressed* inputs;
  void** decoders;
  decode_fn decode;
  uint8_t* out;
  uint8_t* scratch;
  atomic_int failed;
} pipeline;

/* A second control for compressed layers. Workers first decode and turn
 * all frames. Then each owns a horizontal band and sees every overlapping
 * layer in input order. Include all RGBA to ARGB conversions in the time. */
static inline void reorder(uint8_t* p, int pixels, int to_argb) {
  for (int i = 0; i < pixels; i++) {
    uint32_t s;
    memcpy(&s, p + 4 * i, 4);
    s = to_argb ? (s << 8) | (s >> 24) : (s >> 8) | (s << 24);
    memcpy(p + 4 * i, &s, 4);
  }
}

static void blend_tiles(void* arg, size_t lane) {
  pipeline* p = arg;
  const int a = (int)lane * p->width / p->threads;
  const int b = (int)(lane + 1) * p->width / p->threads;
  const int w = p->side, stride = 4 * p->width;
  uint8_t* slab = p->scratch + (size_t)p->threads * 4 * w * w;
  uint8_t* band = p->out + (size_t)a * stride;
  memset(band, 0, (size_t)(b - a) * stride);
  const vImage_Flags flags =
      p->threads == 1 ? kvImageNoFlags : kvImageDoNotTile;
  for (int i = 0; i < p->count; i++) {
    const compressed* op = p->inputs + i;
    int first = op->y > a ? op->y : a;
    int last = op->y + w < b ? op->y + w : b;
    if (first >= last) continue;
    uint8_t* src = slab + ((size_t)i * w + (first - op->y)) * 4 * w;
    uint8_t* dst = p->out + (size_t)first * stride + 4 * op->x;
    vImage_Buffer in = {src, last - first, w, (size_t)4 * w};
    vImage_Buffer out = {dst, last - first, w, (size_t)stride};
    if (vImageAlphaBlend_ARGB8888(&in, &out, &out, flags)) {
      atomic_store(&p->failed, 1);
      return;
    }
  }
  reorder(band, (b - a) * p->width, 0);
}

static void open_tiles(void* arg, size_t lane) {
  pipeline* p = arg;
  int first = (int)lane * p->count / p->threads;
  int end = (int)(lane + 1) * p->count / p->threads;
  const int w = p->side, stride = p->width * 4;
  const vImage_Flags flags =
      p->threads == 1 ? kvImageNoFlags : kvImageDoNotTile;
  uint8_t* tmp = p->scratch + lane * (size_t)w * w * 4;
  Pixel_8888 zero = {0};
  for (int i = first; i < end; i++) {
    const compressed* in = p->inputs + i;
    if (p->method == COMPRESSED_LAYERS) {
      uint8_t* tile = p->scratch + (p->threads + (size_t)i) * 4 * w * w;
      if (!p->decode(p->decoders[lane], p->mode, in->bytes, in->size, w, w,
                     in->turns ? tmp : tile)) {
        atomic_store(&p->failed, 1);
        return;
      }
      if (in->turns) {
        vImage_Buffer source = {tmp, w, w, (size_t)4 * w},
                      dest = {tile, w, w, (size_t)4 * w};
        if (vImageRotate90_ARGB8888(&source, &dest, (4 - in->turns) & 3, zero,
                                    flags)) {
          atomic_store(&p->failed, 1);
          return;
        }
      }
      reorder(tile, w * w, 1);
      continue;
    }
    if (!p->decode(p->decoders[lane], p->mode, in->bytes, in->size, w, w,
                   tmp)) {
      atomic_store(&p->failed, 1);
      return;
    }
    uint8_t* dst = p->out + (size_t)stride * in->y + 4 * in->x;
    if (p->method == YUV) {
      if (ARGBRotate(tmp, w * 4, dst, stride, w, w,
                     (enum RotationMode)(90 * in->turns)))
        atomic_store(&p->failed, 1);
    } else {
      vImage_Buffer source = {tmp, w, w, (size_t)4 * w},
                    out = {dst, w, w, (size_t)stride};
      vImage_Error err =
          in->turns ? vImageRotate90_ARGB8888(&source, &out,
                                              (4 - in->turns) & 3, zero, flags)
                    : vImageCopyBuffer(&source, &out, 4, flags);
      if (err) atomic_store(&p->failed, 1);
    }
  }
}

int measure_open(int method, int threads, int mode, decode_fn decode,
                 void** decoders, const compressed* ops, int n, int side,
                 uint8_t* out, int width, uint8_t* scratch) {
  if (threads < 1 || threads > 16 || !decode || !decoders) return -1;
  pipeline p = {.method = method,
                .threads = threads,
                .mode = mode,
                .count = n,
                .side = side,
                .width = width,
                .inputs = ops,
                .decoders = decoders,
                .decode = decode,
                .out = out,
                .scratch = scratch,
                .failed = 0};
  if (threads == 1)
    open_tiles(&p, 0);
  else
    dispatch_apply_f(threads,
                     dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), &p,
                     open_tiles);
  if (method == COMPRESSED_LAYERS && !atomic_load(&p.failed)) {
    if (threads == 1)
      blend_tiles(&p, 0);
    else
      dispatch_apply_f(threads,
                       dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0),
                       &p, blend_tiles);
  }
  return atomic_load(&p.failed);
}

/* The atlas benchmark supplies validated rectangles, one pixel of
 * extrusion and a further pixel of clear margin. Inputs can be different
 * sizes. As with the square controls all decoder handles are reusable. */
typedef struct {
  const uint8_t* bytes;
  size_t size;
  int x, y, w, h, rotated;
} sheet_tile;

typedef struct {
  int method, mode, count, stride, chunk;
  decode_fn decode;
  void** decoders;
  const sheet_tile* inputs;
  uint8_t *out, *scratch;
  size_t slot;
  atomic_int next, failed;
} sheet_job;

static void sheet_part(void* state, size_t lane) {
  sheet_job* job = state;
  uint8_t* src = job->scratch + lane * job->slot;
  const int stride = job->stride;
  for (;;) {
    int start =
        atomic_fetch_add_explicit(&job->next, job->chunk, memory_order_relaxed);
    if (start >= job->count) return;
    int end = start + job->chunk;
    if (end > job->count) end = job->count;
    for (int i = start; i < end; i++) {
      const sheet_tile* in = job->inputs + i;
      const int w = in->w, h = in->h;
      const int dw = in->rotated ? h : w, dh = in->rotated ? w : h;
      if (!job->decode(job->decoders[lane], job->mode, in->bytes, in->size, w,
                       h, src)) {
        atomic_store(&job->failed, 1);
        return;
      }
      uint8_t* dst = job->out + (size_t)stride * in->y + 4 * in->x;
      int err;
      if (job->method == YUV) {
        err = ARGBRotate(src, 4 * w, dst, stride, w, h,
                         in->rotated ? kRotate90 : kRotate0);
      } else {
        Pixel_8888 zero = {0};
        vImage_Buffer source = {src, h, w, (size_t)4 * w},
                      dest = {dst, dh, dw, (size_t)stride};
        err = in->rotated
                  ? (int)vImageRotate90_ARGB8888(&source, &dest, 3, zero,
                                                 kvImageDoNotTile)
                  : (int)vImageCopyBuffer(&source, &dest, 4, kvImageDoNotTile);
      }
      if (err) {
        atomic_store(&job->failed, 1);
        return;
      }
      uint8_t* row = dst;
      for (int y = 0; y < dh; ++y, row += stride) {
        memcpy(row - 4, row, 4);
        memcpy(row + 4 * dw, row + 4 * (dw - 1), 4);
      }
      const size_t bytes = (size_t)(dw + 2) * 4;
      memcpy(dst - 4 - stride, dst - 4, bytes);
      memcpy(row - 4, row - 4 - stride, bytes);
    }
  }
}

int measure_sheet(int method, int workers, int mode, decode_fn decode,
                  void** decoders, const sheet_tile* inputs, int count,
                  size_t slot, uint8_t* out, int width, int height,
                  uint8_t* scratch) {
  if (workers < 1 || workers > 16 || !decode || !decoders) return -1;
  sheet_job job = {.method = method,
                   .mode = mode,
                   .count = count,
                   .stride = width * 4,
                   .chunk = 1 + count / (8 * workers),
                   .decode = decode,
                   .decoders = decoders,
                   .inputs = inputs,
                   .out = out,
                   .scratch = scratch,
                   .slot = slot,
                   .next = 0,
                   .failed = 0};
  memset(out, 0, (size_t)width * height * 4);
  if (workers == 1)
    sheet_part(&job, 0);
  else
    dispatch_apply_f(workers,
                     dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0),
                     &job, sheet_part);
  return atomic_load(&job.failed);
}
#endif
