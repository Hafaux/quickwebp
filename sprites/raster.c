/* SPDX-License-Identifier: Apache-2.0 */
#include "interpolate.h"
#include "pixel.h"
#include "tiles.h"

int qs_geometry(qs_job* j) {
  int w = j->op.width, h = j->op.height;
  if (!qs_valid_dimension(w) || !qs_valid_dimension(h) ||
      !isfinite(j->op.angle))
    return QS_INVALID;
  double angle = j->op.angle;
  if (angle >= 360.0 || angle <= -360.0) angle = fmod(angle, 360.0);
  if (angle < 0) angle += 360.0;
  if (angle == 360.0) angle = 0.0;
  int q = (int)(angle / 90);
  if (angle == q * 90.0) {
    static const int trig[] = {0, 1, 0, -1, 0};
    j->quarter = q;
    j->cs = trig[q + 1];
    j->sn = trig[q];
    j->w = q & 1 ? h : w;
    j->h = q & 1 ? w : h;
  } else {
    j->quarter = -1;
    const double r = angle * (3.14159265358979323846 / 180.);
    j->cs = cos(r);
    j->sn = sin(r);
    j->w = (int)ceil(fabs(j->cs) * w + fabs(j->sn) * h);
    j->h = (int)ceil(fabs(j->cs) * h + fabs(j->sn) * w);
  }
  return QS_OK;
}

int qs_extent(int width, int height, double angle, int* w, int* h) {
  if (!w || !h) return QS_INVALID;
  qs_job j = {.op = {.width = width, .height = height, .angle = angle}};
  int status = qs_geometry(&j);
  if (status) return status;
  *w = j.w;
  *h = j.h;
  return QS_OK;
}

static inline void fill_row(uint8_t* p, int n, uint32_t color) {
  if (!color) {
    memset(p, 0, (size_t)n * 4);
    return;
  }
  for (int i = 0; i < n; ++i) qs_put(p + 4 * i, color);
}

void qs_clear_rows(const qs_view* v, uint32_t color, int y0, int y1) {
  if (v->stride == (size_t)v->width * 4) {
    fill_row(v->data + y0 * v->stride, (y1 - y0) * v->width, color);
    return;
  }
  for (int y = y0; y < y1; ++y)
    fill_row(v->data + y * v->stride, v->width, color);
}

int qs_fill(const qs_view* dst, uint32_t color) {
  if (!qs_valid_view(dst)) return QS_INVALID;
  qs_clear_rows(dst, color, 0, dst->height);
  return QS_OK;
}

static inline unsigned max_alpha16(const uint8_t* p) {
  const qs_u4 lo = qs_max4(qs_load4(p), qs_load4(p + 16));
  const qs_u4 hi = qs_max4(qs_load4(p + 32), qs_load4(p + 48));
  return qs_reduce_max4(qs_max4(lo, hi)) >> 24;
}

/* Return the unchanged edge if the entire strip is transparent. */
static inline int first_above(const uint8_t* p, int right, unsigned cutoff) {
  int x = 0;
  while (x + 16 <= right && max_alpha16(p + 4 * x) <= cutoff) x += 16;
  while (x + 4 <= right &&
         (qs_reduce_max4(qs_load4(p + 4 * x)) >> 24) <= cutoff)
    x += 4;
  while (x < right && p[4 * x + 3] <= cutoff) x++;
  return x;
}

static inline int last_above(const uint8_t* p, int width, int left,
                             unsigned cutoff) {
  int x = width;
  while (x >= left + 16 && max_alpha16(p + 4 * (x - 16)) <= cutoff) x -= 16;
  while (x >= left + 4 &&
         (qs_reduce_max4(qs_load4(p + 4 * (x - 4))) >> 24) <= cutoff)
    x -= 4;
  while (x > left && p[4 * x - 1] <= cutoff) x--;
  return x - 1;
}

int qs_bounds(const qs_view* src, unsigned threshold, qs_rect* rect) {
  if (!qs_valid_view(src) || !rect || threshold > 255) return QS_INVALID;
  int width = src->width, height = src->height;
  int left = width, right = -1, top = 0, bottom = height - 1;
  if (threshold < 255) {
    for (; top <= bottom; ++top) {
      const uint8_t* p = src->data + top * src->stride;
      left = first_above(p, width, threshold);
      if (left == width) continue;
      right = last_above(p, width, left + 1, threshold);
      break;
    }
  }
  if (right < 0) {
    *rect = (qs_rect){0, 0, 0, 0};
    return QS_OK;
  }
  for (; bottom > top; --bottom) {
    const uint8_t* p = src->data + bottom * src->stride;
    int x = first_above(p, width, threshold);
    if (x == width) continue;
    left = qs_min(left, x);
    right = qs_max(right, last_above(p, width, x + 1, threshold));
    break;
  }
  /* Interior rows can only extend the horizontal bounds. Once the full
   * width has been found, the rest of the image cannot change the result. */
  for (int y = top + 1; y < bottom && (left || right + 1 < width); y++) {
    const uint8_t* p = src->data + y * src->stride;
    if (left) left = first_above(p, left, threshold);
    if (right + 1 < width) right = last_above(p, width, right + 1, threshold);
  }
  *rect = (qs_rect){left, top, right - left + 1, bottom - top + 1};
  return QS_OK;
}

/* Transpose four rows in registers. A clockwise/counterclockwise turn
 * selects the row order on load and the column order on output. */
