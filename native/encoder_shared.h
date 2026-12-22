/* Copyright 2026 Anlatan Inc.
 * Parts derived from libwebp, Copyright (c) 2010, Google Inc. (see NOTICE).
 * Modified for QuickWebP on Apple Silicon.
 * SPDX-License-Identifier: Apache-2.0 AND BSD-3-Clause */

/* Private implementation shared by the WLL-compatible and compact encoders.
 * Compile the two profiles separately so the small tables and hot loops of
 * the fast profile do not carry the larger color cache or predictor search. */
#ifndef QUICKWEBP_ENCODER_SHARED_H
#define QUICKWEBP_ENCODER_SHARED_H

#include <arm_neon.h>
#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#endif
#include "encode_jobs.h"
#include "fast.h"

#include <stdlib.h>
#include <string.h>

#include "backward_refs.h"
#include "huffman.h"
#include "internal.h"
#include "timing.h"
#include "transforms.h"

/* The Fast predictor is invariant under red/blue exchange. Leave its
 * bytes in RGBA order and select the right lanes when counting and
 * writing symbols. Compact needs ARGB words for the WebP color cache. */
enum { RED_BYTE = COMPACT ? 2 : 0, BLUE_BYTE = COMPACT ? 0 : 2 };
enum { PREDICTOR_TRANSFORM = 0, SUBTRACT_GREEN_TRANSFORM = 2 };
#define MIN_TRANSFORM_BITS 2
/* Largest predictor tiles: the mode image is constant anyway. */
#define PRED_BITS 9
/* Tile size of the prefix code groups. */
#define GROUP_BITS (COMPACT ? 3 : 5)
#define GROUP_TILE (1 << GROUP_BITS)
/* Copy lengths. */
#define MIN_COPY 4
#define MAX_COPY 4095

/* Offsets of the five alphabets within a group's symbol arrays. */
enum {
  OFF_GREEN = 0,
  CACHE_BITS = 11,
  CACHE_SIZE = COMPACT ? (1 << CACHE_BITS) : 0,
  OFF_CACHE = OFF_GREEN + WLL_NUM_LITERAL_CODES + WLL_NUM_LENGTH_CODES,
  OFF_RED = OFF_CACHE + CACHE_SIZE,
  OFF_BLUE = OFF_RED + WLL_NUM_LITERAL_CODES,
  OFF_ALPHA = OFF_BLUE + WLL_NUM_LITERAL_CODES,
  OFF_DIST = OFF_ALPHA + WLL_NUM_LITERAL_CODES,
  GROUP_SYMBOLS = OFF_DIST + WLL_NUM_DISTANCE_CODES
};
static const int kAlphabetStart[6] = {OFF_GREEN, OFF_RED,  OFF_BLUE,
                                      OFF_ALPHA, OFF_DIST, GROUP_SYMBOLS};

typedef struct {
  uint32_t counts[GROUP_SYMBOLS];
  uint32_t packed[GROUP_SYMBOLS]; /* code | code length << 16 */

#if COMPACT
  uint32_t saved[4 * 256];
  int cached;
#else
  /* Literal counts, added to `counts` after counting: green in four
   * interleaved copies, so that runs of equal literals do not make a chain
   * of increments of the same counter, and pairs of red and blue (red * 256
   * + blue, 65536 entries), which saves one increment per literal. */
  uint32_t green[4 * 256];
  uint32_t lanes[1536];
  uint32_t* red_blue;
  /* Whether red_blue then holds the joint red and blue codes (rb_codes). */
  int rb_coded;
#endif
} group;

#if !COMPACT
/* Joint codes of red and blue: code | code length << RB_BITS, or RB_ESCAPE
 * if longer than RB_BITS. */
#define RB_BITS 27
#define RB_ESCAPE 0xffffffffu

WLL_TARGET_CLONES static void rb_codes(const uint32_t* pk, uint32_t* t) {
  for (int r = 0; r < 256; ++r) {
    const uint32_t rl = pk[OFF_RED + r] >> 16;
    const uint32_t rc = pk[OFF_RED + r] & 0xffff;
    uint32_t* row = t + (r << 8);
    for (int b = 0; b < 256; ++b) {
      const uint32_t l = rl + (pk[OFF_BLUE + b] >> 16);
      const uint32_t c = rc | (pk[OFF_BLUE + b] & 0xffff) << rl;
      row[b] = l > RB_BITS ? RB_ESCAPE : c | l << RB_BITS;
    }
  }
}

static inline void count_literal(uint32_t* green, uint32_t* red_blue, uint32_t v) {
  green[(v >> 8) & 0xff]++;
  red_blue[((v >> 16) & 255) | ((v & 255) << 8)]++;
}

#endif
typedef struct {
  uint32_t pos;
#if COMPACT
  uint32_t len : 12;
  uint32_t dist : 20; /* distance plane code minus one when distant is set */
#else
  uint16_t len;
  uint8_t dist;
#endif
} copy;

/* Writes the five prefix codes of `g` and fills its packed codes. */
static void group_store(wll_bw* bw, group* g, int use_cache) {
  uint8_t len[WLL_MAX_ALPHABET];
  uint16_t code[WLL_MAX_ALPHABET];
  for (int a = 0; a < 5; ++a) {
    const int start = kAlphabetStart[a];
    wll_prefix_code pc = {kAlphabetStart[a + 1] - start, len, code};
    if (a == 0 && !use_cache) pc.n -= CACHE_SIZE;
    wll_prefix_code_store(bw, g->counts + start, &pc);
    for (int s = 0; s < pc.n; ++s) {
      g->packed[start + s] = code[s] | (uint32_t)len[s] << 16;
    }
  }
}

/* ------------------------------------------------------------------------ */
/* The four codes of a literal (at most 60 bits); `with_alpha` is 0 for
 * groups whose alpha code is empty. */
