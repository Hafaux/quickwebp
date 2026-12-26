/* RFC 6386 §15. In either direction an edge spans 16 lanes: one luma
 * block or both chroma blocks. Walk in groups of four lines, retaining
 * each filtered group until it has also met its next neighbour. */
#ifndef QUICKWEBP_READ_FILTER_H
#define QUICKWEBP_READ_FILTER_H
#include "vp8/read_bits.h"
#include "vp8/pixels.h"
#include "vp8/read_rgba.h"

typedef struct {
  uint8x16_t a, b, c, d;
} Lines;

static inline Lines columns(const uint8_t *p, const uint8_t *second, int step) {
  uint8x16_t a = read_square(p, step);
  uint8x16_t b = read_square(p + step * 4, step);
  uint8x16_t c = read_square(second, step);
  uint8x16_t d = read_square(second + step * 4, step);
  uint8x16_t lo = vuzp1q_u8(a, b), hi = vuzp1q_u8(c, d);
  uint8x16_t odd0 = vuzp2q_u8(a, b), odd1 = vuzp2q_u8(c, d);
  return (Lines){vuzp1q_u8(lo, hi), vuzp1q_u8(odd0, odd1), vuzp2q_u8(lo, hi),
                 vuzp2q_u8(odd0, odd1)};
}

static inline void store_columns(uint8_t *p, uint8_t *second, int step, Lines s) {
  uint8x16_t lo = vzip1q_u8(s.a, s.c), hi = vzip2q_u8(s.a, s.c);
  uint8x16_t odd0 = vzip1q_u8(s.b, s.d), odd1 = vzip2q_u8(s.b, s.d);
  put_square(p, step, vzip1q_u8(lo, odd0));
  put_square(p + step * 4, step, vzip2q_u8(lo, odd0));
  put_square(second, step, vzip1q_u8(hi, odd1));
  put_square(second + step * 4, step, vzip2q_u8(hi, odd1));
}

static inline uint8x16_t filter_line(const uint8_t *a, const uint8_t *b, int uv) {
  return uv ? vcombine_u8(vld1_u8(a), vld1_u8(b)) : vld1q_u8(a);
}

static inline void store_line(uint8_t *a, uint8_t *b, int uv, uint8x16_t v) {
  if (uv) {
    vst1_u8(a, vget_low_u8(v));
    vst1_u8(b, vget_high_u8(v));
  } else {
    vst1q_u8(a, v);
  }
}

static inline Lines read_lines(const uint8_t *p, const uint8_t *other, int pitch,
                               int vertical, int uv) {
  if (vertical) return columns(p, uv ? other : p + pitch * 8, pitch);
  return (Lines){filter_line(p, other, uv), filter_line(p + pitch, other + pitch, uv),
                 filter_line(p + pitch * 2, other + pitch * 2, uv),
                 filter_line(p + pitch * 3, other + pitch * 3, uv)};
}

static inline void write_lines(uint8_t *p, uint8_t *other, int pitch, int vertical,
                               int uv, Lines s) {
  if (vertical) {
    store_columns(p, uv ? other : p + pitch * 8, pitch, s);
  } else {
    store_line(p, other, uv, s.a);
    store_line(p + pitch, other + pitch, uv, s.b);
    store_line(p + pitch * 2, other + pitch * 2, uv, s.c);
    store_line(p + pitch * 3, other + pitch * 3, uv, s.d);
  }
}

static inline int8x16_t signed_pixel(uint8x16_t p) {
  return vreinterpretq_s8_u8(veorq_u8(p, vdupq_n_u8(128)));
}

static inline int8x16_t weight(int8x16_t w, int n) {
  int8x8_t factor = vdup_n_s8(n);
  int16x8_t bias = vdupq_n_s16(63);
  int16x8_t lo = vmlal_s8(bias, vget_low_s8(w), factor);
  int16x8_t hi = vmlal_s8(bias, vget_high_s8(w), factor);
  return vcombine_s8(vshrn_n_s16(lo, 7), vshrn_n_s16(hi, 7));
}

static inline __attribute__((always_inline)) void adjust(Lines *p, Lines *q, Filter f,
                                                         int outer, int simple) {
  uint8x16_t gap = vabdq_u8(p->d, q->a);
  uint8x16_t far = vshrq_n_u8(vabdq_u8(p->c, q->b), 1);
  uint8x16_t score = vqaddq_u8(vqaddq_u8(gap, gap), far);
  uint8x16_t ok = vcleq_u8(score, vdupq_n_u8(f.edge + 4 * outer));
  uint8x16_t high = vdupq_n_u8(255);
  if (!simple) {
    uint8x16_t near = vmaxq_u8(vabdq_u8(p->c, p->d), vabdq_u8(q->a, q->b));
    uint8x16_t left = vmaxq_u8(vabdq_u8(p->a, p->b), vabdq_u8(p->b, p->c));
    uint8x16_t right = vmaxq_u8(vabdq_u8(q->b, q->c), vabdq_u8(q->c, q->d));
    uint8x16_t worst = vmaxq_u8(near, vmaxq_u8(left, right));
    high = vcgtq_u8(near, vdupq_n_u8(f.variance));
    ok = vandq_u8(ok, vcleq_u8(worst, vdupq_n_u8(f.inner)));
  }
  int8x16_t slope = vqsubq_s8(signed_pixel(q->a), signed_pixel(p->d));
  int8x16_t w = vqsubq_s8(signed_pixel(p->c), signed_pixel(q->b));
  if (!outer) w = vandq_s8(w, vreinterpretq_s8_u8(high));
  /* Repeated saturated addition is exact: all three increments have
   * the same sign. The edge threshold bounds the accepted slopes. */
  w = vqaddq_s8(vqaddq_s8(vqaddq_s8(w, slope), slope), slope);
  w = vandq_s8(w, vreinterpretq_s8_u8(ok));
  int8x16_t a = vshrq_n_s8(vqaddq_s8(w, vdupq_n_s8(4)), 3);
  int8x16_t b = vshrq_n_s8(vqaddq_s8(w, vdupq_n_s8(3)), 3);
  if (!simple) {
    int8x16_t side;
    if (outer) {
      int8x16_t low = vbicq_s8(w, vreinterpretq_s8_u8(high));
      int8x16_t center = weight(low, 27);
      a = vbslq_s8(high, a, center);
      b = vbslq_s8(high, b, center);
      side = weight(low, 18);
      int8x16_t tail = weight(low, 9);
      p->b = vsqaddq_u8(p->b, tail);
      q->c = vsqaddq_u8(q->c, vnegq_s8(tail));
    } else {
      side = vbicq_s8(vrshrq_n_s8(a, 1), vreinterpretq_s8_u8(high));
    }
    p->c = vsqaddq_u8(p->c, side);
    q->b = vsqaddq_u8(q->b, vnegq_s8(side));
  }
  p->d = vsqaddq_u8(p->d, b);
  q->a = vsqaddq_u8(q->a, vnegq_s8(a));
}

