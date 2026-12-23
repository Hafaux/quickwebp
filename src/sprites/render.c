/* SPDX-License-Identifier: Apache-2.0 */
#include "raster.h"

#ifdef QUICKWEBP_NO_THREADS
typedef size_t qs_atomic_size;
typedef int qs_atomic_int;
#define qs_atomic_load(p) (*(p))
#define qs_atomic_store(p, v) (*(p) = (v))
#define qs_atomic_inc(p) ((*(p))++)
#else
#include <stdatomic.h>
typedef _Atomic(size_t) qs_atomic_size;
typedef atomic_int qs_atomic_int;
#define qs_atomic_load(p) atomic_load_explicit((p), memory_order_relaxed)
#define qs_atomic_store(p, v) \
  atomic_store_explicit((p), (v), memory_order_relaxed)
#define qs_atomic_inc(p) \
  atomic_fetch_add_explicit((p), 1, memory_order_relaxed)
#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#include <windows.h>
#else
#include <dispatch/dispatch.h>
#include <unistd.h>
#endif
#endif

typedef struct {
  wll_decoder* decoder;
  uint8_t* scratch;
  size_t capacity;
} qs_lane;

struct qs_context {
  int workers, limit;
  qs_webp_api api;
  qs_lane lane[QS_THREADS];
  qs_job* staging;
  size_t staging_capacity;
};

struct qs_plan {
  int width, height, compressed, border, overlap, top, bottom;
  int over, needs_base, ordered, transformed;
  uintptr_t source_begin, source_end;
  size_t count, largest;
  uint64_t cost, area;
  qs_job* jobs;
  uint32_t* samples;
  size_t cached;
};

qs_context* qs_create(int workers, const qs_webp_api* api) {
  if (workers < 0 || workers > QS_THREADS) return NULL;
  if (api && (!api->get_info || !api->create || !api->destroy ||
              !api->set_limit || !api->set_threads || !api->decode))
    return NULL;
  qs_context* ctx = calloc(1, sizeof(*ctx));
  if (!ctx) return NULL;
  if (api) ctx->api = *api;
#ifdef QUICKWEBP_NO_THREADS
  ctx->workers = 1;
  ctx->limit = 1;
#else
  int cpus;
#ifdef _WIN32
  SYSTEM_INFO info;
  GetSystemInfo(&info);
  cpus = (int)info.dwNumberOfProcessors;
#else
  cpus = (int)sysconf(_SC_NPROCESSORS_ONLN);
#endif
  ctx->workers = workers;
  ctx->limit = workers ? workers : qs_max(1, qs_min(QS_THREADS, cpus));
#endif
  return ctx;
}

void qs_destroy(qs_context* ctx) {
  if (!ctx) return;
  for (int i = 0; i < ctx->limit; ++i) {
    if (ctx->lane[i].decoder) ctx->api.destroy(ctx->lane[i].decoder);
    free(ctx->lane[i].scratch);
  }
  free(ctx->staging);
  free(ctx);
}

