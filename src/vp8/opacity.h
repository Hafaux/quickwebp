#ifndef QUICKWEBP_OPACITY_H
#define QUICKWEBP_OPACITY_H
#include "core/frame.h"

/* Both encoders start with the raw plane's size as an exclusive bound.
 * Only a smaller payload takes ownership of the current selection. */
typedef struct {
  uint8_t *data;
  uint32_t size;
} qw_opacity_best;

void qw_opacity_consider(qw_opacity_best *best, const uint8_t *plane, int width, int height,
                         int workers, int filter, qw_mask_search search);
void qw_opacity_search(qw_opacity_best *best, const uint8_t *alpha, int width, int height,
                       int workers);
uint8_t *qw_opacity_pack(const uint8_t *a, int width, int height, int workers,
                         uint32_t *bytes);
qw_status qw_opacity_read(qw_workspace *mem, int workers, const uint8_t *data,
                           size_t bytes, uint8_t *alpha, int width, int height);
void qw_opacity_merge(int workers, const uint8_t *alpha, int width, int height,
                      uint8_t *rgba, size_t stride);
#endif
