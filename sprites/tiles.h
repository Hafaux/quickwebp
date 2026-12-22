/* SPDX-License-Identifier: Apache-2.0
 * Orthogonal, unfiltered copies on CPUs with Arm's Scalable Matrix Extension.
 * No global state. The compiler enters streaming mode only inside these calls.
 */
#ifndef QS_TILES_H
#define QS_TILES_H

#include "raster.h"
#ifdef QS_MATRIX_TILES
#include <arm_sme.h>
#include <stddef.h>
#include <stdint.h>

/* In this orientation consecutive input rows become consecutive output
 * columns. Loading horizontally and storing vertically transposes one tile.
 * Either row stride can be negative, so both quarter turns use one loop. */
static inline __attribute__((always_inline)) void qs_tile_edges(
    const uint8_t* src, ptrdiff_t pitch, uint8_t* dst, ptrdiff_t stride, int w,
    int h) __arm_streaming __arm_inout("za") {
  int vl = (int)svcntsw();
  for (int x = 0; x < w; x += vl) {
    int a = w - x < vl ? w - x : vl;
    svbool_t columns = svwhilelt_b32((uint32_t)0, (uint32_t)a);
    for (int y = 0; y < h; y += vl) {
      int b = h - y < vl ? h - y : vl;
      svbool_t rows = svwhilelt_b32((uint32_t)0, (uint32_t)b);
      const uint8_t* p = src + x * pitch + 4 * y;
      uint8_t* q = dst + 4 * x + y * stride;
      for (int i = 0; i < a; ++i) svld1_hor_za32(0, i, rows, p + i * pitch);
      for (int i = 0; i < b; ++i) svst1_ver_za32(0, i, columns, q + i * stride);
    }
  }
}

/* The caller provides a rectangle at least 16 by 16, with disjoint input
 * and output. Fill the next tile while draining the previous one. */
__arm_locally_streaming __arm_new("za") static
    __attribute__((noinline)) void qs_turn_tiles(const uint8_t* restrict src,
                                                 ptrdiff_t pitch,
                                                 uint8_t* restrict dst,
                                                 ptrdiff_t stride, int w,
                                                 int h) {
  if (svcntsw() != 16) {
    qs_tile_edges(src, pitch, dst, stride, w, h);
    return;
  }
  const svbool_t all = svptrue_b32();
  const int width = w & ~15, height = h & ~15;
  for (int y = 0; y < height; y += 16) {
    const uint8_t* p = src + y * 4;
    uint8_t* q = dst + y * stride;
#pragma clang loop unroll_count(4)
    for (int i = 0; i < 16; ++i) svld1_hor_za32(0, i, all, p + i * pitch);

    int x = 16;
    while (x + 16 < width) {
#pragma clang loop unroll_count(4)
      for (int i = 0; i < 16; ++i) {
        svld1_hor_za32(1, i, all, p + (i + 16) * pitch);
        svst1_ver_za32(0, i, all, q + i * stride);
      }
#pragma clang loop unroll_count(4)
      for (int i = 0; i < 16; ++i) {
        svld1_hor_za32(0, i, all, p + (i + 32) * pitch);
        svst1_ver_za32(1, i, all, q + i * stride + 64);
      }
      x += 32;
      p += 32 * pitch;
      q += 128;
    }
    if (x < width) {
#pragma clang loop unroll_count(4)
      for (int i = 0; i < 16; ++i) {
        svld1_hor_za32(1, i, all, p + (i + 16) * pitch);
        svst1_ver_za32(0, i, all, q + i * stride);
      }
#pragma clang loop unroll_count(4)
      for (int i = 0; i < 16; ++i)
        svst1_ver_za32(1, i, all, q + i * stride + 64);
    } else {
#pragma clang loop unroll_count(4)
      for (int i = 0; i < 16; ++i) svst1_ver_za32(0, i, all, q + i * stride);
    }
  }
  if (width < w)
    qs_tile_edges(src + width * pitch, pitch, dst + 4 * width, stride,
                  w - width, h);
  if (height < h)
    qs_tile_edges(src + 4 * height, pitch, dst + height * stride, stride, width,
                  h - height);
}