static int prepare(qs_context* ctx, qs_plan* plan, qs_job* j,
                   const qs_command* op, int checked) {
  qs_command full;
  const qs_view* src = &op->src;
  if (!src->data) return QS_INVALID;
  if (!checked && (op->flags & QS_WEBP)) {
    if (!ctx->api.decode) return QS_NEED_CODEC;
    int w, h;
    if (src->length > WLL_DEFAULT_MAX_INPUT_BYTES) return QS_LIMIT;
    if (src->length > UINTPTR_MAX - (uintptr_t)src->data ||
        ctx->api.get_info(src->data, src->length, &w, &h) != WLL_OK ||
        !qs_valid_dimension(w) || !qs_valid_dimension(h))
      return QS_BAD_WEBP;
    if (!src->width && !src->height && !op->sw && !op->sh && !op->width &&
        !op->height && !op->sx && !op->sy) {
      if (w * h > QS_DEFAULT_MAX_PIXELS) return QS_INVALID;
      full = *op;
      full.src.width = full.sw = full.width = w;
      full.src.height = full.sh = full.height = h;
      op = &full;
      src = &op->src;
    } else if (w != src->width || h != src->height)
      return QS_BAD_WEBP;
  } else if (!checked && !qs_valid_view(src)) {
    return QS_INVALID;
  }
  if (!qs_valid_dimension(src->width) || !qs_valid_dimension(src->height) ||
      !qs_valid_dimension(op->sw) || !qs_valid_dimension(op->sh) ||
      op->sx < 0 || op->sy < 0 || (unsigned)op->opacity > 255 ||
      (unsigned)op->extrude > QS_SIDE ||
      (op->flags & ~(QS_WEBP | QS_OVER | QS_FLIP_X | QS_FLIP_Y | QS_LINEAR |
                     QS_FRAME | QS_STORED_90)))
    return QS_INVALID;
  if (op->flags & QS_FRAME) {
    const int turn = op->flags & QS_STORED_90;
    if ((op->flags & QS_WEBP) || op->extrude ||
        op->sx > op->sw - (turn ? src->height : src->width) ||
        op->sy > op->sh - (turn ? src->width : src->height))
      return QS_INVALID;
  } else if ((op->flags & QS_STORED_90) || op->sx > src->width - op->sw ||
             op->sy > src->height - op->sh)
    return QS_INVALID;
  j->op = *op;
  j->samples = NULL;
  if (qs_geometry(j)) return QS_INVALID;
  if ((op->flags & QS_FRAME) && j->quarter >= 0) {
    j->quarter = QS_ALIGNED_FRAME;
    if (op->sw == op->width && op->sh == op->height) j->op.flags &= ~QS_LINEAR;
  }
  int n = op->extrude;
  if (n &&
      ((op->flags & QS_OVER) || op->opacity != 255 || op->x < n || op->y < n ||
       op->x > plan->width - n - j->w || op->y > plan->height - n - j->h))
    return QS_INVALID;
  if (op->x <= -j->w || op->x >= plan->width || op->y <= -j->h ||
      op->y >= plan->height || ((op->flags & QS_OVER) && op->opacity == 0))
    return QS_OK;
  j->x0 = qs_max(0, op->x);
  j->y0 = qs_max(0, op->y);
  j->x1 = qs_min(plan->width, op->x + j->w);
  j->y1 = qs_min(plan->height, op->y + j->h);
  if (j->quarter >= 0 && op->width == op->sw && op->height == op->sh)
    qs_walk(j);
  plan->top = qs_min(plan->top, j->y0 - n);
  plan->bottom = qs_max(plan->bottom, j->y1 + n);
  if (plan->ordered && plan->count && (j->y0 < j[-1].y0 || j->y1 < j[-1].y1))
    plan->ordered = 0;
  const uintptr_t begin = (uintptr_t)src->data, end = begin + src->length;
  if (!plan->count || begin < plan->source_begin) plan->source_begin = begin;
  if (end > plan->source_end) plan->source_end = end;
  size_t area = (size_t)(j->x1 - j->x0) * (j->y1 - j->y0);
  plan->area += area;
  if ((j->quarter < 0 || op->width != op->sw || op->height != op->sh ||
       op->opacity != 255) &&
      !qs_enlargement(j))
    plan->transformed = 1;
  if (op->flags & QS_OVER) {
    plan->over = 1;
    if (op->opacity != 255 || j->quarter < 0 || op->sw != op->width ||
        op->sh != op->height)
      plan->needs_base = 1;
  }
  unsigned weight = (op->flags & QS_OVER) ? 4 : 1;
  if (j->quarter < 0 || op->sw != op->width || op->sh != op->height)
    weight = (op->flags & QS_LINEAR) ? 20 : 9;
  else if (j->quarter & 1)
    ++weight;
  plan->cost += area * weight;
  if (op->flags & QS_WEBP) {
    size_t pixels = (size_t)src->width * src->height;
    if (pixels > plan->largest) plan->largest = pixels;
    plan->cost += pixels * 16;
    plan->compressed = 1;
  }
  if (n) plan->border = 1;
  plan->count++;
  return QS_OK;
}

typedef struct {
  int x0, y0, x1, y1;
} bounds;

static int compare_y(const void* a, const void* b) {
  return ((const bounds*)a)->y0 - ((const bounds*)b)->y0;
}

/* A row of disjoint x ranges, followed by another row below every preceding
 * rectangle, is enough to prove independence in one scan. This works even
 * when frames have different dimensions and when a grid has gaps. */
static int in_rows(const qs_plan* p) {
  int previous_bottom = 0, bottom = 0, right = 0;
  for (size_t i = 0; i < p->count; ++i) {
    const qs_job* j = p->jobs + i;
    const int n = j->op.extrude;
    if (j->y0 - n >= bottom) {
      previous_bottom = bottom;
      right = 0;
    }
    if (j->y0 - n < previous_bottom || j->x0 - n < right) return 0;
    right = j->x1 + n;
    bottom = qs_max(bottom, j->y1 + n);
  }
  return 1;
}

