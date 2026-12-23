/* SPDX-License-Identifier: Apache-2.0 */
/* Inverse image transforms, in reverse order of appearance. */
#ifndef QUICKWEBP_READ_PIXELS_H
#define QUICKWEBP_READ_PIXELS_H

enum { PREDICT, CROSS_COLOR, ADD_GREEN, INDEX };

typedef struct {
  uint32_t *values;
  int type, width, scale, pitch, uniform, separable, rectangles;
} Transform;

static inline uint32_t add_pixel(uint32_t a, uint32_t b) {
  /* Byte addition with carries confined to the low seven bits. */
  const uint32_t stop = 0x80808080u;
  return ((a & ~stop) + (b & ~stop)) ^ ((a ^ b) & stop);
}

static inline uint8x8_t channels(uint32_t p) { return vreinterpret_u8_u32(vdup_n_u32(p)); }

static inline uint32_t pixel32(uint8x8_t c) {
  return vget_lane_u32(vreinterpret_u32_u8(c), 0);
}

/* For grayscale residuals with zero alpha the components all make
 * the same selection, or are constant. No horizontal reduction needed. */
enum { GRAY_SELECT = 14 };

static inline uint8x8_t predict(unsigned mode, uint8x8_t l, const uint32_t *above) {
  uint8x8_t t = channels(*above);
  uint8x8_t corner = channels(above[-1]);
  /* The next column can still be in progress during tiled Select. */
  uint8x8_t tr = channels(above[mode == 11 ? 0 : 1]);
  switch (mode) {
    case 0:
      return channels(0xff000000);
    case 1:
      return l;
    case 2:
      return t;
    case 3:
      return tr;
    case 4:
      return corner;
    case 5:
      return vhadd_u8(vhadd_u8(l, tr), t);
    case 6:
      return vhadd_u8(l, corner);
    case 7:
      return vhadd_u8(l, t);
    case 8:
      return vhadd_u8(corner, t);
    case 9:
      return vhadd_u8(t, tr);
    case 10:
      return vhadd_u8(vhadd_u8(l, corner), vhadd_u8(t, tr));
    case GRAY_SELECT:
      return vbsl_u8(vcgt_u8(vabd_u8(l, corner), vabd_u8(t, corner)), l, t);
    case 11: {
      uint16x4_t vd = vpaddl_u8(vabd_u8(t, corner));
      uint16x4_t hd = vpaddl_u8(vabd_u8(l, corner));
      uint32x2_t m = vclt_u32(vpaddl_u16(vd), vpaddl_u16(hd));
      return vbsl_u8(vreinterpret_u8_u32(m), l, t);
    }
    case 12: {
      uint16x8_t delta = vsubl_u8(t, corner);
      return vqmovun_s16(vreinterpretq_s16_u16(vaddw_u8(delta, l)));
    }
    default: {
      uint8x8_t mid = vhadd_u8(l, t);
      int16x8_t delta = vreinterpretq_s16_u16(vsubl_u8(mid, corner));
      /* Division by two rounds toward zero for negative differences. */
      int16x8_t sign = vshrq_n_s16(delta, 15);
      int16x8_t half = vhsubq_s16(delta, sign);
      return vqmovun_s16(vreinterpretq_s16_u16(vaddw_u8(vreinterpretq_u16_s16(half), mid)));
    }
  }
}

static inline void prefix_row(uint32_t *p, int n, uint32_t previous) {
  /* Four independent byte sums per pixel, four pixels per iteration. */
  uint8x16_t zero = vdupq_n_u8(0);
  uint8x16_t carry = vreinterpretq_u8_u32(vdupq_n_u32(previous));
  int x = 0;
  for (; x + 4 <= n; x += 4) {
    uint8x16_t d = vreinterpretq_u8_u32(vld1q_u32(p + x));
    d = vaddq_u8(d, vextq_u8(zero, d, 12));
    d = vaddq_u8(d, vextq_u8(zero, d, 8));
    d = vaddq_u8(d, carry);
    vst1q_u32(p + x, vreinterpretq_u32_u8(d));
    carry = vreinterpretq_u8_u32(vdupq_laneq_u32(vreinterpretq_u32_u8(d), 3));
  }
  previous = vgetq_lane_u32(vreinterpretq_u32_u8(carry), 0);
  for (; x < n; ++x) p[x] = previous = add_pixel(previous, p[x]);
}