static inline void transpose4(const uint8_t* p, ptrdiff_t step, int flipped,
                              uint8_t* to, size_t stride, int over,
                              unsigned opacity) {
  const qs_u4 a = qs_load4(p), b = qs_load4(p + step);
  const qs_u4 c = qs_load4(p + 2 * step), d = qs_load4(p + 3 * step);
  const qs_u4 ab0 = __builtin_shufflevector(a, b, 0, 4, 1, 5);
  const qs_u4 ab1 = __builtin_shufflevector(a, b, 2, 6, 3, 7);
  const qs_u4 cd0 = __builtin_shufflevector(c, d, 0, 4, 1, 5);
  const qs_u4 cd1 = __builtin_shufflevector(c, d, 2, 6, 3, 7);
  const qs_u4 r0 = __builtin_shufflevector(ab0, cd0, 0, 1, 4, 5);
  const qs_u4 r1 = __builtin_shufflevector(ab0, cd0, 2, 3, 6, 7);
  const qs_u4 r2 = __builtin_shufflevector(ab1, cd1, 0, 1, 4, 5);
  const qs_u4 r3 = __builtin_shufflevector(ab1, cd1, 2, 3, 6, 7);
  qs_store4(to, flipped ? r3 : r0, over, opacity);
  qs_store4(to + stride, flipped ? r2 : r1, over, opacity);
  qs_store4(to + 2 * stride, flipped ? r1 : r2, over, opacity);
  qs_store4(to + 3 * stride, flipped ? r0 : r3, over, opacity);
}

/* The decoded scratch surface is packed. A direct decoder write never
 * reaches the renderer. Compile flips, crop and clipping into three offsets. */
void qs_walk(qs_job* j) {
  const qs_command* op = &j->op;
  const int c = (int)j->cs, s = (int)j->sn;
  const int fx = (op->flags & QS_FLIP_X) ? -1 : 1;
  const int fy = (op->flags & QS_FLIP_Y) ? -1 : 1;
  const int ox = op->sx + ((c + s) * fx < 0 ? op->sw - 1 : 0);
  const int oy = op->sy + ((c - s) * fy < 0 ? op->sh - 1 : 0);
  const ptrdiff_t pitch = (op->flags & QS_WEBP) ? 4 * (ptrdiff_t)op->src.width
                                                : (ptrdiff_t)op->src.stride;
  const ptrdiff_t dx = 4 * c * fx - pitch * s * fy;
  const ptrdiff_t dy = 4 * s * fx + pitch * c * fy;
  j->step_x = dx;
  j->step_y = dy;
  j->origin = oy * pitch + 4 * ox + (j->x0 - op->x) * dx + (j->y0 - op->y) * dy;
}

static inline void orthogonal(const qs_job* j, const qs_view* src,
                              const qs_view* dst, int start, int end, int over,
                              unsigned opacity) {
  const ptrdiff_t dx = j->step_x, dy = j->step_y;
  const int w = j->x1 - j->x0, h = end - start;
  const uint8_t* from = src->data + j->origin + (start - j->y0) * dy;
  uint8_t* to = dst->data + start * dst->stride + 4 * j->x0;
#ifdef QS_MATRIX_TILES
  if (over == QS_ON_ZERO && (w == 16 || w >= 32) && h >= 8) {
    if (j->quarter & 1) {
      ptrdiff_t step = (ptrdiff_t)dst->stride;
      if (dy < 0) {
        from += (h - 1) * dy;
        to += (h - 1) * step;
        step = -step;
      }
      qs_over_turn(from, dx, to, step, w, h);
      return;
    }
    const uint8_t* left = dx < 0 ? from - 4 * (w - 1) : from;
    if (qs_over_rows(left, dy, to, (ptrdiff_t)dst->stride, w, h, dx < 0))
      return;
  }

  if (!over && opacity == 255 && (j->quarter & 1) && w >= 16 && h >= 16) {
    /* A shifted view can make every wide vertical store cross a line.
     * Render disjoint borders with four-pixel tiles, then use full-width
     * transfers only in the aligned middle. */
    const int lead = ((0u - (uintptr_t)to) & 63u) >> 2;
    if (lead && w >= 32 && !((uintptr_t)to & 3u) && !(dst->stride & 63u) &&
        !(h & 3)) {
      const int stop = lead + ((w - lead) & ~15);
      for (int y = 0; y < h; y += 4) {
        const uint8_t* p = from + y * dy + (dy < 0 ? -12 : 0);
        uint8_t* q = to + y * dst->stride;
        for (int x = lead - 4; x >= 0; x -= 4)
          transpose4(p + x * dx, dx, dy < 0, q + 4 * x, dst->stride, 0, 255);
        for (int x = stop; x + 4 <= w; x += 4)
          transpose4(p + x * dx, dx, dy < 0, q + 4 * x, dst->stride, 0, 255);
      }
      for (int x = 0; x < (lead & 3); x++)
        for (int y = 0; y < h; y++)
          qs_put(to + y * dst->stride + x * 4, qs_get(from + y * dy + x * dx));
      for (int x = w - ((w - stop) & 3); x < w; x++)
        for (int y = 0; y < h; y++)
          qs_put(to + y * dst->stride + x * 4, qs_get(from + y * dy + x * dx));
      ptrdiff_t step = (ptrdiff_t)dst->stride;
      if (dy < 0) {
        from += (h - 1) * dy;
        to += (h - 1) * step;
        step = -step;
      }
      qs_turn_tiles(from + lead * dx, dx, to + lead * 4, step, stop - lead, h);
      return;
    }
    if (!(((uintptr_t)to | dst->stride) & 63u) || w * h > 16384 || w < 32) {
      ptrdiff_t step = (ptrdiff_t)dst->stride;
      if (dy < 0) {
        from += (h - 1) * dy;
        to += (h - 1) * step;
        step = -step;
      }
      qs_turn_tiles(from, dx, to, step, w, h);
      return;
    }
  }
#endif
  if (!over && opacity == 255 && !(j->quarter & 1)) {
    const size_t row = (size_t)4 * w;
    if (dx == 4 && dy == (ptrdiff_t)row && row == dst->stride) {
      memcpy(to, from, row * h);
      return;
    }
#ifdef QS_MATRIX_TILES
    if (dx < 0 && dy == -(ptrdiff_t)row && row == dst->stride &&
        (size_t)w * h >= 128) {
      int pixels = w * h;
#ifdef __ARM_FEATURE_SME2
      if (pixels >= 256 &&
          qs_reverse_frame(from - 4 * (pixels - 1), to, pixels,
                           (size_t)w * (j->y1 - j->y0) > (5u << 20)))
        return;
#endif
      if (qs_stream_rows(from - 4 * (pixels - 1), 0, to, 0, pixels, 1, 1))
        return;
    }
    if (w >= 16 && h >= 4 && (size_t)w * h >= 256) {
      const uint8_t* left = dx < 0 ? from - 4 * (w - 1) : from;
      if (qs_stream_rows(left, dy, to, (ptrdiff_t)dst->stride, w, h, dx < 0))
        return;
    }
#endif
    if (dx == 4) {
      /* Small tiles benefit from inlining each row copy. */
      if (w == 16) {
        for (int i = 0; i < h; i++)
          memcpy(to + i * dst->stride, from + i * dy, 64);
      } else if (w == 8) {
        for (int i = 0; i < h; i++)
          memcpy(to + i * dst->stride, from + i * dy, 32);
      } else {
        for (int i = 0; i < h; i++)
          memcpy(to + i * dst->stride, from + i * dy, row);
      }
      return;
    }
  }
  int y = 0;
  if (j->quarter & 1) {
    /* Keep a short group of source cache lines active for tall sprites. */
    for (int base = 0; base < w; base += 32) {
      int stop = qs_min(base + 32, w);
      for (y = 0; y + 4 <= h; y += 4) {
        const uint8_t* p = from + y * dy;
        uint8_t* q = to + y * dst->stride;
        int x = base;
        for (; x + 4 <= stop; x += 4) {
          const uint8_t* a = p + x * dx + (dy < 0 ? -12 : 0);
          transpose4(a, dx, dy < 0, q + x * 4, dst->stride, over, opacity);
        }
        for (; x < stop; x++) {
          for (int r = 0; r < 4; ++r)
            qs_store(q + r * dst->stride + 4 * x, qs_get(p + x * dx + r * dy),
                     over, opacity);
        }
      }
    }
  }
  for (; y < h; y++) {
    const uint8_t* p = from + y * dy;
    uint8_t* q = to + y * dst->stride;
    int x = 0;
    if (!(j->quarter & 1)) {
      if (dx == 4) {
        for (; x + 4 <= w; x += 4)
          qs_store4(q + 4 * x, qs_load4(p + 4 * x), over, opacity);
      } else {
        for (; x + 4 <= w; x += 4) {
          qs_u4 a = qs_load4(p - 4 * x - 12);
          qs_store4(q + 4 * x, __builtin_shufflevector(a, a, 3, 2, 1, 0), over,
                    opacity);
        }
      }
    }
    for (; x < w; x++) qs_store(q + 4 * x, qs_get(p + x * dx), over, opacity);
  }
}