/* Source order is significant. Independent sprites can be assigned whole to
 * workers. Check their padded extents once when compiling the draw list. */
static int overlaps(const qs_plan* p) {
  if (p->count < 2) return 0;
  bounds* a = malloc(p->count * sizeof(*a));
  if (!a) return 1;
  for (size_t i = 0; i < p->count; i++) {
    const qs_job* j = p->jobs + i;
    int n = j->op.extrude;
    a[i] = (bounds){j->x0 - n, j->y0 - n, j->x1 + n, j->y1 + n};
  }
  qsort(a, p->count, sizeof(*a), compare_y);
  int result = 0;
  for (size_t i = 0; i < p->count && !result; ++i) {
    for (size_t k = i + 1; k < p->count && a[k].y0 < a[i].y1; ++k) {
      if (a[k].x0 < a[i].x1 && a[i].x0 < a[k].x1) {
        result = 1;
        break;
      }
    }
  }
  free(a);
  return result;
}

static qs_plan* make_plan(int width, int height, size_t count) {
  qs_plan* p = malloc(sizeof(*p) + count * sizeof(qs_job));
  if (p)
    *p = (qs_plan){.width = width,
                   .height = height,
                   .top = height,
                   .ordered = 1,
                   .jobs = (qs_job*)(p + 1)};
  return p;
}

int qs_compile(qs_context* ctx, int width, int height, const qs_command* ops,
               size_t count, qs_plan** out) {
  if (!out) return QS_INVALID;
  *out = NULL;
  if (!ctx || !qs_valid_dimension(width) || !qs_valid_dimension(height) ||
      (count && !ops) || count > (SIZE_MAX - sizeof(qs_plan)) / sizeof(qs_job))
    return QS_INVALID;
  qs_plan* p = make_plan(width, height, count);
  if (!p) return QS_NOMEM;
  for (size_t i = 0; i < count; i++) {
    /* A foreign function interface can supply a packed command byte string. */
    qs_command input;
    memcpy(&input, (const uint8_t*)ops + i * sizeof(input), sizeof(input));
    int err = prepare(ctx, p, p->jobs + p->count, &input, 0);
    if (err) {
      free(p);
      return err;
    }
  }
  if (!in_rows(p)) p->overlap = (p->border || p->compressed) ? overlaps(p) : 1;
  *out = p;
  return QS_OK;
}
static size_t map_size(const qs_job* j) {
  if (qs_enlargement(j) || qs_resized_linear(j))
    return sizeof(uint32_t) * (j->x1 - j->x0 + j->y1 - j->y0);
  if (j->quarter >= 0) return 0;
  const qs_command* op = &j->op;
  const size_t pitch =
      op->flags & QS_WEBP ? (size_t)op->src.width * 4 : op->src.stride;
  const int w = op->flags & QS_FRAME ? op->src.width : op->sw;
  const int h = op->flags & QS_FRAME ? op->src.height : op->sh;
  if ((size_t)(h - 1) * pitch + (size_t)4 * w > UINT32_MAX) return 0;
  size_t columns = (size_t)(j->x1 - j->x0);
  return ((op->flags & QS_LINEAR ? 2 : 1) * columns + 2) * (j->y1 - j->y0) *
         sizeof(uint32_t);
}

size_t qs_cache_samples(qs_plan* p, size_t limit) {
  if (!p) return 0;
  if (p->samples || !limit) return p->cached;
  size_t total = 0;
  for (size_t i = 0; i < p->count; i++) {
    size_t size = map_size(p->jobs + i);
    if (size <= limit - total) total += size;
  }
  if (!total || !(p->samples = malloc(total))) return 0;
  for (size_t i = 0; i < p->count; i++) {
    size_t size = map_size(p->jobs + i);
    if (size && size <= total - p->cached) {
      qs_lookup(p->jobs + i, p->samples + p->cached / sizeof(uint32_t));
      p->cached += size;
    }
  }
  return p->cached;
}

void qs_free(qs_plan* plan) {
  if (plan) free(plan->samples);
  free(plan);
}

static int select_layout(qs_item* items, size_t count, const qs_options* o,
                         int* w, int* h) {
  const int border = o->padding + o->extrude;
  int err = qs_pack_fast(items, count, o->max_width, o->max_height,
                         o->allow_rotate, border, o->power_of_two, w, h);
  if (err || !o->tight) return err;
  qs_item* alt = malloc(count * sizeof(*alt));
  if (!alt) return QS_NOMEM;
  memcpy(alt, items, count * sizeof(*alt));
  int a, b;
  err = qs_pack(alt, count, o->max_width, o->max_height, o->allow_rotate,
                border, o->power_of_two, &a, &b);
  if (!err && (a * b < *w * *h ||
               (a * b == *w * *h && qs_max(a, b) < qs_max(*w, *h)))) {
    *w = a;
    *h = b;
    memcpy(items, alt, count * sizeof(*items));
  }
  free(alt);
  return err == QS_NO_FIT ? QS_OK : err;
}