static inline uint64_t literal_bits(const uint32_t* pk, uint32_t v, int with_alpha, int* n) {
  const uint32_t g = pk[OFF_GREEN + ((v >> 8) & 0xff)];
  const uint32_t r = pk[OFF_RED + ((v >> (RED_BYTE * 8)) & 0xff)];
  const uint32_t b = pk[OFF_BLUE + ((v >> (BLUE_BYTE * 8)) & 0xff)];
  const int gl = (int)(g >> 16), gr = gl + (int)(r >> 16);
  const int grb = gr + (int)(b >> 16);
  uint64_t bits = (g & 0xffff) | (uint64_t)(r & 0xffff) << gl | (uint64_t)(b & 0xffff) << gr;
  if (with_alpha) {
    const uint32_t a = pk[OFF_ALPHA + (v >> 24)];
    bits |= (uint64_t)(a & 0xffff) << grb;
    *n = grb + (int)(a >> 16);
  } else {
    *n = grb;
  }
  return bits;
}

/* Writes two literals with as few writes as possible. */
static inline void emit_pair(fast_bw* w, uint64_t b1, int n1, uint64_t b2, int n2) {
  if (n1 + n2 <= 56) {
    fbw_put(w, b1 | b2 << n1, n1 + n2);
  } else {
    fbw_put_long(w, b1, n1);
    fbw_put_long(w, b2, n2);
  }
}

/* Writes n literals. Two literals usually fit one write, which halves the
 * chain of dependent bit writer updates. The writer state is copied to a
 * local so that it stays in registers: the byte stores could alias *out. */
static inline void emit_literals(fast_bw* out, const uint32_t* pk, const uint32_t* v, size_t n,
                                 int with_alpha) {
  fast_bw w = *out;
  size_t k = 0;
  for (; k + 2 <= n; k += 2) {
    int n1, n2;
    const uint64_t b1 = literal_bits(pk, v[k], with_alpha, &n1);
    const uint64_t b2 = literal_bits(pk, v[k + 1], with_alpha, &n2);
    emit_pair(&w, b1, n1, b2, n2);
  }
  if (k < n) {
    int n1;
    const uint64_t b1 = literal_bits(pk, v[k], with_alpha, &n1);
    fbw_put_long(&w, b1, n1);
  }
  *out = w;
}

static inline void emit_green(fast_bw* out, const uint32_t* pk, const uint32_t* v, size_t n) {
  fast_bw w = *out;
  size_t i = 0;
  for (; i + 4 <= n; i += 4) {
    const uint32_t a = pk[(v[i] >> 8) & 255], b = pk[(v[i + 1] >> 8) & 255];
    const uint32_t c = pk[(v[i + 2] >> 8) & 255], d = pk[(v[i + 3] >> 8) & 255];
    const uint32_t ab = (a & 65535) | ((b & 65535) << (a >> 16));
    const uint32_t cd = (c & 65535) | ((d & 65535) << (c >> 16));
    const int bits = (a >> 16) + (b >> 16);
    fbw_put_long(&w, ab | ((uint64_t)cd << bits), bits + (c >> 16) + (d >> 16));
  }
  for (; i < n; ++i) {
    const uint32_t a = pk[(v[i] >> 8) & 255];
    fbw_put(&w, a & 65535, a >> 16);
  }
  *out = w;
}

#if !COMPACT
/* literal_bits without alpha, with the joint red and blue codes `rb`. */
static inline uint64_t literal_bits_rb(const uint32_t* pk, const uint32_t* rb, uint32_t v, int* n) {
  const uint32_t g = pk[OFF_GREEN + ((v >> 8) & 0xff)];
  const uint32_t e = rb[((v >> 16) & 255) | ((v & 255) << 8)];
  if (e == RB_ESCAPE) return literal_bits(pk, v, 0, n);
  const int gl = (int)(g >> 16);
  *n = gl + (int)(e >> RB_BITS);
  return (g & 0xffff) | (uint64_t)(e & ((1u << RB_BITS) - 1)) << gl;
}

/* emit_literals without alpha, with the joint red and blue codes `rb`. */
static inline void emit_literals_rb(fast_bw* out, const uint32_t* pk, const uint32_t* rb,
                                    const uint32_t* v, size_t n) {
  fast_bw w = *out;
  size_t k = 0;
  for (; k + 2 <= n; k += 2) {
    int n1, n2;
    const uint64_t b1 = literal_bits_rb(pk, rb, v[k], &n1);
    const uint64_t b2 = literal_bits_rb(pk, rb, v[k + 1], &n2);
    emit_pair(&w, b1, n1, b2, n2);
  }
  if (k < n) {
    int n1;
    const uint64_t b1 = literal_bits_rb(pk, rb, v[k], &n1);
    fbw_put_long(&w, b1, n1);
  }
  *out = w;
}

#endif
/* ------------------------------------------------------------------------ */
/* Residuals */

static inline uint32_t sub_pixels(uint32_t a, uint32_t b) {
  uint32_t ag = 0x00ff00ffu + (a & 0xff00ff00u) - (b & 0xff00ff00u);
  uint32_t rb = 0xff00ff00u + (a & 0x00ff00ffu) - (b & 0x00ff00ffu);
  return (ag & 0xff00ff00u) | (rb & 0x00ff00ffu);
}

static inline int ch(uint32_t v, int shift) { return (int)((v >> shift) & 0xff); }

static inline uint32_t select_pred(uint32_t t, uint32_t l, uint32_t tl) {
  int pa_minus_pb = 0;
  for (int s = 0; s < 32; s += 8) {
    pa_minus_pb += abs(ch(l, s) - ch(tl, s)) - abs(ch(t, s) - ch(tl, s));
  }
  return pa_minus_pb <= 0 ? t : l;
}

/* Select residuals of row x in [x0, width), x0 >= 1, below another row. */
static void select_row_c(const uint32_t* cur, const uint32_t* up, int x0, int width,
                         uint32_t* out) {
  for (int x = x0; x < width; ++x) {
    out[x] = sub_pixels(cur[x], select_pred(up[x], cur[x - 1], up[x - 1]));
  }
}

