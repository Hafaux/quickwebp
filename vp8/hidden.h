/* Avoid spending luma bits on noise behind a transparent mask. Chroma
 * already used alpha weights during import. The alpha plane is read-only. */
#ifndef QUICKWEBP_HIDDEN_H
#define QUICKWEBP_HIDDEN_H
#include <arm_neon.h>
#include <string.h>
#include "native/parallel.h"

static void smooth_mask_row(uint8_t *y, uint8_t *u, uint8_t *v,
                            const uint8_t *a, int width, int rows) {
  const int half = (width + 1) / 2;
  int continuation = 0;
  uint8_t first_y = 0, first_u = 0, first_v = 0;
  for (int x = 0; x < width; x += 8) {
    const int cols = qw_min(width - x, 8);
    if (cols != 8 || rows != 8) {
      unsigned n = 0, sum = 0;
      for (int r = 0; r < rows; ++r)
        for (int c = 0; c < cols; ++c) {
          int i = r * width + x + c;
          if (a[i]) {
            sum += y[i];
            n++;
          }
        }
      if (n && n != (unsigned)(cols * rows))
        for (int r = 0; r < rows; ++r)
          for (int c = 0; c < cols; ++c) {
            int i = r * width + x + c;
            if (!a[i]) y[i] = (uint8_t)(sum / n);
          }
      continue;
    }
    uint8x8_t keep[8];
    uint8x8_t totals = vdup_n_u8(0);
    for (int r = 0; r < 8; r++) {
      keep[r] = vcgt_u8(vld1_u8(a + x + width * r), vdup_n_u8(0));
      totals = vsub_u8(totals, keep[r]);
    }
    unsigned n = vaddv_u8(totals);
    if (!n) {
      /* A run of empty squares has no visible sample to extrapolate from.
       * Keep its first color so a solid transparent border stays uniform. */
      if (!continuation) {
        first_y = y[x];
        first_u = u[x / 2];
        first_v = v[x / 2];
        continuation = 1;
      }
      for (int r = 0; r < 8; r++) vst1_u8(y + width * r + x, vdup_n_u8(first_y));
      for (int r = 0; r < 4; r++) {
        memset(u + half * r + x / 2, first_u, 4);
        memset(v + half * r + x / 2, first_v, 4);
      }
    } else {
      continuation = 0;
      if (n == 64) continue;
      uint16x8_t sum = vdupq_n_u16(0);
      uint8x8_t values[8];
      for (int r = 0; r < 8; r++) {
        values[r] = vand_u8(vld1_u8(y + width * r + x), keep[r]);
        sum = vaddw_u8(sum, values[r]);
      }
      const uint8x8_t mean = vdup_n_u8((uint8_t)(vaddvq_u16(sum) / n));
      for (int r = 0; r < 8; r++)
        vst1_u8(y + width * r + x, vbsl_u8(keep[r], values[r], mean));
    }
  }
}

typedef struct {
  uint8_t *y, *u, *v;
  const uint8_t *mask;
  int width, height, groups, jobs;
} HiddenJob;

static void hide_rows(void *context, size_t k) {
  const HiddenJob *p = context;
  const int begin = (int)k * p->groups / p->jobs;
  const int end = ((int)k + 1) * p->groups / p->jobs;
  for (int i = begin; i < end; ++i) {
    const int off = 8 * i * p->width, uv = 4 * i * ((p->width + 1) / 2);
    smooth_mask_row(p->y + off, p->u + uv, p->v + uv, p->mask + off,
                    p->width, qw_min(p->height - 8 * i, 8));
  }
}

static void hide_colors(uint8_t *y, uint8_t *u, uint8_t *v, const uint8_t *a,
                        int width, int height, int workers) {
  const int groups = (height + 7) / 8;
  const int jobs = qw_min(groups, qw_workers(workers, width * height, 32768));
  HiddenJob ctx = {y, u, v, a, width, height, groups, jobs};
  qw_parallel(jobs, &ctx, hide_rows);
}
#endif