static int dimensions(qs_context* ctx, const qs_view* v, int trim,
                      qs_frame* frame, qs_item* item) {
  if (!v->data) return QS_INVALID;
  int w = v->width, h = v->height;
  if (!v->stride) {
    if (!ctx->api.decode) return QS_NEED_CODEC;
    if (trim) return QS_INVALID;
    if (v->length > WLL_DEFAULT_MAX_INPUT_BYTES) return QS_LIMIT;
    if (v->length > UINTPTR_MAX - (uintptr_t)v->data ||
        ctx->api.get_info(v->data, v->length, &w, &h) != WLL_OK ||
        !qs_valid_dimension(w) || !qs_valid_dimension(h))
      return QS_BAD_WEBP;
    if (!v->width && !v->height) {
      if (w * h > QS_DEFAULT_MAX_PIXELS) return QS_INVALID;
    } else if (v->width != w || v->height != h)
      return QS_BAD_WEBP;
  } else if (!qs_valid_view(v))
    return QS_INVALID;
  qs_rect r = {0, 0, w, h};
  if (trim && qs_bounds(v, 0, &r) != QS_OK) return QS_INVALID;
  *frame = (qs_frame){.original_w = w,
                      .original_h = h,
                      .sx = r.x,
                      .sy = r.y,
                      .sw = r.w,
                      .sh = r.h};
  *item = (qs_item){.width = qs_max(1, r.w), .height = qs_max(1, r.h)};
  return QS_OK;
}

int qs_compile_atlas(qs_context* ctx, const qs_options* o,
                     const qs_view* sources, size_t count, qs_frame* frames,
                     int* width, int* height, qs_plan** out) {
  if (!out) return QS_INVALID;
  *out = NULL;
  if (!ctx || !o || !sources || !count || !frames || !width || !height ||
      !qs_valid_dimension(o->max_width) || !qs_valid_dimension(o->max_height) ||
      (unsigned)o->extrude > QS_SIDE || (unsigned)o->padding > QS_SIDE ||
      (unsigned)o->tight > 1 || (unsigned)o->trim > 1 ||
      count > (SIZE_MAX - sizeof(qs_plan)) / sizeof(qs_job))
    return QS_INVALID;
  if (count > (size_t)o->max_width * o->max_height) return QS_NO_FIT;
  qs_item* items = malloc(count * sizeof(*items));
  if (!items) return QS_NOMEM;
  int err = QS_OK;
  qs_plan* p = NULL;
  for (size_t i = 0; i < count; i++) {
    qs_view v;
    memcpy(&v, (const uint8_t*)sources + i * sizeof(v), sizeof(v));
    err = dimensions(ctx, &v, o->trim, frames + i, items + i);
    if (err) goto done;
  }
  err = select_layout(items, count, o, width, height);
  if (err) goto done;
  p = make_plan(*width, *height, count);
  if (!p) {
    err = QS_NOMEM;
    goto done;
  }
  /* The packer reserves the extruded border. Every nonempty job can run
   * independently, without an overlap test. */
  for (size_t i = 0; i < count; i++) {
    qs_frame* f = frames + i;
    const qs_item t = items[i];
    f->x = t.x;
    f->y = t.y;
    f->rotated = t.rotated;
    f->w = t.rotated ? t.height : t.width;
    f->h = t.rotated ? t.width : t.height;
    if (!f->sw) continue;
    qs_view v;
    memcpy(&v, (const uint8_t*)sources + i * sizeof(v), sizeof(v));
    v.width = f->original_w;
    v.height = f->original_h;
    qs_command op = {.src = v,
                     .x = f->x,
                     .y = f->y,
                     .sx = f->sx,
                     .sy = f->sy,
                     .sw = f->sw,
                     .sh = f->sh,
                     .width = f->sw,
                     .height = f->sh,
                     .opacity = 255,
                     .flags = v.stride ? 0 : QS_WEBP,
                     .extrude = o->extrude,
                     .angle = t.rotated ? 90 : 0};
    /* dimensions() already checked this view and any WebP header. */
    err = prepare(ctx, p, p->jobs + p->count, &op, 1);
    if (err) goto done;
  }
  /* On small batches one expensive WebP can keep all the other workers
   * waiting at the end. Start the most expensive jobs first, estimating
   * cost from the bitstream length and the decoded area. This only changes
   * execution order. Frame records stay in the caller's original order. */
  if (p->compressed && ctx->limit > 1 && p->count > 1 &&
      p->count <= (size_t)2 * ctx->limit) {
    size_t costs[2 * QS_THREADS];
    for (size_t i = 0; i < p->count; i++) {
      const qs_command* op = &p->jobs[i].op;
      const size_t cost = (size_t)op->sw * op->sh / 4 +
                          ((op->flags & QS_WEBP) ? op->src.length / 2 : 0);
      size_t first = i;
      while (first && costs[first - 1] < cost) {
        costs[first] = costs[first - 1];
        --first;
      }
      costs[first] = cost;
      if (first < i) {
        const qs_job next = p->jobs[i];
        memmove(p->jobs + first + 1, p->jobs + first,
                (i - first) * sizeof(next));
        p->jobs[first] = next;
      }
    }
    p->ordered = 0;
  }
  *out = p;
done:
  if (err) free(p);
  free(items);
  return err;
}