static inline uint32_t sample(const uint8_t* p, size_t pitch, int x, int y,
                              int w, int h, int clamp) {
  if ((unsigned)x >= (unsigned)w || (unsigned)y >= (unsigned)h) {
    if (!clamp) return 0;
    x = qs_max(0, qs_min(x, w - 1));
    y = qs_max(0, qs_min(y, h - 1));
  }
  return qs_get(p + y * pitch + 4 * x);
}

static inline unsigned mix(unsigned a, unsigned b, unsigned c, unsigned d,
                           unsigned wa, unsigned wb, unsigned wc, unsigned wd,
                           unsigned sum) {
  return ((a & 255) * wa + (b & 255) * wb + (c & 255) * wc + (d & 255) * wd +
          sum / 2) /
         sum;
}

static inline uint64_t red_blue(uint32_t c) {
  return (c & 255u) | ((uint64_t)(c & 0x00ff0000u) << 16);
}

static inline uint32_t lerp4(uint32_t a, uint32_t b, uint32_t c, uint32_t d,
                             unsigned u, unsigned v) {
  if (!((a | b | c | d) >> 24)) return 0;
  if (a == b && a == c && a == d) return a;
  /* Multiplying weights by alpha first prevents invisible colors from
   * bleeding into visible pixels. The largest rounded sum fits in uint32. */
  unsigned wa = (256 - u) * (256 - v), wb = u * (256 - v), wc = (256 - u) * v,
           wd = u * v;
  if (((a & b & c & d) >> 24) == 255) {
    /* No division is needed when all four effective alphas are 255.
     * Red and blue each have their own 32-bit accumulator. */
    const uint64_t rb = red_blue(a) * wa + red_blue(b) * wb + red_blue(c) * wc +
                        red_blue(d) * wd + UINT64_C(0x0000800000008000);
    const unsigned g =
        (((a >> 8) & 255u) * wa + ((b >> 8) & 255u) * wb +
         ((c >> 8) & 255u) * wc + ((d >> 8) & 255u) * wd + 32768u) >>
        16;
    return 0xff000000u | ((uint32_t)(rb >> 16) & 255u) | (g << 8) |
           ((uint32_t)(rb >> 32) & 0xff0000u);
  }
  wa *= a >> 24;
  wb *= b >> 24;
  wc *= c >> 24;
  wd *= d >> 24;
  unsigned sum = wa + wb + wc + wd;
  const unsigned alpha = (sum + 32768) >> 16;
  if (!alpha) return 0;
  return (alpha << 24) | mix(a, b, c, d, wa, wb, wc, wd, sum) |
         (mix(a >> 8, b >> 8, c >> 8, d >> 8, wa, wb, wc, wd, sum) << 8) |
         (mix(a >> 16, b >> 16, c >> 16, d >> 16, wa, wb, wc, wd, sum) << 16);
}

typedef struct {
  size_t first, second;
  unsigned fraction;
} qs_tap;

static inline qs_tap axis_tap(int x, int out, int in, double k, size_t step) {
  const double pos = (x + .5 - .5 * out) * k + .5 * in - .5;
  int i = (int)floor(pos);
  unsigned frac = (unsigned)((pos - i) * 256. + .5);
  return (qs_tap){(size_t)qs_max(0, qs_min(in - 1, i)) * step,
                  (size_t)qs_max(0, qs_min(in - 1, i + 1)) * step, frac};
}