/* Subtracts green from red and blue in the profile's channel order. ANDs the alpha values into the
 * top byte of *all, which stays 0xff while all pixels are opaque. */
static void convert_row_c(const uint8_t* src, int width, uint32_t* dst, uint32_t* all) {
  uint32_t a = *all;
  for (int x = 0; x < width; ++x) {
    const uint8_t* p = src + 4 * x;
    const uint32_t g = p[1];
    dst[x] = (uint32_t)p[3] << 24 | ((p[BLUE_BYTE] - g) & 0xff) << 16 | g << 8 |
             ((p[RED_BYTE] - g) & 0xff);
    a &= (uint32_t)p[3] << 24 | 0x00ffffffu;
  }
  *all = a;
}

// ARM64 fast path. Four independent pixels per vector. Sum absolute
// differences within each RGBA pixel using a dot product against ones.
static inline uint32x4_t sad4(uint8x16_t a, uint8x16_t b) {
  return vdotq_u32(vdupq_n_u32(0), vabdq_u8(a, b), vdupq_n_u8(1));
}

static void convert_neon(const uint8_t* src, int width, uint32_t* dst, uint32_t* all) {
  uint8x16_t alpha = vdupq_n_u8(255);
  int x = 0;
  for (; x + 16 <= width; x += 16) {
    const uint8x16x4_t p = vld4q_u8(src + x * 4);
    uint8x16x4_t v = {{vsubq_u8(p.val[RED_BYTE], p.val[1]), p.val[1],
                       vsubq_u8(p.val[BLUE_BYTE], p.val[1]), p.val[3]}};
    alpha = vandq_u8(alpha, p.val[3]);
    vst4q_u8((uint8_t*)(dst + x), v);
  }
  if (vminvq_u8(alpha) != 255) *all = 0;
  convert_row_c(src + x * 4, width - x, dst + x, all);
}

static void select_neon(const uint32_t* cur, const uint32_t* up, int width, uint32_t* out) {
  int x = 1;
  for (; x + 4 <= width; x += 4) {
    const uint8x16_t t = vld1q_u8((const uint8_t*)(up + x));
    const uint8x16_t l = vld1q_u8((const uint8_t*)(cur + x - 1));
    const uint8x16_t tl = vld1q_u8((const uint8_t*)(up + x - 1));
    const uint8x16_t p = vbslq_u8(vreinterpretq_u8_u32(vcleq_u32(sad4(l, tl), sad4(t, tl))), t, l);
    vst1q_u8((uint8_t*)(out + x), vsubq_u8(vld1q_u8((const uint8_t*)(cur + x)), p));
  }
  select_row_c(cur, up, x, width, out);
}

static void residual_row(const uint32_t* cur, const uint32_t* up, int width, uint32_t* out) {
  if (up == NULL) {
    wll_select_residual_row(cur, NULL, width, out);
    return;
  }
  out[0] = sub_pixels(cur[0], up[0]);
  select_neon(cur, up, width, out);
}

/* ------------------------------------------------------------------------ */

/* Bit k of the masks (word k / 64, bit k % 64) tells whether pixel k equals
 * the previous pixel (eql) or the pixel above (equ), in reading order. These
 * set the bits of pixels [k0, k1). */
static void equal_masks_c(const uint32_t* res, size_t k0, size_t k1, size_t width, uint64_t* eql,
                          uint64_t* equ) {
  for (size_t k = k0; k < k1; ++k) {
    const uint64_t bit = (uint64_t)1 << (k & 63);
    if (k >= 1 && res[k] == res[k - 1]) eql[k >> 6] |= bit;
    if (k >= width && res[k] == res[k - width]) equ[k >> 6] |= bit;
  }
}

// Turn 16 comparisons into a bit mask, preserving raster order.
static inline uint32_t equality16(const uint32_t* a, const uint32_t* b) {
#if defined(__x86_64__) || defined(_M_X64)
  /* Each packed 32-bit comparison has an all-one or all-zero result.
   * Extract its sign bit directly, in pixel order. */
  unsigned mask = 0;
#if defined(__AVX2__)
  for (int i = 0; i < 16; i += 8) {
    const __m256i x = _mm256_loadu_si256((const __m256i*)(a + i));
    const __m256i y = _mm256_loadu_si256((const __m256i*)(b + i));
    const __m256i equal = _mm256_cmpeq_epi32(x, y);
    mask |= (unsigned)_mm256_movemask_ps(_mm256_castsi256_ps(equal)) << i;
  }
#else
  for (int i = 0; i < 16; i += 4) {
    const __m128i x = _mm_loadu_si128((const __m128i*)(a + i));
    const __m128i y = _mm_loadu_si128((const __m128i*)(b + i));
    const __m128i equal = _mm_cmpeq_epi32(x, y);
    mask |= (unsigned)_mm_movemask_ps(_mm_castsi128_ps(equal)) << i;
  }
#endif
  return mask;
#else
  const uint32x4_t weights = {1, 2, 4, 8};
  uint32x4_t bits = vdupq_n_u32(0);
  for (int i = 0; i < 16; i += 4) {
    const uint32x4_t equal = vceqq_u32(vld1q_u32(a + i), vld1q_u32(b + i));
    bits = vorrq_u32(bits, vandq_u32(equal, vshlq_u32(weights, vdupq_n_s32(i))));
  }
  return vaddvq_u32(bits);
#endif
}