static inline __attribute__((always_inline)) void sweep(uint8_t *p, uint8_t *other,
                                                        int pitch, int vertical,
                                                        int uv, Filter f, int simple,
                                                        int outer, int inside) {
  if (!outer && !inside) return;
  const int delta = vertical ? 4 : pitch * 4;
  Lines current = read_lines(p, other, pitch, vertical, uv);
  if (outer) {
    Lines prev = read_lines(p - delta, other - delta, pitch, vertical, uv);
    adjust(&prev, &current, f, 1, simple);
    write_lines(p - delta, other - delta, pitch, vertical, uv, prev);
  }
  if (inside) {
    for (int i = 0; i < (uv ? 1 : 3); ++i) {
      Lines next = read_lines(p + delta, other + delta, pitch, vertical, uv);
      adjust(&current, &next, f, 0, simple);
      write_lines(p, other, pitch, vertical, uv, current);
      p += delta;
      other += delta;
      current = next;
    }
  }
  write_lines(p, other, pitch, vertical, uv, current);
}

/* For a constant DC prediction without residuals, only the previous
 * horizontal filter can have changed its last two columns. It reaches
 * at most three rows into the block, so checking four rows suffices. */
static inline uint64_t border4(const uint8_t *p, int stride) {
  uint16_t a, b, c, d;
  memcpy(&a, p - 2, 2);
  memcpy(&b, p + stride - 2, 2);
  memcpy(&c, p + 2 * stride - 2, 2);
  memcpy(&d, p + 3 * stride - 2, 2);
  return a | (uint64_t)b << 16 | (uint64_t)c << 32 | (uint64_t)d << 48;
}

static inline int same_left(const uint8_t *p, int step) {
  return border4(p, step) == UINT64_C(0x0101010101010101) * p[0];
}

static inline int flat_above(const uint8_t *y, const uint8_t *u, const uint8_t *v,
                             int step) {
  uint8x16_t a = vdupq_n_u8(y[0]);
  uint8x16_t b = vcombine_u8(vdup_n_u8(u[0]), vdup_n_u8(v[0]));
  uint8x16_t p = veorq_u8(a, vld1q_u8(y - step));
  p = vorrq_u8(p, veorq_u8(a, vld1q_u8(y - 2 * step)));
  p = vorrq_u8(p, veorq_u8(b, vcombine_u8(vld1_u8(u - step), vld1_u8(v - step))));
  p = vorrq_u8(
      p, veorq_u8(b, vcombine_u8(vld1_u8(u - step / 2), vld1_u8(v - step / 2))));
  return !vmaxvq_u8(p);
}

static inline int flat_prediction(const Choice *m) {
  return m->skip && m->y == DC && m->uv == DC;
}

static void filter_row(const Format *fmt, Planes pic, int pitch, int cols,
                       int first_y, const Choice *mode) {
  for (int x = 0; x < cols; ++x) {
    int split = mode[x].y == SPLIT;
    Filter f = fmt->segment[mode[x].segment].filter[split];
    if (!f.edge) continue;
    int inside = split || !mode[x].skip;
    uint8_t *y = pic.y + x * 16;
    uint8_t *u = pic.u + x * 8, *v = pic.v + x * 8;
    int vertical = x != 0;
    /* Four equal samples across the edge give a zero correction in
     * either filter, regardless of the limits and the outer samples. */
    if (flat_prediction(mode + x) &&
        (!x || (flat_prediction(mode + x - 1) && same_left(y, pitch) &&
                same_left(u, pitch / 2) && same_left(v, pitch / 2)))) {
      if (first_y || flat_above(y, u, v, pitch)) continue;
      vertical = 0;
    }
    sweep(y, y, pitch, 1, 0, f, fmt->simple, vertical, inside);
    sweep(y, y, pitch, 0, 0, f, fmt->simple, !first_y, inside);
    if (!fmt->simple) {
      sweep(u, v, pitch / 2, 1, 1, f, 0, vertical, inside);
      sweep(u, v, pitch / 2, 0, 1, f, 0, !first_y, inside);
    }
  }
}
#endif
