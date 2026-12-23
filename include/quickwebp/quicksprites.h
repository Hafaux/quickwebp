/* SPDX-License-Identifier: Apache-2.0
 * A CPU renderer for tightly packed or strided, straight-alpha RGBA8 pixels.
 * Coordinates are integers from the top left. Positive angles turn clockwise.
 * All buffers supplied by the caller must remain live throughout use. */
#ifndef QUICKSPRITES_H
#define QUICKSPRITES_H

#include <stddef.h>
#include <stdint.h>

#include "wll.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifdef QS_STATIC
#define QS_API
#elif defined(_WIN32)
#ifdef QS_BUILD
#define QS_API __declspec(dllexport)
#else
#define QS_API __declspec(dllimport)
#endif
#else
#define QS_API __attribute__((visibility("default")))
#endif

enum {
  QS_OK,
  QS_INVALID,
  QS_NOMEM,
  QS_BAD_WEBP,
  QS_ALIAS,
  QS_NO_FIT,
  QS_NEED_CODEC,
  QS_LIMIT
};

enum {
  QS_OVER = 1,   /* Default is an exact replacement. */
  QS_FLIP_X = 2, /* Reflections happen before rotation. */
  QS_FLIP_Y = 4,
  QS_LINEAR = 8, /* Filter in premultiplied RGBA. */
  QS_WEBP = 16,  /* src.data points to a complete still WebP. */
  QS_FRAME = 32, /* Borrow a packed subview with logical transparent margins. */
  QS_STORED_90 = 64 /* With QS_FRAME, storage was rotated clockwise. */
};

/* Full WebP draws may omit all dimensions and crop fields. The decoder
 * inspects the header once at compile time and enforces this default limit.
 * Explicit dimensions must exactly match the header. */
enum { QS_DEFAULT_MAX_PIXELS = 32000000 };

typedef struct {
  uint8_t* data;
  size_t length, stride;
  int width, height;
} qs_view;

typedef struct {
  qs_view src;
  int x, y;
  /* Normally a source crop. With QS_FRAME, src is the stored RGBA rectangle,
   * sx/sy are its offsets in the upright image, sw/sh are the full upright
   * dimensions including transparent margins. The latter mode requires
   * extrude=0 and can read a rotated frame without copying or unturning it. */
  int sx, sy, sw, sh;
  int width, height; /* Size after scaling, before rotation. */
  int flags, opacity, extrude;
  double angle;
} qs_command;

typedef struct {
  int x, y, w, h;
} qs_rect;

/* Optional WebP entry points. The compositor itself has no codec dependency.
 * Initializer for a C application linked to QuickWebP. */
typedef struct {
  wll_status (*get_info)(const uint8_t*, size_t, int*, int*);
  wll_decoder* (*create)(void);
  void (*destroy)(wll_decoder*);
  wll_status (*set_threads)(wll_decoder*, int);
  wll_status (*set_limit)(wll_decoder*, size_t);
  wll_status (*decode)(wll_decoder*, const uint8_t*, size_t, uint8_t*, int, int,
                       size_t);
} qs_webp_api;

/* The plan has already checked the pixel count or matched explicit source
 * dimensions. Keep the input and workspace limits for each decoder. */
static inline wll_decoder* qs_webp_decoder_new(void) {
  wll_decoder* dec = wll_decoder_new();
  if (dec)
    wll_decoder_set_limits(dec, SIZE_MAX, WLL_DEFAULT_MAX_INPUT_BYTES,
                           WLL_DEFAULT_MAX_WORKSPACE_BYTES);
  return dec;
}

#define QS_WEBP_API             \
  {wll_get_info,                \
   qs_webp_decoder_new,         \
   wll_decoder_free,            \
   wll_decoder_set_threads,     \
   wll_decoder_set_cache_limit, \
   wll_decoder_decode}

typedef struct qs_context qs_context;
typedef struct qs_plan qs_plan;

/* One context per calling thread. Zero chooses a worker count by workload.
 * Plans borrow source buffers. Pixel contents may change between calls.
 * Encoded inputs must be immutable. Plans can be shared between contexts. */
QS_API qs_context* qs_create(int workers, const qs_webp_api* api);
QS_API void qs_destroy(qs_context* ctx);
QS_API int qs_extent(int width, int height, double angle, int* w, int* h);
QS_API int qs_compile(qs_context* ctx, int width, int height,
                      const qs_command* ops, size_t count, qs_plan** out);
/* Optional. Before sharing a new plan, cache lookup positions for supported
 * transforms within a byte budget. Pixel values are always read at render
 * time. Returns the bytes actually retained. A zero return leaves a fully
 * usable uncached plan. Repeated calls keep the first successful cache. */
QS_API size_t qs_cache_samples(qs_plan* plan, size_t limit);
QS_API void qs_free(qs_plan* plan);

enum {
  QS_KEEP = 0,  /* Preserve existing pixels. */
  QS_CLEAR = 1, /* Initialize the whole sheet to fill. */
  QS_ZEROED = 2 /* The caller has already zeroed every RGBA pixel. */
};

/* The target cannot overlap any input. A failed WebP decode can leave partial
 * output. With QS_CLEAR, fill uses the byte order R,G,B,A in memory.
 * Layers composite in command order even when workers run concurrently. */
QS_API int qs_render(qs_context* ctx, const qs_plan* plan, const qs_view* dst,
                     int clear, uint32_t fill);
QS_API int qs_blit(qs_context* ctx, const qs_command* cmd, const qs_view* dst);
QS_API int qs_fill(const qs_view* dst, uint32_t fill);
QS_API int qs_bounds(const qs_view* src, unsigned threshold, qs_rect* rect);

/* Pack rectangles on a single page. border is reserved on every side of
 * every rectangle. Returned x,y are the positions of the unpadded pixels.
 * A rotated rectangle has a 90 degree clockwise turn. */
typedef struct {
  int width, height, x, y, rotated;
} qs_item;

QS_API int qs_pack(qs_item* items, size_t count, int max_width, int max_height,
                   int rotate, int border, int power_of_two, int* width,
                   int* height);
QS_API int qs_pack_fast(qs_item* items, size_t count, int max_width,
                        int max_height, int rotate, int border,
                        int power_of_two, int* width, int* height);

typedef struct {
  int max_width, max_height, allow_rotate, padding, extrude;
  int power_of_two, trim, tight;
} qs_options;

typedef struct {
  int x, y, w, h, rotated;
  int original_w, original_h;
  int sx, sy, sw, sh;
} qs_frame;

/* Compile a sheet in source order. A zero stride denotes a complete WebP.
 * If its dimensions are unknown, set them both to zero to use the default
 * pixel limit. Supply decoded pixels for trimming. The caller provides one
 * qs_frame per input. The plan borrows image data, not the descriptor array.
 * Render onto transparent black so padding and empty frames stay clear. */
QS_API int qs_compile_atlas(qs_context* ctx, const qs_options* options,
                            const qs_view* sources, size_t count,
                            qs_frame* frames, int* width, int* height,
                            qs_plan** out);

#ifdef __cplusplus
}
#endif
#endif
