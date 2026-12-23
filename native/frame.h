/* Private still-frame interface. All sizes exclude RIFF headers and padding. */
#ifndef QUICKWEBP_FRAME_H
#define QUICKWEBP_FRAME_H
#include "native/mem.h"
#include "native/wll.h"

typedef enum { QW_MASK_DICT, QW_MASK_LOCAL, QW_MASK_NEAR } qw_mask_search;
uint8_t* qw_encode_mask(uint8_t* alpha, int w, int h, int workers,
                        qw_mask_search search, uint32_t* bytes);

typedef struct {
  const uint8_t *image;
  size_t size;
  int width, height;
  const uint8_t *alpha;
  size_t alpha_size;
  int lossless;
} qw_frame;

wll_status qw_parse(const uint8_t *data, size_t size, qw_frame *frame);

/* A caller may supply a ready alpha plane, or a job to fill it during
 * color decoding. Only the first pending rows need a separate merge. */
typedef struct {
  const uint8_t *plane;
  wll_status (*load)(void *context);
  void *context;
  int pending;
} qw_alpha;

wll_status qw_vp8_read(wll_mem *mem, int workers, const qw_frame *frame,
                       uint8_t *rgba, size_t stride, qw_alpha *alpha);
wll_status qw_vp8l_read(wll_mem *mem, int workers, const qw_frame *frame,
                        uint8_t *rgba, size_t stride);
wll_status qw_vp8l_mask(wll_mem *mem, int workers, const uint8_t *src, size_t bytes,
                        uint8_t *mask, int width, int height);

wll_status qw_vp8l_write(wll_mem *mem, int workers, int level, const uint8_t *rgba,
                         int width, int height, size_t stride, uint8_t **out,
                         size_t *out_size);
wll_status qw_vp8_write(wll_mem *mem, int workers, int dense, const uint8_t *rgba,
                        int width, int height, size_t stride, int quality,
                        const uint8_t *alpha_lut, uint8_t **out, size_t *out_size);
#endif
