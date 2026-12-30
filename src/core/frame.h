/* Private still-frame interface. All sizes exclude RIFF headers and padding. */
#ifndef QUICKWEBP_FRAME_H
#define QUICKWEBP_FRAME_H
#include "core/workspace.h"
#include "webp/quickwebp.h"

/* Resolve the requested thread count at the start of each operation. */
int qw_call_workers(int requested);

/* Where to look for copies: at one position with the same hash, only nearby, or in up to
 * seven rows above. QW_MASK_WHOLE is like QW_MASK_DICT, but does not divide the image. */
typedef enum { QW_MASK_DICT, QW_MASK_LOCAL, QW_MASK_NEAR, QW_MASK_WHOLE } qw_mask_search;
/* With a nonzero limit, only return masks strictly smaller than it. */
uint8_t *qw_encode_mask(const uint8_t *alpha, int w, int h, int workers, qw_mask_search search,
                        uint32_t limit, uint32_t *bytes);

typedef struct {
  const uint8_t *image;
  size_t size;
  int width, height;
  const uint8_t *alpha;
  size_t alpha_size;
  int lossless;
} qw_frame;

qw_status qw_parse(const uint8_t *data, size_t size, qw_frame *frame);

/* A caller may supply a ready alpha plane, or a job to fill it during
 * color decoding. Only the first pending rows need a separate merge. */
typedef struct {
  const uint8_t *plane;
  qw_status (*load)(void *context);
  void *context;
  int pending;
} qw_alpha;

qw_status qw_vp8_read(qw_workspace *mem, int workers, const qw_frame *frame, uint8_t *rgba,
                      size_t stride, qw_alpha *alpha);
qw_status qw_vp8l_read(qw_workspace *mem, int workers, const qw_frame *frame, uint8_t *rgba,
                       size_t stride);
/* Validate codec headers without allocating a pixel buffer. */
qw_status qw_vp8_check(const qw_frame *frame);
qw_status qw_vp8l_check(qw_workspace *mem, const qw_frame *frame);
qw_status qw_vp8l_mask(qw_workspace *mem, int workers, const uint8_t *src, size_t bytes,
                       uint8_t *mask, int width, int height);

qw_status qw_vp8l_write(qw_workspace *mem, int workers, int level, const uint8_t *rgba,
                        int width, int height, size_t stride, uint8_t **out, size_t *out_size);
/* Fill the writer's YUV planes and return 1 for an active alpha plane,
 * 0 for opaque pixels, or -1 on allocation failure. */
typedef int qw_vp8_import(const void *source, int width, int height, uint8_t *y, uint8_t *u,
                          uint8_t *v, uint8_t *a);
qw_status qw_vp8_write_from(qw_workspace *mem, int workers, int dense, const void *source,
                            qw_vp8_import *load, int width, int height, int quality,
                            uint8_t **out, size_t *out_size);
qw_status qw_vp8_write(qw_workspace *mem, int workers, int dense, const uint8_t *rgba,
                       int width, int height, size_t stride, int quality,
                       const uint8_t *alpha_lut, uint8_t **out, size_t *out_size);
#endif
