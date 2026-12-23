#ifndef QUICKWEBP_OPACITY_H
#define QUICKWEBP_OPACITY_H
#include "core/frame.h"

uint8_t *qw_opacity_pack(uint8_t *a, int width, int height, int workers,
                         int dense, uint32_t *bytes);
qw_status qw_opacity_read(qw_workspace *mem, int workers, const uint8_t *data,
                           size_t bytes, uint8_t *alpha, int width, int height);
void qw_opacity_merge(int workers, const uint8_t *alpha, int width, int height,
                      uint8_t *rgba, size_t stride);
#endif