static int decode(qs_context* ctx, qs_lane* lane, const qs_job* j,
                  const qs_view* dst, qs_view* src, int parallel, int* direct,
                  uint8_t* slot) {
  const qs_command* op = &j->op;
  if (!lane->decoder) {
    lane->decoder = ctx->api.create();
    if (!lane->decoder) return QS_NOMEM;
    if (ctx->api.set_limit(lane->decoder, (size_t)8 << 20)) return QS_NOMEM;
  }
  if (ctx->api.set_threads(lane->decoder, parallel ? 1 : ctx->workers))
    return QS_INVALID;
  *direct = dst && !(op->flags & (QS_OVER | QS_FLIP_X | QS_FLIP_Y)) &&
            op->opacity == 255 && j->quarter == 0 && op->sw == src->width &&
            op->sh == src->height && op->width == op->sw &&
            op->height == op->sh && j->x1 - j->x0 == op->sw &&
            j->y1 - j->y0 == op->sh;
  size_t size = (size_t)src->width * src->height * 4;
  if (!*direct && !slot && lane->capacity < size) {
    uint8_t* next = realloc(lane->scratch, size);
    if (!next) return QS_NOMEM;
    lane->scratch = next;
    lane->capacity = size;
  }
  uint8_t* output = *direct ? dst->data + j->y0 * dst->stride + 4 * j->x0
                    : slot  ? slot
                            : lane->scratch;
  size_t pitch = *direct ? dst->stride : (size_t)src->width * 4;
  wll_status status = ctx->api.decode(lane->decoder, src->data, src->length,
                                      output, src->width, src->height, pitch);
  if (status == WLL_ERR_LIMIT) return QS_LIMIT;
  if (status) return status == WLL_ERR_OUT_OF_MEMORY ? QS_NOMEM : QS_BAD_WEBP;
  *src = (qs_view){output, size, pitch, src->width, src->height};
  return QS_OK;
}

static void trim_workspace(qs_lane* lane) {
  if (lane->capacity > ((size_t)8 << 20)) {
    free(lane->scratch);
    lane->scratch = NULL;
    lane->capacity = 0;
  }
}

static int whole(qs_context* ctx, qs_lane* lane, const qs_job* j,
                 const qs_view* dst, int parallel) {
  qs_view src = j->op.src;
  int direct = 0, status = QS_OK;
  if (j->op.flags & QS_WEBP)
    status = decode(ctx, lane, j, dst, &src, parallel, &direct, NULL);
  if (status == QS_OK) {
    if (!direct && !parallel && ctx->limit > 1 && (j->op.flags & QS_WEBP) &&
        !j->op.extrude && (j->x1 - j->x0) * (j->y1 - j->y0) >= 16384) {
      qs_job raw = *j;
      raw.op.src = src;
      raw.op.flags &= ~QS_WEBP;
      unsigned weight =
          j->quarter < 0 || j->op.width != j->op.sw || j->op.height != j->op.sh
              ? 12
              : (j->op.flags & QS_OVER ? 4 : 1);
      qs_plan rows = {
          .width = dst->width,
          .height = dst->height,
          .top = j->y0,
          .bottom = j->y1,
          .jobs = &raw,
          .count = 1,
          .cost = (uint64_t)(j->x1 - j->x0) * (j->y1 - j->y0) * weight};
      status = qs_render(ctx, &rows, dst, 0, 0);
    } else {
      if (!direct) qs_paint(j, &src, dst, j->y0, j->y1, 0);
      if (j->op.extrude) qs_edges(j, dst);
    }
  }
  if (j->op.flags & QS_WEBP) trim_workspace(lane);
  return status;
}