static inline int all_zero(const uint32_t *p, int width);

static inline void predict_run(uint32_t *row, int w, int x, int end, unsigned m) {
  /* Both Select and the clamped gradient reduce to the top value
   * when the left pixel matches the top-left neighbor. */
  if ((m == 11 || m == 12) && end - x >= 16 && row[x - 1] == row[x - 1 - w] &&
      all_zero(row + x, end - x)) {
    memcpy(row + x, row + x - w, (size_t)(end - x) * 4);
    return;
  }
  if (m == 1) {
    prefix_row(row + x, end - x, row[x - 1]);
    return;
  }
  if (m <= 4 || m == 8 || m == 9) {
    const uint32_t *ref = row + x - w;
    if (m == 3 || m == 9) ++ref;
    if (m == 4 || m == 8) --ref;
    for (; x + 4 <= end; x += 4, ref += 4) {
      uint8x16_t v = vreinterpretq_u8_u32(vld1q_u32(row + x));
      uint8x16_t t = m ? vreinterpretq_u8_u32(vld1q_u32(ref))
                       : vreinterpretq_u8_u32(vdupq_n_u32(0xff000000));
      if (m > 4) t = vhaddq_u8(t, vreinterpretq_u8_u32(vld1q_u32(row + x - w)));
      vst1q_u32(row + x, vreinterpretq_u32_u8(vaddq_u8(v, t)));
    }
  }
  if (x == end) return;
  uint8x8_t l = channels(row[x - 1]);
#define RUN(M)                                                   \
  case M:                                                        \
    for (; x < end; ++x) {                                       \
      l = vadd_u8(predict(M, l, row + x - w), channels(row[x])); \
      row[x] = pixel32(l);                                       \
    }                                                            \
    break
  switch (m) {
    RUN(0);
    RUN(2);
    RUN(3);
    RUN(4);
    RUN(5);
    RUN(6);
    RUN(7);
    RUN(8);
    RUN(9);
    RUN(10);
    RUN(11);
    RUN(12);
    RUN(13);
    RUN(GRAY_SELECT);
  }
#undef RUN
}

static inline uint32x4x4_t transpose(uint32x4x4_t v) {
  uint32x4x4_t z;
  uint64x2_t a = vreinterpretq_u64_u32(vzip1q_u32(v.val[0], v.val[1]));
  uint64x2_t b = vreinterpretq_u64_u32(vzip2q_u32(v.val[0], v.val[1]));
  uint64x2_t c = vreinterpretq_u64_u32(vzip1q_u32(v.val[2], v.val[3]));
  uint64x2_t d = vreinterpretq_u64_u32(vzip2q_u32(v.val[2], v.val[3]));
  z.val[0] = vreinterpretq_u32_u64(vzip1q_u64(a, c));
  z.val[1] = vreinterpretq_u32_u64(vzip2q_u64(a, c));
  z.val[2] = vreinterpretq_u32_u64(vzip1q_u64(b, d));
  z.val[3] = vreinterpretq_u32_u64(vzip2q_u64(b, d));
  return z;
}

static inline uint32x4_t distance4(uint8x16_t a, uint8x16_t b) {
  uint8x16_t d = vabdq_u8(a, b);
#if defined(__ARM_FEATURE_DOTPROD)
  return vdotq_u32(vdupq_n_u32(0), d, vdupq_n_u8(1));
#else
  return vpaddlq_u16(vpaddlq_u8(d));
#endif
}

/* Select depends only on earlier diagonals. Skewing the inputs gives
 * four independent pixels per vector. Several vectors progress together
 * so each bottom lane can pass its previous value to the next vector. */
enum { DIAGS = 3, SELECT_CHUNK = 64 };