static inline size_t nearest_tap(int x, int out, int in, double k,
                                 size_t step) {
  const double pos = (x + .5 - .5 * out) * k + .5 * in;
  return (size_t)qs_max(0, qs_min(in - 1, (int)pos)) * step;
}

#ifdef QS_MATRIX_TILES
static inline void qs_axis(uint32_t* positions, int begin, int n, int out,
                           int in, double k) {
  for (int i = 0; i < n; ++i)
    positions[i] = (uint32_t)nearest_tap(begin + i, out, in, k, 1);
}

/* Bound temporary storage even for a very wide sheet. A compiled plan
 * can supply both axes directly. */
static int enlarge(const qs_job* j, const uint8_t* from, size_t pitch,
                   const qs_view* dst, int start, int end, double dx,
                   double dy) {
  const qs_command* op = &j->op;
  const int w = j->x1 - j->x0;
  uint8_t* out = dst->data + start * dst->stride + j->x0 * 4;
  if (j->samples) {
    return qs_wide_resize(from, pitch, out, dst->stride, j->samples,
                          j->samples + w + start - j->y0, w, end - start,
                          op->sw);
  }
  enum { STRIP = 2048 };
  uint32_t cols[STRIP], rows[STRIP];
  for (int x = 0; x < w; x += STRIP) {
    int pos = x && w - x < 64 ? w - 64 : x;
    int a = qs_min(STRIP, w - pos);
    qs_axis(cols, j->x0 + pos - op->x, a, j->w, op->sw, dx);
    for (int y = start; y < end; y += STRIP) {
      int b = qs_min(STRIP, end - y);
      qs_axis(rows, y - op->y, b, j->h, op->sh, dy);
      if (!qs_wide_resize(from, pitch,
                          out + (y - start) * dst->stride + 4 * pos,
                          dst->stride, cols, rows, a, b, op->sw))
        return 0;
    }
  }
  return 1;
}
#endif

/* Each entry contains an offset in pixels and a fraction in 0..256. Clamp
 * at either end by assigning the boundary pixel the entire weight. The
 * second tap is always valid, even if its contribution is zero. */
static inline void qs_filter_axis(uint32_t* values, int start, int n, int out,
                                  int in, double k) {
  for (int x = 0; x < n; x++) {
    const double pos = (start + x + .5 - .5 * out) * k + .5 * in - .5;
    int i = (int)floor(pos);
    unsigned frac = (unsigned)((pos - i) * 256. + .5);
    values[x] = i < 0         ? 0
                : i >= in - 1 ? ((unsigned)(in - 2) << 9) | 256u
                              : ((unsigned)i << 9) | frac;
  }
}
static inline qs_u4 qs_read_pairs(const uint8_t* a, const uint8_t* b) {
  qs_u4 pixels;
  memcpy(&pixels, a, 8);
  memcpy((uint8_t*)&pixels + 8, b, 8);
  return pixels;
}

static inline qs_u4 qs_sample4(const uint8_t* p0, const uint8_t* p1,
                               const uint8_t* p2, const uint8_t* p3,
                               size_t pitch, qs_u4 fractions) {
  qs_u4 top0 = qs_read_pairs(p0, p1);
  qs_u4 top1 = qs_read_pairs(p2, p3);
  qs_u4 bot0 = qs_read_pairs(p0 + pitch, p1 + pitch);
  qs_u4 bot1 = qs_read_pairs(p2 + pitch, p3 + pitch);
  qs_u4 a = __builtin_shufflevector(top0, top1, 0, 2, 4, 6);
  qs_u4 b = __builtin_shufflevector(top0, top1, 1, 3, 5, 7);
  qs_u4 c = __builtin_shufflevector(bot0, bot1, 0, 2, 4, 6);
  qs_u4 d = __builtin_shufflevector(bot0, bot1, 1, 3, 5, 7);
  return qs_filter4(a, b, c, d, fractions & 511u, fractions >> 16);
}

static inline __attribute__((always_inline)) void qs_filter_strip(
    const uint8_t* restrict src, size_t pitch, uint8_t* restrict dst,
    size_t stride, const uint32_t* cols, const uint32_t* rows, int w, int h,
    int over, unsigned opacity, int swap, int narrow) {
  const size_t xs = swap ? pitch : 4, ys = swap ? 4 : pitch;
  int x = 0;
  for (; x + 4 <= w; x += 4) {
    qs_u4 tap = qs_load4((const uint8_t*)(cols + x));
    qs_u4 u = tap & 511u, positions = tap >> 9;
#ifdef QS_TABLE4
    if (narrow) {
      unsigned high = positions[0] > positions[3] ? positions[0] : positions[3];
      unsigned base = high < 4 ? 0 : high - 3;
      qs_u4 map = (positions - base) * 0x04040404u + 0x03020100u;
      for (int y = 0; y < h; y++) {
        const uint32_t row = rows[y];
        const uint8_t* top = src + (row >> 9) * pitch + 4 * base;
        const uint8_t* bottom = top + pitch;
        qs_u4 a = qs_table4(top, map), b = qs_table4(top + 4, map);
        qs_u4 c = qs_table4(bottom, map), d = qs_table4(bottom + 4, map);
        qs_u4 result = qs_filter4(a, b, c, d, u, qs_splat_u4(row & 511u));
        qs_store4(dst + y * stride + x * 4, result, over, opacity);
      }
      continue;
    }
#else
    (void)narrow;
#endif
    const size_t x0 = positions[0] * xs, x1 = positions[1] * xs,
                 x2 = positions[2] * xs, x3 = positions[3] * xs;
    for (int y = 0; y < h; y++) {
      const uint32_t row = rows[y];
      const uint8_t* t = src + (row >> 9) * ys;
      const uint32_t v = row & 511u;
      qs_u4 f = swap ? (u << 16) | v : u | (v << 16);
      qs_u4 result = qs_sample4(t + x0, t + x1, t + x2, t + x3, pitch, f);
      qs_store4(dst + y * stride + x * 4, result, over, opacity);
    }
  }
  for (; x < w; x++) {
    const uint8_t* p = src + (cols[x] >> 9) * xs;
    unsigned u = cols[x] & 511u;
    for (int y = 0; y < h; y++) {
      const uint8_t* q = p + (rows[y] >> 9) * ys;
      const unsigned v = rows[y] & 511u;
      const uint32_t s = lerp4(qs_get(q), qs_get(q + xs), qs_get(q + ys),
                               qs_get(q + xs + ys), u, v);
      qs_store(dst + y * stride + x * 4, s, over, opacity);
    }
  }
}