static inline __attribute__((always_inline)) void qs_stream_vector(
    const uint8_t* src, uint8_t* dst, int x, int w, int vl,
    int reverse) __arm_streaming {
  const svbool_t all = svptrue_b8();
  const int at = reverse ? w - vl - x : x;
  svuint8_t v = svld1_u8(all, src + 4 * at);
  if (reverse) v = svreinterpret_u8_u32(svrev_u32(svreinterpret_u32_u8(v)));
  svst1_u8(all, dst + 4 * x, v);
}

#ifdef __ARM_FEATURE_SME2
/* Align stores even when the caller supplied a subview. All extra stores
 * reproduce the same values and stay inside the destination. */
static inline __attribute__((always_inline)) svuint8_t
qs_backwards(svuint8_t v) __arm_streaming {
  return svreinterpret_u8_u32(svrev_u32(svreinterpret_u32_u8(v)));
}

static inline __attribute__((always_inline)) svuint8x4_t
qs_reverse4(svuint8x4_t a) __arm_streaming {
  return svcreate4_u8(
      qs_backwards(svget4_u8(a, 3)), qs_backwards(svget4_u8(a, 2)),
      qs_backwards(svget4_u8(a, 1)), qs_backwards(svget4_u8(a, 0)));
}

__arm_locally_streaming static __attribute__((noinline)) int qs_reverse_frame(
    const uint8_t* restrict src, uint8_t* restrict dst, int n, int large) {
  const int vl = (int)svcntsw();
  if (n < vl) return 0;
  int x = 0;
  uintptr_t skew = (uintptr_t)dst % ((uintptr_t)vl * 4);
  if (skew && !(skew % 4)) {
    qs_stream_vector(src, dst, 0, n, vl, 1);
    x = vl - (int)(skew / 4);
  }
  /* A large frame can exceed the cache capacity. Use non-temporal
   * transfers for its interior to avoid revisiting evicted rows. */
  const svcount_t all = svptrue_c8();
  if (large) {
#pragma clang loop unroll_count(2)
    for (; x + 4 * vl <= n; x += 4 * vl) {
      svuint8x4_t a = svldnt1_u8_x4(all, src + 4 * (n - x - 4 * vl));
      svstnt1_u8_x4(all, dst + 4 * x, qs_reverse4(a));
    }
  } else {
#pragma clang loop unroll_count(2)
    for (; x + 4 * vl <= n; x += 4 * vl) {
      svuint8x4_t a = svld1_u8_x4(all, src + 4 * (n - x - 4 * vl));
      svst1_u8_x4(all, dst + 4 * x, qs_reverse4(a));
    }
  }
  for (; x + vl <= n; x += vl) qs_stream_vector(src, dst, x, n, vl, 1);
  if (x != n) qs_stream_vector(src, dst, n - vl, n, vl, 1);
  return 1;
}
#endif

static inline __attribute__((always_inline)) void qs_wide_rows(
    const uint8_t* src, ptrdiff_t pitch, uint8_t* dst, ptrdiff_t stride, int w,
    int h, int vl, int reverse) __arm_streaming {
  for (int y = 0; y < h; ++y) {
    const uint8_t* p = src + y * pitch;
    uint8_t* q = dst + y * stride;
    int x = 0;
    for (; x + 4 * vl <= w; x += 4 * vl) {
      qs_stream_vector(p, q, x, w, vl, reverse);
      qs_stream_vector(p, q, x + vl, w, vl, reverse);
      qs_stream_vector(p, q, x + 2 * vl, w, vl, reverse);
      qs_stream_vector(p, q, x + 3 * vl, w, vl, reverse);
    }
    for (; x + vl <= w; x += vl) qs_stream_vector(p, q, x, w, vl, reverse);
    /* An overlapping last store stays entirely inside the row. This is
     * only safe for a plain copy with no input/output aliasing. */
    if (x != w) qs_stream_vector(p, q, w - vl, w, vl, reverse);
  }
}