typedef struct {
  qs_context* ctx;
  const qs_plan* plan;
  const qs_view* dst;
  int workers, stripes, clear, zero;
  qs_job* staging;
  size_t stage_count, frame_bytes;
  uint32_t color;
  qs_atomic_size next;
  qs_atomic_int error;
} render_task;

static void draw_lane(void* arg, size_t index) {
  render_task* t = arg;
  const qs_plan* p = t->plan;
#ifndef QUICKWEBP_NO_THREADS
  if (t->staging) {
    qs_lane* lane = t->ctx->lane + index;
    uint8_t* pixels = (uint8_t*)(t->staging + t->stage_count);
    for (size_t i = index; i < t->stage_count; i = qs_atomic_inc(&t->next)) {
      qs_job* j = t->staging + i;
      if (j->op.flags & QS_WEBP) {
        uint8_t* slot = t->frame_bytes ? pixels + i * t->frame_bytes : NULL;
        int direct;
        int status = decode(t->ctx, lane, j, NULL, &j->op.src, t->workers > 1,
                            &direct, slot);
        if (status) {
          qs_atomic_store(&t->error, status);
          return;
        }
        j->op.flags &= ~QS_WEBP;
      }
    }
    return;
  }
#endif
  if (t->stripes) {
    /* Each worker owns complete rows and visits layers in source order. */
    const int first = t->clear ? 0 : p->top;
    const int stop = t->clear ? p->height : p->bottom;
    for (;;) {
      const int a = first + (int)(index * (stop - first) / t->stripes);
      const int b = first + (int)((index + 1) * (stop - first) / t->stripes);
      if (t->clear) qs_clear_rows(t->dst, t->color, a, b);
      size_t begin = 0, end = p->count;
      if (p->ordered && p->count >= 32 && t->workers > 1) {
        /* Both lower and upper edges are monotone. Restrict each worker to
         * the contiguous range of jobs intersecting its band. */
        size_t hi = end;
        while (begin < hi) {
          size_t mid = begin + (hi - begin) / 2;
          if (p->jobs[mid].y1 <= a)
            begin = mid + 1;
          else
            hi = mid;
        }
        size_t lo = begin;
        while (lo < end) {
          size_t mid = lo + (end - lo) / 2;
          if (p->jobs[mid].y0 < b)
            lo = mid + 1;
          else
            end = mid;
        }
      }
      for (size_t i = begin; i < end; ++i) {
        const qs_job* j = p->jobs + i;
        const int y0 = qs_max(a, j->y0), y1 = qs_min(b, j->y1);
        if (y0 < y1) qs_paint(j, &j->op.src, t->dst, y0, y1, t->zero);
      }
      if (t->stripes == t->workers) break;
      index = qs_atomic_inc(&t->next);
      if (index >= (size_t)t->stripes) break;
    }
    return;
  }
  qs_lane* lane = t->ctx->lane + index;
  for (size_t i = index; i < p->count;) {
    if (qs_atomic_load(&t->error)) break;
    int status = whole(t->ctx, lane, p->jobs + i, t->dst, t->workers > 1);
    if (status) {
      qs_atomic_store(&t->error, status);
      break;
    }
    if (t->workers == 1)
      i++;
    else
      i = qs_atomic_inc(&t->next);
  }
}

#if !defined(QUICKWEBP_NO_THREADS) && defined(_WIN32)
typedef struct {
  render_task* task;
  atomic_int lane;
} win_team;

static void CALLBACK scheduled(PTP_CALLBACK_INSTANCE instance, void* context,
                               PTP_WORK work) {
  (void)instance;
  (void)work;
  win_team* team = context;
  int i = atomic_fetch_add_explicit(&team->lane, 1, memory_order_relaxed);
  draw_lane(team->task, (size_t)i);
}
#endif

static void run(render_task* t) {
#ifdef QUICKWEBP_NO_THREADS
  draw_lane(t, 0);
#else
  if (t->workers == 1) {
    draw_lane(t, 0);
    return;
  }
#ifdef _WIN32
  win_team team = {.task = t, .lane = 1};
  PTP_WORK work = CreateThreadpoolWork(scheduled, &team, NULL);
  if (!work) {
    for (int i = 0; i < t->workers; i++) draw_lane(t, (size_t)i);
    return;
  }
  for (int i = 1; i < t->workers; i++) SubmitThreadpoolWork(work);
  draw_lane(t, 0);
  WaitForThreadpoolWorkCallbacks(work, FALSE);
  CloseThreadpoolWork(work);
#else
  dispatch_apply_f((size_t)t->workers,
                   dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), t,
                   draw_lane);