static void qs_scaled_block(const qs_job* j, const uint8_t* src, size_t pitch,
                            uint8_t* dst, size_t stride, const uint32_t* cols,
                            const uint32_t* rows, int width, int h) {
  const qs_command* op = &j->op;
  const int swap = j->quarter & 1;
  const int over = op->flags & QS_OVER;
  const unsigned opacity = (unsigned)op->opacity;
  /* When magnifying, four consecutive positions span at most four
   * columns. Each horizontal shuffle also needs a fifth pixel for its
   * right neighbors. Other cases load four independent pixel pairs. */
  const int narrow = !swap && op->width >= op->sw && op->sw >= 5;
  for (int y = 0; y < h; y += 32) {
    int b = qs_min(32, h - y);
    uint8_t* out = dst + y * stride;
    if (!over && opacity == 255)
      qs_filter_strip(src, pitch, out, stride, cols, rows + y, width, b, 0, 255,
                      swap, narrow);
    else
      qs_filter_strip(src, pitch, out, stride, cols, rows + y, width, b, over,
                      opacity, swap, narrow);
  }
}

static void qs_resample(const qs_job* j, const uint8_t* from, size_t pitch,
                        const qs_view* dst, int start, int end, double dx,
                        double dy, int nx, int ny) {
  const qs_command* op = &j->op;
  const int w = j->x1 - j->x0;
  uint8_t* out = dst->data + start * dst->stride + j->x0 * 4;
  if (j->samples) {
    qs_scaled_block(j, from, pitch, out, dst->stride, j->samples,
                    j->samples + w + start - j->y0, w, end - start);
    return;
  }
  enum { STRIP = 1024 };
  uint32_t cols[STRIP], rows[STRIP];
  for (int x = 0; x < w; x += STRIP) {
    int a = qs_min(STRIP, w - x);
    qs_filter_axis(cols, j->x0 + x - op->x, a, j->w, nx, dx);
    for (int y = start; y < end; y += STRIP) {
      int b = qs_min(STRIP, end - y);
      qs_filter_axis(rows, y - op->y, b, j->h, ny, dy);
      qs_scaled_block(j, from, pitch, out + (y - start) * dst->stride + 4 * x,
                      dst->stride, cols, rows, a, b);
    }
  }
}
/* For a quarter turn, each output coordinate depends on just one input
 * axis. Compute the sample positions once per short block of columns. Keep
 * the phase and the half-pixel origin identical to the general filter. */
static void scaled(const qs_job* j, const uint8_t* from, size_t pitch,
                   const qs_view* dst, int start, int end, double kx,
                   double ky) {
  const qs_command* op = &j->op;
  const int swap = j->quarter & 1;
  const size_t xs = swap ? pitch : 4, ys = swap ? 4 : pitch;
  const double dx = swap ? -j->sn * ky : j->cs * kx;
  const double dy = swap ? j->sn * kx : j->cs * ky;
  const int nx = swap ? op->sh : op->sw, ny = swap ? op->sw : op->sh;
  const int over = op->flags & QS_OVER;
  const unsigned opacity = (unsigned)op->opacity;
  enum { BLOCK = 128 };
  if (!(op->flags & QS_LINEAR)) {
#ifdef QS_MATRIX_TILES
    if (qs_enlargement(j) && enlarge(j, from, pitch, dst, start, end, dx, dy))
      return;
#endif
    size_t offsets[BLOCK];
    for (int base = j->x0; base < j->x1; base += BLOCK) {
      int n = qs_min(BLOCK, j->x1 - base);
      for (int x = 0; x < n; x++)
        offsets[x] = nearest_tap(base - op->x + x, j->w, nx, dx, xs);
      for (int y = start; y < end; y++) {
        const uint8_t* row = from + nearest_tap(y - op->y, j->h, ny, dy, ys);
        uint8_t* to = dst->data + y * dst->stride + 4 * base;
        int x = 0;
        for (; x + 4 <= n; x += 4) {
          qs_u4 pixels = {
              qs_get(row + offsets[x]), qs_get(row + offsets[x + 1]),
              qs_get(row + offsets[x + 2]), qs_get(row + offsets[x + 3])};
          qs_store4(to + 4 * x, pixels, over, opacity);
        }
        for (; x < n; x++)
          qs_store(to + 4 * x, qs_get(row + offsets[x]), over, opacity);
      }
    }
    return;
  }
  if (qs_resized_linear(j)) {
    qs_resample(j, from, pitch, dst, start, end, dx, dy, nx, ny);
    return;
  }
  qs_tap columns[BLOCK];
  for (int base = j->x0; base < j->x1; base += BLOCK) {
    int n = qs_min(BLOCK, j->x1 - base);
    for (int x = 0; x < n; ++x)
      columns[x] = axis_tap(base - op->x + x, j->w, nx, dx, xs);
    for (int y = start; y < end; ++y) {
      const qs_tap r = axis_tap(y - op->y, j->h, ny, dy, ys);
      const uint8_t *a = from + r.first, *b = from + r.second;
      uint8_t* to = dst->data + y * dst->stride + 4 * base;
      for (int x = 0; x < n; ++x) {
        const qs_tap c = columns[x];
        const uint32_t s = lerp4(qs_get(a + c.first), qs_get(a + c.second),
                                 qs_get(b + c.first), qs_get(b + c.second),
                                 c.fraction, r.fraction);
        qs_store(to + 4 * x, s, over, opacity);
      }
    }
  }
}