static void masks_neon(const uint32_t* res, size_t k, size_t end, size_t width, uint64_t* eql,
                       uint64_t* equ) {
  if (k == 0) {
    equal_masks_c(res, k, end, width, eql, equ);
    return;
  }
  size_t aligned = (k + 15) & ~(size_t)15;
  if (aligned > end) aligned = end;
  equal_masks_c(res, k, aligned, width, eql, equ);
  for (k = aligned; (k & 63) && k + 16 <= end; k += 16) {
    eql[k >> 6] |= (uint64_t)equality16(res + k, res + k - 1) << (k & 63);
    equ[k >> 6] |= (uint64_t)equality16(res + k, res + k - width) << (k & 63);
  }
  for (; k + 64 <= end; k += 64) {
    uint64_t l = 0, u = 0;
#pragma clang loop unroll(full)
    for (unsigned j = 0; j < 64; j += 16) {
      const uint32_t* p = res + k + j;
      l |= (uint64_t)equality16(p, p - 1) << j;
      u |= (uint64_t)equality16(p, p - width) << j;
    }
    eql[k >> 6] = l;
    equ[k >> 6] = u;
  }
  for (; k + 16 <= end; k += 16) {
    eql[k >> 6] |= (uint64_t)equality16(res + k, res + k - 1) << (k & 63);
    equ[k >> 6] |= (uint64_t)equality16(res + k, res + k - width) << (k & 63);
  }
  equal_masks_c(res, k, end, width, eql, equ);
}

/* Turns the equality masks into copy candidates: bit k is set when four
 * pixels from k on all equal their left (or all their upper) neighbours,
 * i.e. when a copy of at least MIN_COPY pixels can start at k. */
static void copy_candidates(const uint64_t* eql, const uint64_t* equ, size_t words,
                            uint64_t* cand) {
  for (size_t w = 0; w < words; ++w) {
    const uint64_t l = eql[w], ln = eql[w + 1];
    const uint64_t u = equ[w], un = equ[w + 1];
    const uint64_t l4 = l & (l >> 1 | ln << 63) & (l >> 2 | ln << 62) & (l >> 3 | ln << 61);
    const uint64_t u4 = u & (u >> 1 | un << 63) & (u >> 2 | un << 62) & (u >> 3 | un << 61);
    cand[w] = l4 | u4;
  }
}

/* The number of consecutive set bits of `mask` from bit k on, at most
 * max_len (bits past the end of the image are clear). */
static inline int ones_from(const uint64_t* mask, size_t k, int max_len) {
  size_t w = k >> 6;
  const uint64_t inv = ~mask[w] >> (k & 63);
  int len;
  if (inv != 0) {
    len = __builtin_ctzll(inv);
  } else {
    len = 64 - (int)(k & 63);
    while (len < max_len) {
      const uint64_t m = ~mask[++w];
      if (m != 0) {
        len += __builtin_ctzll(m);
        break;
      }
      len += 64;
    }
  }
  return len < max_len ? len : max_len;
}

/* The first copy candidate in [k, end), or end. */
static inline size_t next_candidate(const uint64_t* cand, size_t k, size_t end) {
  size_t w = k >> 6;
  uint64_t bits = cand[w] & (~(uint64_t)0 << (k & 63));
  while (bits == 0) {
    if ((++w << 6) >= end) return end;
    bits = cand[w];
  }
  const size_t c = (w << 6) + (size_t)__builtin_ctzll(bits);
  return c < end ? c : end;
}

/* Pixels are processed in runs within one prefix code group: from pixel i
 * at column x, up to the next tile of the other group or the end of the row,
 * or with a single group, up to the end of the image. */
static inline size_t run_end(const uint8_t* tg_row, int tiles_x, int x, int width, size_t i,
                             size_t n, int num_groups) {
  if (num_groups == 1) return n;
  const int gi = tg_row[x >> GROUP_BITS];
  int t = (x >> GROUP_BITS) + 1;
  while (t < tiles_x && tg_row[t] == gi) ++t;
  const int x_end = t << GROUP_BITS < width ? t << GROUP_BITS : width;
  return i + (size_t)(x_end - x);
}

/* Moves column x (in a row of tile groups tg_row) on by `adv` pixels. */
static inline void advance(const uint8_t* tile_group, int tiles_x, int width, size_t adv, int* x,
                           int* y, const uint8_t** tg_row) {
  /* Most spans stop at a tile boundary within this row. */
  *x += (int)adv;
  if (*x < width) return;
  *y += *x / width;
  *x %= width;
  *tg_row = tile_group + (size_t)(*y >> GROUP_BITS) * (size_t)tiles_x;
}

/* Writes a prefix code whose only symbol is `sym` (< 256). */
static void put_single_symbol_code(wll_bw* bw, int sym) {
  wll_bw_put(bw, 1, 1); /* simple code */
  wll_bw_put(bw, 0, 1); /* one symbol */
  if (sym <= 1) {
    wll_bw_put(bw, 0, 1);
    wll_bw_put(bw, (uint32_t)sym, 1);
  } else {
    wll_bw_put(bw, 1, 1);
    wll_bw_put(bw, (uint32_t)sym, 8);
  }
}

/* Writes a sub-image whose pixels all equal 0x0000gg00 (only green set):
 * all five codes have a single symbol, so the pixels take no bits. */
static void put_constant_green_image(wll_bw* bw, int green) {
  wll_bw_put(bw, 0, 1); /* no color cache */
  put_single_symbol_code(bw, green);
  for (int i = 0; i < 4; ++i) put_single_symbol_code(bw, 0);
}

/* Encode the group or predictor map with a single prefix-code group.
 * When adjacent IDs frequently agree, compare two actual bit counts.
 * Restore the writer and its incomplete byte if literals win. */