#endif
#endif
}

#ifndef QUICKWEBP_NO_THREADS
/* Decode independent inputs in parallel, then give each compositor
 * worker exclusive rows in the original layer order. Limit decoded
 * storage and job metadata even for very long lists. Larger inputs
 * fall back to one existing scratch surface per worker. */
static int stage_layers(qs_context* ctx, const qs_plan* p, const qs_view* dst,
                        int workers) {
  qs_job local[QS_THREADS];
  qs_job* jobs = local;
  size_t width = (size_t)workers, frame_bytes = 0;
  const size_t slot = (4 * p->largest + 63u) & ~(size_t)63u;
  size_t capacity = (8u << 20) / slot;
  if (capacity > 2048) capacity = 2048;
  if (capacity > p->count) capacity = p->count;
  if (capacity > width) {
    size_t bytes = capacity * (slot + sizeof(*jobs));
    if (ctx->staging_capacity < bytes) {
      qs_job* mem = realloc(ctx->staging, bytes);
      if (mem) {
        ctx->staging = mem;
        ctx->staging_capacity = bytes;
      }
    }
    if (ctx->staging_capacity >= bytes) {
      jobs = ctx->staging;
      width = capacity;
      frame_bytes = slot;
    }
  }
  int result = QS_OK;
  for (size_t start = 0; start < p->count;) {
    int n = (int)(p->count - start < width ? p->count - start : width);
    memcpy(jobs, p->jobs + start, n * sizeof(*jobs));
    render_task stage = {.ctx = ctx,
                         .workers = qs_min(workers, n),
                         .staging = jobs,
                         .stage_count = (size_t)n,
                         .frame_bytes = frame_bytes,
                         .next = (size_t)qs_min(workers, n),
                         .error = 0};
    run(&stage);
    result = qs_atomic_load(&stage.error);
    if (result) break;
    qs_plan rows = {.width = p->width,
                    .height = p->height,
                    .top = p->height,
                    .jobs = jobs,
                    .count = (size_t)n,
                    .ordered = p->ordered,
                    .overlap = 1};
    for (int k = 0; k < n; k++) {
      const qs_job* j = jobs + k;
      rows.top = qs_min(rows.top, j->y0);
      rows.bottom = qs_max(rows.bottom, j->y1);
      unsigned weight =
          j->quarter < 0 || j->op.width != j->op.sw || j->op.height != j->op.sh
              ? 12
              : (j->op.flags & QS_OVER ? 4 : 1);
      rows.cost += (uint64_t)(j->x1 - j->x0) * (j->y1 - j->y0) * weight;
    }
    result = qs_render(ctx, &rows, dst, 0, 0);
    if (result) break;
    start += n;
  }
  for (int i = 0; i < workers; i++) trim_workspace(ctx->lane + i);
  return result;
}
#endif

