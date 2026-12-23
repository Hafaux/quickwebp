/* SPDX-License-Identifier: Apache-2.0 */
#ifndef QS_RASTER_H
#define QS_RASTER_H

#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "quicksprites.h"

enum { QS_SIDE = 16384, QS_THREADS = 16, QS_ALIGNED_FRAME = -2 };

typedef struct {
  qs_command op;
  int w, h;           /* Complete rotated extent. */
  int x0, y0, x1, y1; /* Clipped, without extrusion. */
  int quarter;        /* -1 for free rotation, -2 for aligned frame sampling. */
  /* Only general transforms need trigonometry and optional sampling maps.
   * For exact turns the same space holds a precomputed source walk. */
  union {
    struct {
      double cs, sn;
      const uint32_t* samples;
    };
    struct {
      ptrdiff_t step_x, step_y, origin;
    };
  };
} qs_job;

static inline int qs_valid_dimension(int k) { return k > 0 && k <= QS_SIDE; }

static inline int qs_valid_view(const qs_view* v) {
  if (!v || !v->data || !qs_valid_dimension(v->width) ||
      !qs_valid_dimension(v->height))
    return 0;
  size_t row = (size_t)v->width * 4;
  return v->stride >= row && v->stride <= PTRDIFF_MAX / QS_SIDE &&
         v->length >= row + (v->height - 1) * v->stride &&
         v->length <= UINTPTR_MAX - (uintptr_t)v->data;
}

static inline uint32_t qs_get(const uint8_t* p) {
  uint32_t v;
  memcpy(&v, p, sizeof(v));
  return v;
}

static inline void qs_put(uint8_t* p, uint32_t v) { memcpy(p, &v, sizeof(v)); }

static inline int qs_min(int x, int y) { return x < y ? x : y; }
static inline int qs_max(int x, int y) { return x > y ? x : y; }

int qs_geometry(qs_job* job);
void qs_walk(qs_job* job);
#if defined(__clang__) && defined(__ARM_FEATURE_SME) && !defined(QS_NO_SME)
#define QS_MATRIX_TILES 1
#endif
static inline int qs_enlargement(const qs_job* j) {
#ifdef QS_MATRIX_TILES
  const qs_command* op = &j->op;
  return (j->quarter == 0 || j->quarter == 2) &&
         !(op->flags & (QS_OVER | QS_LINEAR)) && op->opacity == 255 &&
         op->width >= op->sw && op->sw >= 16 && j->x1 - j->x0 >= 16 &&
         (op->width != op->sw || op->height != op->sh);
#else
  (void)j;
  return 0;
#endif
}

static inline int qs_resized_linear(const qs_job* j) {
  const qs_command* op = &j->op;
  return j->quarter >= 0 && (op->flags & QS_LINEAR) &&
         (op->width != op->sw || op->height != op->sh) && op->sw >= 2 &&
         op->sh >= 2 && j->x1 - j->x0 >= 4;
}
void qs_lookup(qs_job* job, uint32_t* positions);
void qs_paint(const qs_job* job, const qs_view* src, const qs_view* dst,
              int start, int end, int zero);
void qs_edges(const qs_job* job, const qs_view* dst);
void qs_clear_rows(const qs_view* v, uint32_t color, int y0, int y1);

#endif