static void put_group_image(wll_bw* bw, group* g, const uint8_t* index, size_t n, int width) {
#if !COMPACT
  (void)width;
#endif
  memset(g->counts, 0, sizeof(g->counts));
  for (size_t i = 0; i < n; ++i) g->counts[OFF_GREEN + index[i]]++;
  g->counts[OFF_RED] = g->counts[OFF_BLUE] = g->counts[OFF_ALPHA] = 1;
#if COMPACT
  const size_t pos = bw->pos;
  const uint64_t acc = bw->acc;
  const int bits = bw->nbits;
#endif
  wll_bw_put(bw, 0, 1); /* no color cache */
  group_store(bw, g, 0);
#if COMPACT
  if (n >= 128 && !bw->error) {
    size_t lit = wll_bw_bits(bw);
    for (int k = 0; k < 256; k++) lit += (size_t)(g->packed[k] >> 16) * g->counts[k];
    size_t same = 0;
    for (size_t i = 1; i < n; i++) same += index[i] == index[i - 1];
    if (lit > 8 * pos + bits + 64 && same * 100 >= n * 65) {
      bw->pos = pos;
      bw->acc = acc;
      bw->nbits = bits;
      if (wll_pack_meta(bw, index, width, n) && wll_bw_bits(bw) < lit) return;
      if (bw->error) return;
      bw->pos = pos;
      bw->acc = acc;
      bw->nbits = bits;
      wll_bw_put(bw, 0, 1);
      group_store(bw, g, 0);
    }
  }
#endif
  for (size_t i = 0; i < n; ++i) {
    const uint32_t c = g->packed[OFF_GREEN + index[i]];
    wll_bw_put(bw, c & 0xffff, (int)(c >> 16));
  }
}

/* Each worker writes a disjoint range, first of residual rows, then of
 * tokens. Their boundaries need not coincide. No cache or global state
 * is shared across calls. */
enum { MAX_WORKERS = 16, MAX_GROUPS = COMPACT ? 10 : 2 };
typedef struct {
  int width, height, tiles_x, workers;
  const uint8_t* rgba;
  size_t stride;
  uint8_t* modes;
  uint16_t* hits;
  uint32_t* cross;
  uint8_t* energy;
  uint32_t* res;
  uint8_t* labels;
  uint64_t *eql, *equ, *cand;
  int mono, num_groups;
#if COMPACT
  int distant, original;
#endif
  int alpha_zero[MAX_GROUPS];
  int dist_sym[2], dist_nbits[2];
  uint32_t dist_extra[2];
  group* tables;
} frame;

/* Wide stores may touch seven bytes beyond a strip's full-byte end.
 * Hold the beginning of each following strip in private storage until
 * every writer has returned. A prefix run starts with fewer than eight
 * bytes, emits at most 16 tokens (at most eight bytes each), and has
 * one final wide store. Even a match crossing the run end is one token. */
enum { HEAD_PIXELS = 16, HEAD_BYTES = 16 + 8 * HEAD_PIXELS };
typedef struct {
  uint32_t* rows;
  int y0, y1;
  uint32_t channels, alpha;
#if COMPACT
  /* Each worker owns a histogram of 8x8 tile costs for the two alpha classes. */
  uint32_t weights[2][129];
#endif
  size_t begin, end;
  group* hist;
  copy* matches;
  size_t used, extra;
  size_t bit_count;
  fast_bw output;
  size_t head_len;
  uint8_t* target;
  uint8_t head[HEAD_BYTES];
} strip;

/* A copy crossing a cut has a start candidate among the three preceding
 * positions. Every group of four symbols within the copy is a candidate.
 * Move cuts past these positions to preserve the original greedy parse. */
static size_t safe_cut(const uint64_t* cand, size_t k, size_t n) {
  if (!k || k == n) return k;
  if (k < 3) k = 3;
  while (k < n) {
    size_t i = k - 3;
    unsigned s = (unsigned)(i & 63);
    uint64_t a = cand[i >> 6] >> s;
    if (s > 61) a |= cand[(i >> 6) + 1] << (64 - s);
    if (!(a & 7)) break;
    if (a == UINT64_MAX)
      k += 64;
    else
      k += (a & 4) ? 3 : (a & 2) ? 2 : 1;
  }
  return k < n ? k : n;
}

#if !COMPACT
static inline void add_count(uint32_t* gr, uint32_t* r, uint32_t* b, uint32_t v) {
  gr[(v >> 8) & 255]++;
  r[v & 255]++;
  b[(v >> 16) & 255]++;
}

#endif
#if COMPACT
static inline unsigned block_hash(const uint32_t* p) {
  uint32_t v = p[0] + p[1] * 0x1e35a7bdu + p[2] * 0x98a3b0u + p[3] * 0x7d2743a1u;
  return (v * 0x9e3779b1u) >> 18;
}
/* A hash hit proposes a distance, and a word-for-word comparison checks
 * the complete copy. Every position below the current token is available
 * in the residual image, even across a strip boundary. */
static inline int long_match(const uint32_t* p, size_t d, int limit) {
  int k = 4;
  for (; k + 4 <= limit; k += 4) {
    uint32x4_t diff = veorq_u32(vld1q_u32(p + k), vld1q_u32(p + k - d));
    if (vmaxvq_u32(diff)) break;
  }
  while (k < limit && p[k] == (p - d)[k]) k++;
  return k;
}
static inline size_t far_candidate(const uint32_t* res, size_t i, size_t end, size_t n,
                                   size_t local, uint32_t* prev, size_t* match) {
  const size_t last = local < end ? local + 1 : end;
  for (size_t q = i; q < last && q + 4 <= n; q++) {
    const uint32_t* p = res + q;
    const unsigned h = block_hash(p);
    size_t off = q - prev[h];
    prev[h] = (uint32_t)q;
    if (off > WLL_WINDOW_SIZE || off == 0 || off == 1) continue;
    if (!memcmp(p, p - off, 16)) {
      *match = off;
      return q;
    }
  }
  return local;
}
#endif