__arm_locally_streaming static __attribute__((noinline)) int qs_stream_rows(
    const uint8_t* restrict src, ptrdiff_t pitch, uint8_t* restrict dst,
    ptrdiff_t stride, int w, int h, int reverse) {
  const int vl = (int)svcntsw();
  if (w < vl) return 0;
  if (reverse)
    qs_wide_rows(src, pitch, dst, stride, w, h, vl, 1);
  else
    qs_wide_rows(src, pitch, dst, stride, w, h, vl, 0);
  return 1;
}
/* On an untouched, transparent base, source-over only needs to discard
 * the hidden RGB of fully transparent pixels. All other bytes are exact. */
static inline __attribute__((always_inline)) void qs_wide_clear(
    svbool_t live, uint8_t* dst, svuint32_t s) __arm_streaming {
  svuint32_t out =
      svsel_u32(svcmpne_n_u32(svptrue_b32(), s >> 24, 0), s, svdup_n_u32(0));
  svst1_u8(live, dst, svreinterpret_u8_u32(out));
}
static inline __attribute__((always_inline)) void qs_alpha_pixels(
    svbool_t live, const uint8_t* p, uint8_t* dst,
    int reverse) __arm_streaming {
  svuint32_t src =
      svreinterpret_u32_u8(svld1_u8(reverse ? svptrue_b8() : live, p));
  if (reverse) src = svrev_u32(src);
  qs_wide_clear(live, dst, src);
}

static inline __attribute__((always_inline)) void qs_alpha_rows(
    const uint8_t* src, ptrdiff_t pitch, uint8_t* dst, ptrdiff_t stride, int w,
    int h, int reverse) __arm_streaming {
  const int vl = (int)svcntsw();
  const svbool_t all = svptrue_b8();
  for (int y = 0; y < h; ++y) {
    const uint8_t* line = src + y * pitch;
    uint8_t* q = dst + y * stride;
    int x = 0;
    for (; x + vl <= w; x += vl) {
      const uint8_t* p = line + 4 * (reverse ? w - vl - x : x);
      qs_alpha_pixels(all, p, q + 4 * x, reverse);
    }
    if (x < w) {
      if (reverse) {
        /* Anchor at the beginning of the source row. Only the last
         * w-x lanes are still new. Never blend an overlapping pixel twice. */
        const svbool_t done =
            svwhilelt_b8((uint32_t)0, (uint32_t)4 * (vl - w + x));
        qs_alpha_pixels(svnot_b_z(all, done), line, q + 4 * (w - vl), 1);
      } else {
        const svbool_t live = svwhilelt_b8((uint32_t)0, (uint32_t)4 * (w - x));
        qs_alpha_pixels(live, line + 4 * x, q + 4 * x, 0);
      }
    }
  }
}

__arm_locally_streaming static __attribute__((noinline)) int qs_over_rows(
    const uint8_t* src, ptrdiff_t pitch, uint8_t* dst, ptrdiff_t stride, int w,
    int h, int reverse) {
  if (w < (int)svcntsw()) return 0;
  if (reverse)
    qs_alpha_rows(src, pitch, dst, stride, w, h, 1);
  else
    qs_alpha_rows(src, pitch, dst, stride, w, h, 0);
  return 1;
}