int qs_render(qs_context* ctx, const qs_plan* p, const qs_view* dst, int clear,
              uint32_t fill) {
  if (!ctx || !p || !qs_valid_view(dst) || p->width != dst->width ||
      p->height != dst->height || (unsigned)clear > QS_ZEROED)
    return QS_INVALID;
  const int blank = clear == QS_ZEROED;
  if (blank) clear = 0;
  if (p->compressed && !ctx->api.decode) return QS_NEED_CODEC;
  if (!p->count) return clear ? qs_fill(dst, fill) : QS_OK;
  const uintptr_t d = (uintptr_t)dst->data;
  /* When the target lies outside the complete range of borrowed sources,
   * it cannot overlap any of them. Staged subplans have no saved range. */
  if (!p->source_end ||
      (d < p->source_end && p->source_begin < d + dst->length)) {
    for (size_t i = 0; i < p->count; i++) {
      const qs_view* src = &p->jobs[i].op.src;
      uintptr_t s = (uintptr_t)src->data;
      if (s < d + dst->length && d < s + src->length) return QS_ALIAS;
    }
  }
  const int stripes = !p->compressed && !p->border;
  const int independent = stripes && !p->overlap;
  const int zero = independent && (blank || (clear && fill == 0));
  /* Do not clear pixels that every job will overwrite, including a known
   * transparent base handled directly by the orthogonal blend loop. */
  if (clear && !p->overlap && p->area == (uint64_t)p->width * p->height &&
      (!p->over || (zero && !p->needs_base)))
    clear = 0;
#ifdef QUICKWEBP_NO_THREADS
  if (!stripes && clear) qs_clear_rows(dst, fill, 0, dst->height);
  render_task t = {.ctx = ctx,
                   .plan = p,
                   .dst = dst,
                   .workers = 1,
                   .stripes = stripes,
                   .clear = clear,
                   .zero = zero,
                   .color = fill,
                   .next = 1,
                   .error = 0};
  run(&t);
  return qs_atomic_load(&t.error);
#else
  int workers = ctx->limit;
  uint64_t grain = 131072;
  uint64_t need = (p->cost + grain - 1) / grain;
#ifdef QS_MATRIX_TILES
  /* At streaming tile speeds a small copy can finish before another
   * worker wakes up. Many tiny draws also have a per-command cost. */
  if (p->area && stripes && !p->transformed && (!p->over || zero)) {
    if (p->area <= 131072u)
      need = 1;
    else if (p->area <= 1048576u) {
      need = (p->count + 447) / 448;
      if (p->area > 589824u && need < 2) need = 2;
    } else if (p->area <= 2359296u && p->count == 1)
      need = 2;
    else
      need = (p->area + 262143u) / 262144u;
  } else if (stripes && p->over && !p->transformed) {
    grain = p->cost <= 1310720u ? 393216 : 655360;
    need = (p->cost + grain - 1) / grain;
  } else if (stripes && p->count == 1 && !p->over) {
    const qs_job* j = p->jobs;
    /* With cached coordinates a nearest-neighbor turn only gathers
     * pixels. The four-tap filter does more work per covered pixel. */
    if (j->quarter < 0 && j->samples && !(j->op.flags & QS_LINEAR))
      need = (p->area + 139263u) / 139264u;
    else if (qs_resized_linear(j) ||
             (j->quarter < 0 && j->samples && (j->op.flags & QS_LINEAR))) {
      uint64_t area = j->quarter < 0 ? (p->area + 1) / 2 : p->area;
      if (area <= 16384u)
        need = 1;
      else if (area <= 36864u)
        need = 2;
      else if (area <= 98304u)
        need = 4;
      else if (area <= 196608u)
        need = 6;
      else
        need = (area + 24575u) / 24576u;
    }
  }
#endif
  if (need < (uint64_t)workers) workers = (int)need;
  if (stripes) {
    workers = qs_min(workers, p->bottom - p->top);
  } else {
    if ((size_t)workers > p->count) workers = (int)p->count;
    /* Bound simultaneous image-sized allocations for large compressed layers.
     */
    while (workers > 1 && p->largest * workers > 16000000u) workers--;
    if (clear) qs_clear_rows(dst, fill, 0, dst->height);
    if (p->overlap) {
      if (workers > 1 && p->compressed && !p->border)
        return stage_layers(ctx, p, dst, workers);
      workers = 1;
    }
  }
  /* The center of a rotated sprite often takes more work than the
   * transparent corners. Give a free worker the next band of complete
   * rows. Limit extra scans when the layer list has no spatial order. */
  workers = qs_max(1, workers);
  int bands = stripes ? workers : 0;
  if (stripes && workers > 1 && p->transformed &&
      (p->count <= 64 || p->ordered)) {
    const int rows = clear ? p->height : p->bottom - p->top;
    int step = 16;
    if (p->count == 1) {
      const qs_job* j = p->jobs;
      if (j->quarter < 0 && j->samples && !(j->op.flags & QS_LINEAR)) step = 32;
    }
    bands = qs_max(workers, qs_min(workers * 12, (rows + step - 1) / step));
  }
  render_task t = {.ctx = ctx,
                   .plan = p,
                   .dst = dst,
                   .workers = workers,
                   .stripes = bands,
                   .clear = clear,
                   .zero = zero,
                   .color = fill,
                   .next = (size_t)workers,
                   .error = 0};
  run(&t);
  return qs_atomic_load(&t.error);
#endif
}

int qs_blit(qs_context* ctx, const qs_command* cmd, const qs_view* dst) {
  if (!ctx || !cmd || !qs_valid_view(dst)) return QS_INVALID;
  qs_job job;
  qs_plan p = {.width = dst->width,
               .height = dst->height,
               .top = dst->height,
               .jobs = &job};
  int err = prepare(ctx, &p, &job, cmd, 0);
  return err ? err : qs_render(ctx, &p, dst, 0, 0);
}