static void count_strip(const frame* f, strip* job) {
  const size_t n = job->end;
  if (n <= job->begin) return;
  const int width = f->width, tiles_x = f->tiles_x, num_groups = f->num_groups;
  const uint32_t* res = f->res;
  const uint8_t* tile_group = f->labels;
  const uint64_t *eql = f->eql, *equ = f->equ, *cand = f->cand;
  const int* dist_sym = f->dist_sym;
#if !COMPACT
  const int* alpha_zero = f->alpha_zero;
  const int mono = f->mono;
#endif
  group* groups = job->hist;
  copy* copies = job->matches;
  size_t num_copies = 0;
#if COMPACT
  size_t next = 0;
#endif
  size_t extra_total = 0;
#if COMPACT
  /* Ignore cache history at a strip boundary. Each sentinel hashes to
   * another slot, so a hit requires an actual insertion in this strip.
   * The first strip knows the decoder starts with all zeros. */
  uint32_t cache[CACHE_SIZE] = {0};
  /* Seed the dictionary from preceding pixels, then add the beginning
   * of each match and spaced positions inside long copies. Reads touch
   * the completed residual image. Every strip owns its dictionary. */
  uint32_t prev[16384];
  if (f->distant) {
    memset(prev, 0, sizeof(prev));
    const size_t start = job->begin > 16384 ? job->begin - 16384 : 0;
    for (size_t q = start; q < job->begin && q + 4 <= n; q += 2)
      if (res[q] != res[q + 3]) prev[block_hash(res + q)] = (uint32_t)q;
  }
  if (job->begin) cache[0] = 0xffffffffu;
#endif

  {
    size_t i = job->begin;
    int x = (int)(i % width), y = (int)(i / width);
    const uint8_t* tg_row = tile_group + (size_t)(y >> GROUP_BITS) * tiles_x;
    while (i < n) {
      const size_t start = i;
      size_t end = run_end(tg_row, tiles_x, x, width, i, n, num_groups);
      if (end > n) end = n;
      const int gi = tg_row[x >> GROUP_BITS];
      uint32_t* c = groups[gi].counts;
#if !COMPACT
      uint32_t* const gr = groups[gi].green;
      uint32_t* const rb = groups[gi].red_blue;
#endif
      while (i < end) {
        /* Literals up to the next copy candidate. */
#if COMPACT
        size_t match = 0;
        size_t lit_end;
        if (f->distant) {
          if (next < i || next == 0) next = next_candidate(cand, i, n);
          lit_end = far_candidate(res, i, end, n, next < end ? next : end, prev, &match);
        } else {
          lit_end = next_candidate(cand, i, end);
        }
#else
        const size_t lit_end = next_candidate(cand, i, end);
#endif

#if COMPACT
        if (f->mono) {
          for (size_t q = i; q < lit_end; ++q) c[(res[q] >> 8) & 255]++;
          c[OFF_RED] += (uint32_t)(lit_end - i);
          c[OFF_BLUE] += (uint32_t)(lit_end - i);
          c[OFF_ALPHA] += (uint32_t)(lit_end - i);
        } else
          for (size_t q = i; q < lit_end; ++q) {
            const uint32_t v = res[q];
            const uint32_t slot = (0x1e35a7bdu * v) >> (32 - CACHE_BITS);
            int hit = cache[slot] == v;
            cache[slot] = v;
            f->hits[q] = hit ? OFF_CACHE + slot : 0;
            c[OFF_CACHE + slot] += hit;
            uint32_t* other = groups[gi].saved;
            uint32_t* green = hit ? other : c;
            uint32_t* color = hit ? other + 256 : c + OFF_RED;
            green[(v >> 8) & 255]++;
            color[(v >> 16) & 255]++;
            color[256 + (v & 255)]++;
            if (!f->alpha_zero[gi]) color[512 + (v >> 24)]++;
          }
#else
        size_t q = i;
        if (mono) {
          for (; q + 4 <= lit_end; q += 4) {
            gr[(res[q] >> 8) & 255]++;
            gr[256 + ((res[q + 1] >> 8) & 255)]++;
            gr[512 + ((res[q + 2] >> 8) & 255)]++;
            gr[768 + ((res[q + 3] >> 8) & 255)]++;
          }
          for (; q < lit_end; ++q) gr[(res[q] >> 8) & 255]++;
          c[OFF_RED] += (uint32_t)(lit_end - i);
          c[OFF_BLUE] += (uint32_t)(lit_end - i);
        } else if (!rb) {
          uint32_t* red = c + OFF_RED;
          uint32_t* blue = c + OFF_BLUE;
          for (; q + 8 <= lit_end; q += 8) {
            add_count(gr + 0, red, blue, res[q + 0]);
            add_count(gr + 256, groups[gi].lanes + 0, groups[gi].lanes + 256, res[q + 1]);
            add_count(gr + 512, groups[gi].lanes + 512, groups[gi].lanes + 768, res[q + 2]);
            add_count(gr + 768, groups[gi].lanes + 1024, groups[gi].lanes + 1280, res[q + 3]);
            add_count(gr + 0, red, blue, res[q + 4]);
            add_count(gr + 256, groups[gi].lanes + 0, groups[gi].lanes + 256, res[q + 5]);
            add_count(gr + 512, groups[gi].lanes + 512, groups[gi].lanes + 768, res[q + 6]);
            add_count(gr + 768, groups[gi].lanes + 1024, groups[gi].lanes + 1280, res[q + 7]);
          }
          for (; q < lit_end; ++q) add_count(gr, red, blue, res[q]);
        } else {
          for (; q + 4 <= lit_end; q += 4) {
            count_literal(gr, rb, res[q]);
            count_literal(gr + 256, rb, res[q + 1]);
            count_literal(gr + 512, rb, res[q + 2]);
            count_literal(gr + 768, rb, res[q + 3]);
          }
          for (; q < lit_end; ++q) count_literal(gr, rb, res[q]);
        }
        /* Known zero alpha residuals are counted in one go. */
        if (alpha_zero[gi]) {
          c[OFF_ALPHA] += (uint32_t)(lit_end - i);
        } else {
          for (q = i; q < lit_end; ++q) c[OFF_ALPHA + (res[q] >> 24)]++;
        }
#endif
        const size_t j = lit_end;
        if (j == end) {
          i = j;
          break;
        }
        /* As libwebp's RLE parse: the previous pixel unless the pixel
         * above gives a longer copy. */
        const int max_len = n - j < MAX_COPY ? (int)(n - j) : MAX_COPY;
        const int l1 = ones_from(eql, j, max_len);
        const int l2 = ones_from(equ, j, max_len);
        const int d = l1 >= l2 && l1 >= MIN_COPY ? 0 : 1;
        int len = d ? l2 : l1;
        unsigned distance = (unsigned)d;
#if COMPACT
        size_t span = d ? (size_t)width : 1;
        if (f->distant) {
          /* A short improvement seldom pays for a longer distance code. */
          if (match && match != span) {
            const int far = long_match(res + j, match, max_len);
            if (len < MIN_COPY || far > len + 2) {
              len = far;
              span = match;
            }
          }
          distance = wll_distance_to_plane_code(width, (uint32_t)span) - 1;
          if (span > 1) {
            int last = len < 12 ? len : 12;
            for (int k = 1; k < last && j + k + 4 <= n; k++)
              prev[block_hash(res + j + k)] = (uint32_t)(j + k);
            for (size_t q = j + last; q + 4 < j + (size_t)len; q += 12)
              prev[block_hash(res + q)] = (uint32_t)q;
          }
        }
#endif
        copies[num_copies].pos = (uint32_t)j;
        copies[num_copies].len = (uint16_t)len;
        copies[num_copies].dist = distance;
        ++num_copies;
        int code, nbits;
        uint32_t extra;
        wll_prefix_encode((uint32_t)len, &code, &nbits, &extra);
        c[OFF_GREEN + WLL_NUM_LITERAL_CODES + code]++;
        extra_total += nbits;
#if COMPACT
        if (f->distant) {
          wll_prefix_encode(distance + 1, &code, &nbits, &extra);
          c[OFF_DIST + code]++;
          extra_total += nbits;
        } else
#endif
        {
          c[OFF_DIST + dist_sym[d]]++;
          extra_total += f->dist_nbits[d];
        }
        i = j + (size_t)len;
#if COMPACT
        /* The final period of an overlapping copy has the same cache
         * effect as writing the whole repeated sequence. */
        if (!f->mono)
          for (size_t q = i - (span < (size_t)len ? span : (size_t)len); q < i; ++q) {
            uint32_t v = res[q];
            cache[(0x1e35a7bdu * v) >> (32 - CACHE_BITS)] = v;
          }
#endif
      }
      if (num_groups > 1 && i < n) {
        advance(tile_group, tiles_x, width, i - start, &x, &y, &tg_row);
      }
    }
  }

#if !COMPACT
  for (int g = 0; g < num_groups; ++g) {
    uint32_t* c = groups[g].counts;
    for (int s = 0; s < 256; ++s) {
      for (int t = 0; t < 4; ++t) c[OFF_GREEN + s] += groups[g].green[t * 256 + s];
    }
    const uint32_t* rb = groups[g].red_blue;
    if (!rb && !mono) {
      for (int l = 0; l < 3; l++)
        for (int z = 0; z < 512; z++) c[OFF_RED + z] += groups[g].lanes[l * 512 + z];
    }
    if (!rb) continue;
    for (int r = 0; r < 256; ++r) {
      uint32_t sum = 0;
      for (int b = 0; b < 256; ++b) {
        sum += rb[r * 256 + b];
        c[OFF_BLUE + b] += rb[r * 256 + b];
      }
      c[OFF_RED + r] += sum;
    }
  }

#endif
  job->used = num_copies;
  job->extra = extra_total;
}