static inline int skip_diagonal(uint32_t *p, int w, int vectors,
                                uint32x4_t *left, uint32x4_t *corner) {
  uint32x4_t diff = vdupq_n_u32(0);
  for (int i = 0; i < vectors; ++i)
    diff = vorrq_u32(diff, veorq_u32(left[i], corner[i]));
  if (vmaxvq_u32(diff)) return 0;
  for (int r = 0; r < 4 * vectors; ++r)
    if (!all_zero(p + r * (w - 1), SELECT_CHUNK)) return 0;
  /* Each diagonal starts from an already reconstructed pixel and the
   * preceding row. With a matching top-left and no deltas, Select
   * resolves to the top without computing channel distances. */
  for (int r = 0; r < 4 * vectors; ++r) {
    uint32_t *q = p + r * (w - 1);
    memcpy(q, q - w, SELECT_CHUNK * 4);
  }
  /* The skew at the new edge selects successive top-row pixels
   * in descending column order. */
  for (int i = 0; i < vectors; ++i) {
    uint32x4_t last = vrev64q_u32(vld1q_u32(p - w + SELECT_CHUNK - 4 * (i + 1)));
    left[i] = corner[i] = vextq_u32(last, last, 2);
  }
  return 1;
}

static inline __attribute__((always_inline)) void select_band(uint32_t *base, int w,
                                                              int length, int vectors,
                                                              int left_edge) {
  const int rows = 4 * vectors;
  uint32_t a[4 * DIAGS], b[4 * DIAGS];
  for (int r = 0; r < rows; ++r) {
    uint32_t *line = base + r * w;
    if (left_edge) line[0] = add_pixel(line[0], line[-w]);
    predict_run(line, w, 1, rows - r, 11);
    a[r] = line[rows - 1 - r];
    b[r] = line[rows - 1 - r - w];
  }
  uint32x4_t left[DIAGS], corner[DIAGS];
  for (int i = 0; i < vectors; ++i) {
    left[i] = vld1q_u32(a + 4 * i);
    corner[i] = vld1q_u32(b + 4 * i);
  }
  int x = rows;
  for (; x + 4 <= length; x += 4) {
    if ((x & (SELECT_CHUNK - 1)) == 0 && x + SELECT_CHUNK <= length &&
        !(base[x] | base[x + SELECT_CHUNK - 1]) &&
        skip_diagonal(base + x, w, vectors, left, corner)) {
      x += SELECT_CHUNK - 4;
      continue;
    }
    uint32x4x4_t block[DIAGS];
    for (int i = 0; i < vectors; ++i) {
      uint32x4x4_t in;
      for (int r = 0; r < 4; ++r) in.val[r] = vld1q_u32(base + x + (4 * i + r) * (w - 1));
      block[i] = transpose(in);
    }
    uint32x4_t top = vld1q_u32(base + x - w);
    for (int j = 0; j < 4; ++j) {
      top = vextq_u32(top, top, 1);
      for (int i = vectors - 1; i >= 0; --i) {
        uint32x4_t t = vextq_u32(i ? left[i - 1] : top, left[i], 3);
        uint8x16_t c = vreinterpretq_u8_u32(corner[i]);
        uint32x4_t dl = distance4(vreinterpretq_u8_u32(left[i]), c);
        uint32x4_t dt = distance4(vreinterpretq_u8_u32(t), c);
        uint32x4_t pred = vbslq_u32(vcgtq_u32(dl, dt), left[i], t);
        uint8x16_t sum =
            vaddq_u8(vreinterpretq_u8_u32(pred), vreinterpretq_u8_u32(block[i].val[j]));
        block[i].val[j] = left[i] = vreinterpretq_u32_u8(sum);
        corner[i] = t;
      }
    }
    for (int i = 0; i < vectors; ++i) {
      uint32x4x4_t out = transpose(block[i]);
      for (int r = 0; r < 4; ++r) vst1q_u32(base + x + (4 * i + r) * (w - 1), out.val[r]);
    }
  }
  for (int r = 0; r < rows; ++r) predict_run(base + r * w, w, x - r, length, 11);
}