static inline __attribute__((always_inline)) void qs_alpha_turn(
    const uint8_t* src, ptrdiff_t pitch, uint8_t* dst, ptrdiff_t stride, int w,
    int h) __arm_streaming __arm_inout("za") {
  const int vl = (int)svcntsw();
  for (int y = 0; y < h; y += vl) {
    int b = h - y < vl ? h - y : vl;
    svbool_t rows = svwhilelt_b32((uint32_t)0, (uint32_t)b);
    for (int x = 0; x < w; x += vl) {
      int a = w - x < vl ? w - x : vl;
      svbool_t live = svwhilelt_b8((uint32_t)0, (uint32_t)(4 * a));
      const uint8_t* p = src + x * pitch + y * 4;
      uint8_t* q = dst + x * 4 + y * stride;
      for (int i = 0; i < a; ++i) svld1_hor_za32(0, i, rows, p + i * pitch);
      for (int i = 0; i < b; ++i) {
        svuint32_t col = svread_ver_za32_u32_m(svdup_n_u32(0), live, 0, i);
        qs_wide_clear(live, q + i * stride, col);
      }
    }
  }
}

__arm_locally_streaming __arm_new("za") static
    __attribute__((noinline)) void qs_over_turn(const uint8_t* src,
                                                ptrdiff_t pitch, uint8_t* dst,
                                                ptrdiff_t stride, int w,
                                                int h) {
  qs_alpha_turn(src, pitch, dst, stride, w, h);
}

/* Streaming nearest-neighbor enlargement. In either direction, each
 * vector of output pixels fits within a single vector of input samples.
 * Anchor the load at or before the first sample, entirely inside the
 * crop. The indices still use the same pixel centers as scalar sampling. */
static inline __attribute__((always_inline)) int qs_origin(
    const uint32_t* cols, int vl) __arm_streaming {
  uint32_t high = cols[0] > cols[vl - 1] ? cols[0] : cols[vl - 1];
  return high < (uint32_t)vl ? 0 : (int)high - vl + 1;
}

/* Scalable vectors cannot be placed in arrays. Keep each lookup table
 * in a separate register and reuse it across the output rows. */
#define QS_LOAD(I)                                          \
  const int base##I = qs_origin(cols + pos + (I) * vl, vl); \
  const svuint32_t m##I =                                   \
      svsub_n_u32_x(words, svld1_u32(words, cols + pos + (I) * vl), base##I);
#define QS_EMIT(I)                                           \
  const svuint32_t c##I =                                    \
      svreinterpret_u32_u8(svld1_u8(full, p + 4 * base##I)); \
  svst1_u8(full, q + (I) * vl * 4, svreinterpret_u8_u32(svtbl_u32(c##I, m##I)));
#define QS_ONE(F) F(0)
#define QS_FOUR(F) QS_ONE(F) F(1) F(2) F(3)
#define QS_GROUP(F) QS_FOUR(F) F(4) F(5) F(6) F(7) F(8) F(9) F(10) F(11)
#define QS_STRIP(EACH)                                \
  EACH(QS_LOAD)                                       \
  for (int y = 0; y < h; y++) {                       \
    const uint8_t* p = src + (size_t)rows[y] * pitch; \
    uint8_t* q = dst + pos * 4 + (size_t)y * stride;  \
    EACH(QS_EMIT)                                     \
  }

__arm_locally_streaming static __attribute__((noinline)) int qs_wide_resize(
    const uint8_t* restrict src, size_t pitch, uint8_t* restrict dst,
    size_t stride, const uint32_t* cols, const uint32_t* rows, int w, int h,
    int nx) {
  const int vl = (int)svcntsw();
  if (nx < vl || w < vl) return 0;
  const svbool_t full = svptrue_b8(), words = svptrue_b32();
  int x = 0;
  for (; x + 12 * vl <= w; x += 12 * vl) {
    const int pos = x;
    QS_STRIP(QS_GROUP)
  }
  for (; x + 4 * vl <= w; x += 4 * vl) {
    const int pos = x;
    QS_STRIP(QS_FOUR)
  }
  /* Repeating part of the last store only writes the same output value. */
  for (; x < w; x += vl) {
    const int pos = x <= w - vl ? x : w - vl;
    QS_STRIP(QS_ONE)
  }
  return 1;
}
#undef QS_STRIP
#undef QS_GROUP
#undef QS_FOUR
#undef QS_ONE
#undef QS_EMIT
#undef QS_LOAD
#endif
#endif