static void write_strip(const frame* f, strip* job) {
  const size_t n = job->end;
  if (n <= job->begin) return;
  const int width = f->width, tiles_x = f->tiles_x, num_groups = f->num_groups;
  const uint32_t* res = f->res;
  const uint8_t* tile_group = f->labels;
  const int *alpha_zero = f->alpha_zero, *dist_sym = f->dist_sym;
  const int* dist_nbits = f->dist_nbits;
  const uint32_t* dist_extra = f->dist_extra;
  int mono = f->mono;
  const group* groups = f->tables;
  const copy* copies = job->matches;
  const size_t num_copies = job->used;

  {
    fast_bw w = job->output;
    size_t i = job->begin, ci = 0;
    int x = (int)(i % width), y = (int)(i / width);
    const uint8_t* tg_row = tile_group + (size_t)(y >> GROUP_BITS) * tiles_x;
    int front = (w.p == job->head);
    while (i < n) {
      if (front && w.p >= job->head + 8) {
        job->head_len = (size_t)(w.p - job->head);
        w.p = job->target + job->head_len;
        front = 0;
      }
      const size_t start = i;
      size_t end = run_end(tg_row, tiles_x, x, width, i, n, num_groups);
      if (end > n) end = n;
      if (front && end > i + HEAD_PIXELS) end = i + HEAD_PIXELS;
      const int gi = tg_row[x >> GROUP_BITS];
      const uint32_t* pk = groups[gi].packed;
      while (i < end) {
        const size_t lit_end = ci < num_copies && copies[ci].pos < end ? copies[ci].pos : end;

#if COMPACT
        if (!groups[gi].cached) {
          if (mono)
            emit_green(&w, pk, res + i, lit_end - i);
          else
            emit_literals(&w, pk, res + i, lit_end - i, !alpha_zero[gi]);
        } else
          for (size_t q = i; q < lit_end; ++q) {
            unsigned idx = f->hits[q];
            int bits;
            uint64_t code = literal_bits(pk, res[q], !alpha_zero[gi], &bits);
            const uint32_t v = pk[idx];
            fbw_put_long(&w, idx ? (v & 65535) : code, idx ? (int)(v >> 16) : bits);
          }
#else
        if (lit_end > i) {
          size_t q = i, len = lit_end - i;
          if (mono) {
            emit_green(&w, pk, res + q, len);
          } else if (groups[gi].rb_coded) {
            emit_literals_rb(&w, pk, groups[gi].red_blue, res + q, len);
          } else {
            emit_literals(&w, pk, res + q, len, !alpha_zero[gi]);
          }
        }
#endif
        if (lit_end == end) {
          i = end;
          break;
        }
        const copy* cp = &copies[ci++];

        int code, nbits;
        uint32_t extra;
        wll_prefix_encode(cp->len, &code, &nbits, &extra);
        const uint32_t lc = pk[OFF_GREEN + WLL_NUM_LITERAL_CODES + code];
        fbw_put(&w, (lc & 0xffff) | (uint64_t)extra << (lc >> 16), (int)(lc >> 16) + nbits);
#if COMPACT
        if (f->distant) {
          wll_prefix_encode(cp->dist + 1, &code, &nbits, &extra);
          const uint32_t dc = pk[OFF_DIST + code];
          fbw_put(&w, (dc & 65535) | (uint64_t)extra << (dc >> 16), (int)(dc >> 16) + nbits);
        } else
#endif
        {
          const uint32_t dc = pk[OFF_DIST + dist_sym[cp->dist]];
          fbw_put(&w, (dc & 0xffff) | (uint64_t)dist_extra[cp->dist] << (dc >> 16),
                  (int)(dc >> 16) + dist_nbits[cp->dist]);
        }
        i = lit_end + cp->len;
      }
      if (num_groups > 1 && i < n) {
        advance(tile_group, tiles_x, width, i - start, &x, &y, &tg_row);
      }
    }
    job->output = w;
  }
}