static inline uint32_t cached_linear(const uint8_t* src, size_t pitch,
                                     size_t offset, uint32_t frac, int w,
                                     int h) {
  const unsigned u = frac & 511, v = (frac >> 16) & 511;
  if (!(frac >> 31)) {
    const uint8_t* p = src + offset;
    return lerp4(qs_get(p), qs_get(p + 4), qs_get(p + pitch),
                 qs_get(p + pitch + 4), u, v);
  }
  const int x = (int)(offset & 65535) - 1, y = (int)(offset >> 16) - 1;
  return lerp4(sample(src, pitch, x, y, w, h, 0),
               sample(src, pitch, x + 1, y, w, h, 0),
               sample(src, pitch, x, y + 1, w, h, 0),
               sample(src, pitch, x + 1, y + 1, w, h, 0), u, v);
}

static inline void cached_paint(const qs_job* j, const uint8_t* from,
                                size_t pitch, const qs_view* dst, int start,
                                int end) {
  const qs_command* op = &j->op;
  const int filter = op->flags & QS_LINEAR, over = op->flags & QS_OVER;
  const int w = op->flags & QS_FRAME ? op->src.width : op->sw;
  const int h = op->flags & QS_FRAME ? op->src.height : op->sh;
  const unsigned opacity = (unsigned)op->opacity;
  const int width = j->x1 - j->x0;
  const size_t step = 2 + width * (filter ? 2 : 1);
  const uint32_t* row = j->samples + step * (start - j->y0);
  for (int y = start; y < end; y++, row += step) {
    uint8_t* out = dst->data + y * dst->stride + j->x0 * 4;
    const int first = (int)row[0], last = (int)row[1];
    if (!over) {
      if (first) memset(out, 0, (size_t)first * 4);
      if (last < width) memset(out + last * 4, 0, (size_t)(width - last) * 4);
    }
    const uint32_t* map = row + 2;
    out += first * 4;
    const int n = last - first;
    if (filter) {
      int x = 0;
      while (x < n) {
        if (x + 4 <= n) {
          const uint32_t* points = map + 2 * x;
          const qs_u4 fr = {points[1], points[3], points[5], points[7]};
          if (!(qs_reduce_max4(fr) >> 31)) {
            const qs_u4 value =
                qs_sample4(from + points[0], from + points[2], from + points[4],
                           from + points[6], pitch, fr);
            qs_store4(out + 4 * x, value, over, opacity);
            x += 4;
            continue;
          }
        }
        uint32_t rgba =
            cached_linear(from, pitch, map[2 * x], map[2 * x + 1], w, h);
        qs_store(out + x * 4, rgba, over, opacity);
        x++;
      }
    } else {
      int x = 0;
      for (; x + 4 <= n; x += 4) {
        qs_u4 rgba = {qs_get(from + map[x]), qs_get(from + map[x + 1]),
                      qs_get(from + map[x + 2]), qs_get(from + map[x + 3])};
        qs_store4(out + x * 4, rgba, over, opacity);
      }
      for (; x < n; x++)
        qs_store(out + 4 * x, qs_get(from + map[x]), over, opacity);
    }
  }
}

/* Sample one point near the source edge, or store its position in the
 * cache. An outside tap gets biased signed coordinates instead of a
 * pointer to a pixel outside the image. */
static inline void qs_sample_one(const qs_job* j, const uint8_t* src,
                                 size_t pitch, uint8_t* dst, uint32_t* row,
                                 int x, int first, int sx, int sy, int w, int h,
                                 int turn, int linear, int over,
                                 unsigned opacity, double a, double b) {
  const qs_command* op = &j->op;
  if (linear) {
    if (j->quarter == QS_ALIGNED_FRAME) {
      a = a < .5 ? .5 : a > op->sw - .5 ? op->sw - .5 : a;
      b = b < .5 ? .5 : b > op->sh - .5 ? op->sh - .5 : b;
    }
    a -= .5;
    b -= .5;
  }
  int i = (int)floor(a), k = (int)floor(b);
  unsigned u = 0, v = 0;
  if (linear) {
    u = (unsigned)((a - i) * 256. + .5);
    v = (unsigned)((b - k) * 256. + .5);
  }
  i -= sx;
  k -= sy;
  if (turn) {
    int col = w - 1 - k - linear;
    k = i;
    i = col;
    unsigned f = 256 - v;
    v = u;
    u = f;
  }
  size_t offset;
  uint32_t f = u | (v << 16);
  if (linear &&
      ((unsigned)i >= (unsigned)(w - 1) || (unsigned)k >= (unsigned)(h - 1))) {
    offset = (unsigned)(i + 1) | ((unsigned)(k + 1) << 16);
    f |= 0x80000000u;
  } else {
    offset = k * pitch + 4 * i;
  }
  if (row) {
    uint32_t* out = row + 2 + (x - first) * (1 + linear);
    *out = (uint32_t)offset;
    if (linear) out[1] = f;
  } else {
    uint32_t value = linear ? cached_linear(src, pitch, offset, f, w, h)
                            : qs_get(src + offset);
    qs_store(dst + 4 * x, value, over, opacity);
  }
}

typedef struct {
  double step, offset, scale, center, inv_scale, inv_step;
} qs_coordinate;
static inline double qs_at(const qs_coordinate* q, double x) {
  return (q->step * x + q->offset) * q->scale + q->center;
}
/* Find a transition in a monotone sequence of pixel-center coordinates.
 * Division gives a starting guess. Re-evaluating the original expression
 * keeps values right on the boundary consistent with the scalar renderer. */
