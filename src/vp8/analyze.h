/* SPDX-License-Identifier: Apache-2.0 */

/* Per-macroblock coding choices and the frame's quantizers and filters.
 * All decisions depend only on source pixels, so they are complete before
 * the first macroblock is predicted or coded. */
#ifndef QUICKWEBP_ANALYZE_H
#define QUICKWEBP_ANALYZE_H
#include <stdint.h>

#include "core/workspace.h"
#include "webp/quickwebp.h"

typedef struct {
  uint8_t seg;   /* below qw_settings.groups */
  uint8_t small; /* 1 for sixteen 4x4 luma predictions, 0 for one 16x16 */
  uint8_t uv;    /* 0 DC, 1 TM, 2 V, 3 H. Only DC and TM are chosen. */
} qw_choice;

/* q and filter are absolute. Entries at or beyond `groups` are unused by the
 * picture and repeat the last group, as the reference encoder's header does.
 * That header's frame-wide values are q[0] and the largest filter. The other
 * quantizer fields are signed offsets.
 *
 * With several groups, the segment map is worth sending only if one of the tree
 * probabilities (255 * zeros + all / 2) / all differs from 255. Otherwise every
 * `seg` is 0, so the map may be omitted. */
typedef struct {
  int groups, q[4], filter[4], ydc, y2dc, y2ac, uvdc, uvac, simple, sharpness,
      i4_delta;
} qw_settings;

/* y has a pitch of `width`, u and v of (width + 1) / 2. `blocks` receives
 * ceil(width / 16) * ceil(height / 16) entries in raster order. The result is
 * the same for every worker count. */
qw_status qw_analyze(qw_workspace *mem, int workers, const uint8_t *y,
                      const uint8_t *u, const uint8_t *v, int width, int height,
                      int quality, qw_settings *settings, qw_choice *blocks);
#endif