/* The five code lengths and the extra LZ bits determine the exact size
 * of each strip in advance. Write to disjoint offsets in the final
 * allocation, with one guard word after the VP8L payload. Boundary
 * bytes are combined in order, even for empty and sub-byte strips. */
static int emit_strips(wll_bw* bw, const frame* f, strip* jobs, int parts) {
  size_t total = bw->nbits;
  for (int i = 0; i < parts; ++i) {
    strip* job = jobs + i;
    size_t bits = job->extra;
    for (int g = 0; g < f->num_groups; ++g) {
      const uint32_t* pk = f->tables[g].packed;
      const uint32_t* freq = job->hist[g].counts;
      for (int k = 0; k < GROUP_SYMBOLS; ++k) bits += (size_t)(pk[k] >> 16) * freq[k];
    }
    job->bit_count = bits;
    total += bits;
  }
  if (bw->error) return 0;
  const size_t payload = bw->pos + ((total + 7) >> 3);
  if (payload > UINT32_MAX - 13) return 0;
  bw->packet = malloc(20 + payload + 8);
  if (!bw->packet) return 0;
  memcpy(bw->packet + 20, bw->buf, bw->pos);
  uint8_t* base = bw->packet + 20 + bw->pos;
  size_t dest = bw->nbits;
  for (int i = 0; i < parts; ++i) {
    strip* job = jobs + i;
    job->target = base + (dest >> 3);
    job->head_len = 0;
    job->output = (fast_bw){i ? job->head : job->target, 0, (int)(dest & 7)};
    dest += job->bit_count;
  }
  run_jobs(parts, f->workers, ^(size_t i) {
    write_strip(f, jobs + i);
  });
  uint64_t carry = bw->acc;
  int pending = bw->nbits;
  for (int i = 0; i < parts; ++i) {
    strip* job = jobs + i;
    const fast_bw w = job->output;
    const size_t bits = job->bit_count + pending;
    const size_t len = bits >> 3;
    if (w.nbits != (int)(bits & 7)) return 0;
    if (i && !job->head_len) {
      if (w.p != job->head + len) return 0;
      job->head_len = len;
    } else if (w.p != job->target + len)
      return 0;
    if (job->head_len) memcpy(job->target, job->head, job->head_len);
    if (len) {
      *job->target |= (uint8_t)carry;
      carry = w.acc;
    } else
      carry |= w.acc;
    pending = w.nbits;
  }
  if (pending) bw->packet[20 + payload - 1] = (uint8_t)carry;
  bw->packet_size = payload;
  return 1;
}

static void prepare_strips(frame* f, strip* jobs, int parts, group* hist, copy* copies, size_t n) {
  size_t start = 0;
  for (int i = 0; i < parts; ++i) {
    jobs[i].begin = start;
    size_t stop = n * (i + 1) / parts;
    if (stop < start) stop = start;
    start = jobs[i].end = safe_cut(f->cand, stop, n);
    jobs[i].hist = hist + i * f->num_groups;
    jobs[i].matches = copies + jobs[i].begin / MIN_COPY;
  }
  run_jobs(parts, f->workers, ^(size_t i) {
    count_strip(f, jobs + i);
  });
}

/* Two workers must never OR into the same mask word. Stripes are
 * enabled only for widths of at least 64. Each skips its first row
 * except the first stripe. Complete those boundary rows after the join. */
static void finish_masks(frame* f, const strip* jobs, int stripes, int* alpha_used) {
  uint32_t alpha = ~0u, channels = 0;
  for (int i = 0; i < stripes; ++i) {
    if (i) {
      const size_t k = (size_t)jobs[i].y0 * f->width;
      masks_neon(f->res, k, k + f->width, f->width, f->eql, f->equ);
    }
    alpha &= jobs[i].alpha;
    channels |= jobs[i].channels;
  }
  *alpha_used = (alpha >> 24) != 255;
  f->mono = (channels & 0xffff00ffu) == 0;
}

static void alpha_groups(frame* f, size_t tiles) {
  size_t ones = 0;
  for (size_t i = 0; i < tiles; ++i) ones += f->labels[i];
  f->num_groups = ones && ones < tiles ? 2 : 1;
  f->alpha_zero[0] = ones < tiles;
  if (ones == tiles) memset(f->labels, 0, tiles);
}

static void write_group_ids(wll_bw* bw, const frame* f, size_t tiles) {
  if (f->num_groups > 1) {
    group scratch;
    wll_bw_put(bw, 1, 1);
    wll_bw_put(bw, GROUP_BITS - 2, 3);
    put_group_image(bw, &scratch, f->labels, tiles, f->tiles_x);
  } else
    wll_bw_put(bw, 0, 1);
}

#endif