static inline int qs_transition(const qs_coordinate* q, double origin, int n,
                                double bound, int reverse) {
  if (q->step == 0.) return qs_at(q, origin) < bound ? n : 0;
  if (!q->inv_step) {
    /* At an almost parallel edge, the estimated crossing can be
     * many pixels away. Bisect the rounded expression itself. */
    int lo = 0, hi = n;
    while (lo < hi) {
      int mid = (lo + hi) / 2;
      if ((qs_at(q, origin + mid) >= bound) == reverse)
        lo = mid + 1;
      else
        hi = mid;
    }
    return lo;
  }
  double near =
      ((bound - q->center) * q->inv_scale - q->offset) * q->inv_step - origin;
  int i = near <= 0 ? 0 : near >= n ? n : (int)__builtin_ceil(near);
  while (i > 0 && ((qs_at(q, origin + i - 1) >= bound) != reverse)) --i;
  while (i < n && ((qs_at(q, origin + i) >= bound) == reverse)) ++i;
  return i;
}
typedef struct {
  int lo, hi;
} qs_span;
static inline void qs_intersect(qs_span* s, const qs_coordinate* q,
                                double origin, int n, double lo, double hi) {
  const int rev = q->step != 0 && ((q->step < 0) != (q->scale < 0));
  int begin = qs_transition(q, origin, n, rev ? hi : lo, rev);
  int end = qs_transition(q, origin, n, rev ? lo : hi, rev);
  s->lo = qs_max(s->lo, begin);
  s->hi = qs_min(s->hi, end);
}
#if defined(__clang__)
typedef double qs_d4 __attribute__((ext_vector_type(4)));
#else
typedef double qs_d4 __attribute__((vector_size(32)));
#endif
/* Interior samples have no out-of-range taps. Use the same evaluation
 * order and double precision as the scalar edge code. */
static inline __attribute__((always_inline)) void qs_interior(
    const qs_coordinate* a, const qs_coordinate* b, double u,
    const uint8_t* src, size_t pitch, uint8_t* dst, uint32_t* rowmap, int first,
    int x, int stop, int sx, int sy, int width, int turn, int linear, int over,
    unsigned opacity) {
  const qs_d4 start = {u, u + 1, u + 2, u + 3};
#ifdef __clang__
#pragma clang loop unroll_count(2)
#endif
  for (; x + 4 <= stop; x += 4) {
    qs_d4 pos = start + (double)x;
    qs_d4 col = (pos * a->step + a->offset) * a->scale + a->center;
    qs_d4 row = (pos * b->step + b->offset) * b->scale + b->center;
    if (linear) {
      col -= .5;
      row -= .5;
    }
    qs_u4 i = __builtin_convertvector(col, qs_u4);
    qs_u4 j = __builtin_convertvector(row, qs_u4);
    qs_u4 fx = {0}, fy = {0};
    if (linear) {
      fx = __builtin_convertvector(
          (col - __builtin_convertvector(i, qs_d4)) * 256. + .5, qs_u4);
      fy = __builtin_convertvector(
          (row - __builtin_convertvector(j, qs_d4)) * 256. + .5, qs_u4);
    }
    i -= (unsigned)sx;
    j -= (unsigned)sy;
    qs_u4 offsets =
        turn ? ((unsigned)(width - 1 - linear) - j) * 4u + i * (unsigned)pitch
             : i * 4u + j * (unsigned)pitch;

    qs_u4 frac = turn ? (256u - fy) | (fx << 16) : fx | (fy << 16);
    if (rowmap) {
      uint8_t* out = (uint8_t*)(rowmap + 2 + (x - first) * (1 + linear));
      if (linear) {
        qs_put4(out, __builtin_shufflevector(offsets, frac, 0, 4, 1, 5));
        qs_put4(out + 16, __builtin_shufflevector(offsets, frac, 2, 6, 3, 7));
      } else
        qs_put4(out, offsets);
    } else {
      const uint8_t *p = src + offsets[0], *q = src + offsets[1],
                    *r = src + offsets[2], *s = src + offsets[3];
      qs_u4 value = linear
                        ? qs_sample4(p, q, r, s, pitch, frac)
                        : (qs_u4){qs_get(p), qs_get(q), qs_get(r), qs_get(s)};
      qs_store4(dst + x * 4, value, over, opacity);
    }
  }
}
/* Both a one-off draw and a reusable map walk the same scanlines.
 * The active span includes partially covered edges. The inner span
 * contains only pixels whose entire sampling footprint is in bounds. */
static inline __attribute__((always_inline)) void qs_affine_rows(
    const qs_job* j, const uint8_t* src, size_t pitch, const qs_view* dst,
    uint32_t* map, int start, int end, double kx, double ky, int linear,
    int over, unsigned opacity) {
  const qs_command* op = &j->op;
  int n = j->x1 - j->x0;
  int frame = op->flags & QS_FRAME, turn = op->flags & QS_STORED_90;
  int sx = frame ? op->sx : 0, sy = frame ? op->sy : 0;
  int width = frame ? op->src.width : op->sw,
      height = frame ? op->src.height : op->sh;
  int ex = sx + (turn ? height : width), ey = sy + (turn ? width : height);
  const double u = j->x0 - op->x + .5 - .5 * j->w;
  const double ext = .5 * linear;
  const int vectors =
      (size_t)(height - 1) * pitch + (size_t)4 * width <= UINT32_MAX;
  for (int y = start; y < end; y++) {
    double v = y - op->y + .5 - .5 * j->h;
    const qs_coordinate a = {j->cs,    j->sn * v,
                             kx,       op->sw * .5,
                             1.0 / kx, fabs(j->cs) < 1.e-9 ? 0 : 1.0 / j->cs};
    const qs_coordinate b = {-j->sn,   j->cs * v,
                             ky,       op->sh * .5,
                             1.0 / ky, fabs(j->sn) < 1.e-9 ? 0 : -1.0 / j->sn};
    uint8_t* out = map ? NULL : dst->data + y * dst->stride + j->x0 * 4;
    uint32_t* row =
        map ? map + (size_t)(y - start) * (2 + n * (1 + linear)) : NULL;
    qs_span active = {0, n};
    qs_intersect(&active, &a, u, n, sx - ext, ex + ext);
    qs_intersect(&active, &b, u, n, sy - ext, ey + ext);
    if (active.hi <= active.lo) {
      if (row)
        row[0] = row[1] = 0;
      else if (!over)
        memset(out, 0, n * 4u);
      continue;
    }
    if (row) {
      row[0] = (unsigned)active.lo;
      row[1] = (unsigned)active.hi;
    } else if (!over) {
      if (active.lo) memset(out, 0, active.lo * 4u);
      if (active.hi < n) memset(out + 4 * active.hi, 0, (n - active.hi) * 4u);
    }
    qs_span core = active;
    if (linear) {
      qs_intersect(&core, &a, u, n, sx + ext, ex - ext);
      qs_intersect(&core, &b, u, n, sy + ext, ey - ext);
    }
    int x = active.lo;
    if (vectors && core.hi >= core.lo + 4) {
      for (; x < core.lo; x++) {
        qs_sample_one(j, src, pitch, out, row, x, active.lo, sx, sy, width,
                      height, turn, linear, over, opacity, qs_at(&a, u + x),
                      qs_at(&b, u + x));
      }
      qs_interior(&a, &b, u, src, pitch, out, row, active.lo, x, core.hi, sx,
                  sy, width, turn, linear, over, opacity);
      x += (core.hi - x) & ~3;
    }
    for (; x < active.hi; x++) {
      qs_sample_one(j, src, pitch, out, row, x, active.lo, sx, sy, width,
                    height, turn, linear, over, opacity, qs_at(&a, u + x),
                    qs_at(&b, u + x));
    }
  }
}