static inline int all_zero(const uint32_t *p, int width) {
  if (p[0] || p[width / 2] || p[width - 1]) return 0;
  uint32x4_t bits = vdupq_n_u32(0);
  int x = 0;
  for (; x + 16 <= width; x += 16) {
    uint32x4_t a = vorrq_u32(vld1q_u32(p + x), vld1q_u32(p + x + 4));
    uint32x4_t b = vorrq_u32(vld1q_u32(p + x + 8), vld1q_u32(p + x + 12));
    bits = vorrq_u32(bits, vorrq_u32(a, b));
  }
  for (; x + 4 <= width; x += 4) bits = vorrq_u32(bits, vld1q_u32(p + x));
  if (vmaxvq_u32(bits)) return 0;
  for (; x < width; ++x)
    if (p[x]) return 0;
  return 1;
}

static void prediction(uint32_t *p, const Transform *t, int first, int height) {
  const int w = t->width;
  if (!first) prefix_row(p, w, 0xff000000);
  int y = !first;
  if (t->uniform == 11 && w >= 4 * DIAGS + 4) {
    while (y + 4 * DIAGS <= height) {
      uint32_t *row = p + y * w;
      /* On a zero row the left value equals the top-left at every
       * step, so Select always chooses the top pixel. */
      if (all_zero(row, w)) {
        memcpy(row, row - w, (size_t)w * 4);
        ++y;
      } else {
        select_band(row, w, w, DIAGS, 1);
        y += 4 * DIAGS;
      }
    }
  }
  for (; y < height; ++y) {
    uint32_t *row = p + y * w;
    if (t->uniform == 11 && all_zero(row, w)) {
      memcpy(row, row - w, (size_t)w * 4);
      continue;
    }
    const uint32_t *mode = t->values + ((y + first) >> t->scale) * t->pitch;
    if (t->uniform == 2 && w >= 4) {
      predict_run(row, w, 0, w, 2);
      continue;
    }
    /* When no mode in the map uses the top-right neighbor a whole
     * rectangular run can finish before the next column starts. */
    int lines = 1;
    if (t->rectangles && y + 8 <= height &&
        ((first + y) >> t->scale) == ((first + y + 7) >> t->scale))
      lines = 8;
    for (int r = 0; r < lines; ++r) row[r * w] = add_pixel(row[r * w], row[(r - 1) * w]);
    for (int x = 1; x < w;) {
      unsigned m = mode[x >> t->scale];
      int edge = ((x >> t->scale) + 1) << t->scale;
      while (edge < w && mode[edge >> t->scale] == m) edge += 1 << t->scale;
      int end = qw_min(w, edge);
      if (lines == 8 && m == 11 && end - x >= 16) {
        select_band(row + x - 1, w, end - x + 1, 2, 0);
      } else {
        if (m == 11 && t->separable) m = GRAY_SELECT;
        for (int r = 0; r < lines; ++r) predict_run(row + r * w, w, x, end, m);
      }
      x = end;
    }
    y += lines - 1;
  }
}

static inline uint32_t cross(uint32_t p, uint32_t coeff) {
  int green = (int8_t)(p >> 8);
  int red = (int8_t)((int)(p >> 16) + ((green * (int8_t)coeff) >> 5));
  int blue = (int)(p & 255) + ((green * (int8_t)(coeff >> 8)) >> 5) +
             ((red * (int8_t)(coeff >> 16)) >> 5);
  return (p & 0xff00ff00u) | ((uint32_t)(uint8_t)red << 16) | (uint8_t)blue;
}

static inline uint32_t plus_green(uint32_t p) {
  uint32_t g = (p >> 8) & 255;
  return (p & 0xff00ff00u) | (((p & 0x00ff00ffu) + g * 0x10001u) & 0x00ff00ffu);
}

static inline uint32_t red_blue(uint32_t p) {
  return (p & 0xff00ff00u) | ((p & 255) << 16) | ((p >> 16) & 255);
}

