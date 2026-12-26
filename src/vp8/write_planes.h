/* SPDX-License-Identifier: Apache-2.0 */
/* Codes planes that are already in YUV 4:2:0, with settings chosen by the
 * caller. qw_vp8_write() picks both itself. */
#ifndef QUICKWEBP_WRITE_PLANES_H
#define QUICKWEBP_WRITE_PLANES_H

#include <stddef.h>
#include <stdint.h>
#include "vp8/analyze.h"

/* Called between stages. Returns 0 to stop. */
typedef int qw_vp8_stage(void *context);

typedef struct {
  /* Tight planes. Only the alpha and coverage planes may be NULL. */
  const uint8_t *y, *u, *v, *alpha, *coverage;
  int width, height;
  int dense, quality;
  const qw_settings *settings;
  qw_choice *blocks;
  int parts;    /* token partitions, 0 chooses by size */
  int one_mode; /* never tries 4x4 luma modes */
  qw_vp8_stage *stage; /* after prediction, or NULL */
  void *context;
  const uint8_t *alpha_chunk; /* finished ALPH payload or NULL */
  uint32_t alpha_chunk_size;
} qw_vp8_planes;

typedef enum {
  QW_PLANES_OK,
  QW_PLANES_STOPPED,        /* by the stage callback */
  QW_PLANES_MODES_OVERFLOW, /* the first partition does not fit the format */
  QW_PLANES_FAILED          /* see *status */
} qw_planes_result;

/* Free colors under zero alpha to compress better. `coverage` receives the mean
 * alpha of each macroblock and is NULL for the fast preset. */
void qw_vp8_hide(uint8_t *y, uint8_t *u, uint8_t *v, const uint8_t *alpha, int width,
                 int height, int workers, uint8_t *coverage);
/* The file is allocated with malloc. */
qw_planes_result qw_vp8_write_planes(int workers, const qw_vp8_planes *planes, uint8_t **out,
                                     size_t *out_size, qw_status *status);

#endif