/* Cache inverse mapping for an often-repeated rotation. The intersection
 * of a row and the transformed crop is a single interval. Only its covered
 * pixels need offsets. A linear edge stores the signed sample coordinates
 * biased by one instead of forming a pointer outside the image. */
void qs_lookup(qs_job* j, uint32_t* positions) {
  const qs_command* op = &j->op;
  const double kx =
      (double)op->sw / op->width * ((op->flags & QS_FLIP_X) ? -1 : 1);
  const double ky =
      (double)op->sh / op->height * ((op->flags & QS_FLIP_Y) ? -1 : 1);
  const size_t pitch =
      op->flags & QS_WEBP ? (size_t)op->src.width * 4 : op->src.stride;
#ifdef QS_MATRIX_TILES
  if (qs_enlargement(j)) {
    int w = j->x1 - j->x0;
    qs_axis(positions, j->x0 - op->x, w, j->w, op->sw, j->cs * kx);
    qs_axis(positions + w, j->y0 - op->y, j->y1 - j->y0, j->h, op->sh,
            j->cs * ky);
    j->samples = positions;
    return;
  }
#endif
  if (qs_resized_linear(j)) {
    int swap = j->quarter & 1;
    int w = j->x1 - j->x0;
    qs_filter_axis(positions, j->x0 - op->x, w, j->w, swap ? op->sh : op->sw,
                   swap ? -j->sn * ky : j->cs * kx);
    qs_filter_axis(positions + w, j->y0 - op->y, j->y1 - j->y0, j->h,
                   swap ? op->sw : op->sh, swap ? j->sn * kx : j->cs * ky);
    j->samples = positions;
    return;
  }
  j->samples = positions;
  if (op->flags & QS_LINEAR)
    qs_affine_rows(j, NULL, pitch, NULL, positions, j->y0, j->y1, kx, ky, 1, 0,
                   255);
  else
    qs_affine_rows(j, NULL, pitch, NULL, positions, j->y0, j->y1, kx, ky, 0, 0,
                   255);
}
static void transformed(const qs_job* j, const qs_view* src, const qs_view* dst,
                        int start, int end) {
  const qs_command* op = &j->op;
  const uint8_t* from = op->flags & QS_FRAME
                            ? src->data
                            : src->data + op->sy * src->stride + 4 * op->sx;
  if (j->quarter < 0 && j->samples) {
    cached_paint(j, from, src->stride, dst, start, end);
    return;
  }
  const double kx =
      (double)op->sw / op->width * ((op->flags & QS_FLIP_X) ? -1 : 1);
  const double ky =
      (double)op->sh / op->height * ((op->flags & QS_FLIP_Y) ? -1 : 1);
  if (j->quarter >= 0) {
    scaled(j, from, src->stride, dst, start, end, kx, ky);
    return;
  }

  const int over = op->flags & QS_OVER;
  const unsigned opacity = (unsigned)op->opacity;
  if (op->flags & QS_LINEAR)
    qs_affine_rows(j, from, src->stride, dst, NULL, start, end, kx, ky, 1, over,
                   opacity);
  else
    qs_affine_rows(j, from, src->stride, dst, NULL, start, end, kx, ky, 0, over,
                   opacity);
}

void qs_paint(const qs_job* j, const qs_view* src, const qs_view* dst,
              int start, int end, int zero) {
  const qs_command* op = &j->op;
  if (j->quarter < 0 || op->width != op->sw || op->height != op->sh) {
    transformed(j, src, dst, start, end);
    return;
  }
  if (!(op->flags & QS_OVER) && op->opacity == 255)
    orthogonal(j, src, dst, start, end, 0, 255);
  else if (zero && op->opacity == 255)
    orthogonal(j, src, dst, start, end, QS_ON_ZERO, 255);
  else if (op->opacity == 255)
    orthogonal(j, src, dst, start, end, 1, 255);
  else
    orthogonal(j, src, dst, start, end, op->flags & QS_OVER,
               (unsigned)op->opacity);
}

void qs_edges(const qs_job* j, const qs_view* dst) {
  const int n = j->op.extrude;
  const size_t stride = dst->stride;
  for (int y = j->y0; y < j->y1; y++) {
    uint8_t* row = dst->data + y * stride;
    fill_row(row + 4 * (j->x0 - n), n, qs_get(row + 4 * j->x0));
    fill_row(row + 4 * j->x1, n, qs_get(row + 4 * (j->x1 - 1)));
  }
  size_t size = 4u * (unsigned)(j->x1 - j->x0 + 2 * n);
  uint8_t* a = dst->data + (size_t)j->y0 * stride + 4 * (j->x0 - n);
  uint8_t* b = dst->data + (size_t)(j->y1 - 1) * stride + 4 * (j->x0 - n);
  for (int y = 1; y <= n; y++) {
    memcpy(a - y * stride, a, size);
    memcpy(b + y * stride, b, size);
  }
}