static void cross_rows(uint32_t *p, const Transform *t, int first, int h) {
  const int width = t->width;
  for (int y = 0; y < h; ++y) {
    const uint32_t *map = t->values + ((y + first) >> t->scale) * t->pitch;
    for (int x = 0; x < width; ++x) {
      uint32_t *v = p + y * width + x;
      uint32_t coeff = map[x >> t->scale];
      if (!(coeff & 0xffffffu)) {
        x |= (1 << t->scale) - 1; /* Identity transform for the entire tile. */
        continue;
      }
      if (t->scale >= 3 && x + 8 <= width) {
        uint8x8x4_t color = vld4_u8((uint8_t *)v);
        int8x8_t g = vreinterpret_s8_u8(color.val[1]);
        int16x8_t dr = vmull_s8(g, vdup_n_s8((int8_t)coeff));
        int16x8_t db = vmull_s8(g, vdup_n_s8((int8_t)(coeff >> 8)));
        color.val[2] = vadd_u8(color.val[2], vreinterpret_u8_s8(vshrn_n_s16(dr, 5)));
        int8x8_t r = vreinterpret_s8_u8(color.val[2]);
        int16x8_t rb = vmull_s8(r, vdup_n_s8((int8_t)(coeff >> 16)));
        color.val[0] = vadd_u8(color.val[0], vreinterpret_u8_s8(vshrn_n_s16(db, 5)));
        color.val[0] = vadd_u8(color.val[0], vreinterpret_u8_s8(vshrn_n_s16(rb, 5)));
        vst4_u8((uint8_t *)v, color);
        x += 7;
      } else {
        *v = cross(*v, coeff);
      }
    }
  }
}

typedef struct {
  Transform *transforms;
  int count, alpha, emitted;
  uint8_t *dst;
  size_t stride;
} View;

/* Single-format builds can discard the other output paths, including
 * in separately compiled parallel callbacks. */
static inline int alpha_only(const View *view) {
#if defined(QUICKWEBP_NO_LOSSY)
  (void)view;
  return 0;
#elif defined(QUICKWEBP_NO_LOSSLESS)
  (void)view;
  return 1;
#else
  return view->alpha;
#endif
}

static void output_rows(const uint32_t *p, int w, int first, int h, const View *view,
                        int green, int top) {
  uint8_t *dst = view->dst + first * view->stride;
  size_t stride = view->stride;
  int alpha = alpha_only(view);
#ifdef QUICKWEBP_X86_DISPATCH
  static QwReadPixels *const kernels[] = {qw_read_pixels_base, qw_read_pixels_sse41,
                                          qw_read_pixels_avx2};
  kernels[qw_x86_level()](p, w, h, dst, stride, alpha, green, top);
#else
  for (int y = 0; y < h; ++y) {
    uint8_t *row = dst + y * stride;
    const uint32_t *in = p + y * w;
    if (alpha) {
      for (int x = 0; x < w; ++x) row[x] = (uint8_t)(in[x] >> 8);
    } else {
      int x = 0;
      for (; x + 4 <= w; x += 4) {
        const uint8x16_t swap = {2, 1, 0, 3, 6, 5, 4, 7, 10, 9, 8, 11, 14, 13, 12, 15};
        const uint8x16_t spread = {1, 16, 1, 16, 5, 16, 5, 16, 9, 16, 9, 16, 13, 16, 13, 16};
        uint8x16_t bgra = vreinterpretq_u8_u32(vld1q_u32(in + x));
        uint8x16_t rgba = vqtbl1q_u8(bgra, swap);
        if (green) rgba = vaddq_u8(rgba, vqtbl1q_u8(bgra, spread));
        if (top && y) rgba = vaddq_u8(rgba, vld1q_u8(row + x * 4 - stride));
        vst1q_u8(row + x * 4, rgba);
      }
      for (; x < w; ++x) {
        uint32_t v = red_blue(green ? plus_green(in[x]) : in[x]);
        if (top && y) {
          uint32_t prev;
          memcpy(&prev, row + x * 4 - stride, 4);
          v = add_pixel(v, prev);
        }
        memcpy(row + 4 * x, &v, 4);
      }
    }
  }
#endif
}

/* A final indexing transform writes directly to the user stride. When
 * pixels are bundled, a byte selects a short sequence of ready colors. */
static void indexed_output(const View *view, const uint32_t *p, int h, qw_workspace *m) {
  const Transform *t = view->transforms;
  const int w = t->width, pitch = grid(w, t->scale);
  const int pack = 1 << t->scale, bits = 8 >> t->scale;
  const unsigned mask = (1u << bits) - 1;
  uint32_t *palette = t->values;
  if (!alpha_only(view))
    for (int k = 0; k < t->pitch; ++k) palette[k] = red_blue(palette[k]);
  uint32_t *table = pack > 1 && w * h >= 4096 && !alpha_only(view) && !(m && m->skip_optional)
                        ? accelerator(m, (size_t)pack * 1024)
                        : NULL;
  if (table) {
    for (int k = 0; k < 256; ++k)
      for (int j = 0; j < pack; ++j) table[k * pack + j] = palette[(k >> (j * bits)) & mask];
  }
  for (int y = 0; y < h; ++y) {
    uint8_t *row = view->dst + y * view->stride;
    const uint32_t *src = p + y * pitch;
    int x = 0;
    if (table) {
      for (; x + pack <= w; x += pack) {
        const uint32_t *q = table + (unsigned)(uint8_t)(*src++ >> 8) * pack;
        if (pack == 8)
          memcpy(row + 4 * x, q, 32);
        else if (pack == 4)
          memcpy(row + 4 * x, q, 16);
        else
          memcpy(row + 4 * x, q, 8);
      }
    } else if (pack == 1 && !alpha_only(view)) {
      for (; x < w; ++x) {
        uint32_t v = palette[(uint8_t)(src[x] >> 8)];
        memcpy(row + 4 * x, &v, 4);
      }
    }
    while (x < w) {
      unsigned indices = *src++ >> 8;
      for (int j = 0; j < pack && x < w; ++j, ++x, indices >>= bits) {
        uint32_t v = palette[indices & mask];
        if (alpha_only(view))
          row[x] = (uint8_t)(v >> 8);
        else
          memcpy(row + 4 * x, &v, 4);
      }
    }
  }
  qw_drop(m, table);
}

static void restore(const View *view, uint32_t *p, int w, int h, qw_workspace *m) {
  const Transform *transforms = view->transforms;
  int count = view->count;
  int green = count && transforms[0].type == ADD_GREEN;
  /* Top prediction and subtraction of green are both linear over
   * byte addition. Apply the deltas after converting to RGBA and use
   * the preceding output row directly. */
  if (count == green + 1 && transforms[green].type == PREDICT &&
      transforms[green].uniform == 2 && !alpha_only(view)) {
    prefix_row(p, w, 0xff000000);
    output_rows(p, w, 0, h, view, green, 1);
    return;
  }
  while (count > green) {
    const Transform *t = transforms + --count;
    int width = t->width;
    switch (t->type) {
      case PREDICT:
        prediction(p, t, 0, h);
        break;
      case CROSS_COLOR:
        cross_rows(p, t, 0, h);
        break;
      case ADD_GREEN:
        for (int i = 0; i < width * h; ++i) p[i] = plus_green(p[i]);
        break;
      case INDEX: {
        if (!count) {
          indexed_output(view, p, h, m);
          return;
        }
        /* Expansion proceeds from the end of the image to preserve all
         * remaining packed values while reusing the residual buffer. */
        const int pitch = grid(width, t->scale), bits = 8 >> t->scale;
        unsigned bundle = (1u << t->scale) - 1;
        for (int y = h - 1; y >= 0; --y) {
          for (int x = width - 1; x >= 0; --x) {
            unsigned indices = p[y * pitch + (x >> t->scale)] >> 8;
            unsigned index = (indices >> (bits * (x & bundle))) & ((1u << bits) - 1);
            p[y * width + x] = t->values[index];
          }
        }
        break;
      }
    }
  }
  output_rows(p, w, 0, h, view, green, 0);
}
#endif
