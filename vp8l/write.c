/* SPDX-License-Identifier: Apache-2.0 */
/* VP8L image writer. Bitstream syntax follows RFC 9649, section 3.
 * Fixed strip boundaries keep worker scheduling out of the byte stream.
 * Each strip owns residuals, a list of exceptions to literal coding, and
 * the counts needed to assign exact bit positions before parallel output. */
#include "native/frame.h"
#include "native/parallel.h"

#if !defined(QUICKWEBP_NO_LOSSY) || !defined(QUICKWEBP_NO_LOSSLESS)

#include <arm_neon.h>
#include <stdlib.h>
#include <string.h>

#if defined(__clang__)
#define WRITE_UNROLL _Pragma("clang loop unroll(full)")
#define WRITE_FOUR _Pragma("clang loop unroll_count(4)")
#elif defined(__GNUC__)
#define WRITE_UNROLL _Pragma("GCC unroll 16")
#define WRITE_FOUR _Pragma("GCC unroll 4")
#else
#define WRITE_UNROLL
#define WRITE_FOUR
#endif
#if defined(__GNUC__) || defined(__clang__)
#define WRITE_INLINE static inline __attribute__((always_inline))
#else
#define WRITE_INLINE static inline
#endif

#include "write_codes.h"
#ifndef QUICKWEBP_NO_LOSSLESS
#include "write_filter.h"
#ifdef QUICKWEBP_X86_DISPATCH
#include "platform/x86/dispatch.h"
#endif
#endif

/* Width and height describe the original frame. Pitch describes the
 * entropy image, whose width changes when several indices share a byte. */
typedef struct {
  int width, height, pitch;
  const uint8_t *mask;
  int transparency;
  int green, predictor, cross, packed;
  int entries;
  const uint32_t *palette;
  int tile_bits, columns, blocks;
  const uint8_t *modes;
  const uint32_t *coefficients;
  int groups, cache_bits;
  const uint8_t *regions;
  uint16_t *alpha_symbols;
} Layout;

static inline int slots(const Layout *fmt) {
  return fmt->cache_bits ? 1 << fmt->cache_bits : 0;
}

enum { MAX_STRIPS = 32 };

typedef struct {
  int at;
  unsigned item;
} Command;

typedef struct {
  int start, end;
  uint32_t mask;
  Command *begin, *cursor;
  uint32_t *hist;
  size_t bits;
  Sink tail;
} Strip;

#ifndef QUICKWEBP_NO_LOSSLESS
static inline void count_pixel(uint32_t *h, unsigned x, int rgb, int alpha) {
  h[GREEN + ((x >> 8) & 255)]++;
  if (rgb) {
    h[RED + (x & 255)]++;
    h[BLUE + ((x >> 16) & 255)]++;
  }
  if (alpha) h[ALPHA + (x >> 24)]++;
}
#endif

static inline void copy_pixels(Strip *strip, uint32_t *h, int pos, int n, unsigned distance) {
  *strip->cursor++ = (Command){pos, ((distance - 1) << 12) | (unsigned)(n - 1)};
  int a = prefix(n), b = prefix(distance);
  h[LENGTH + a]++;
  h[DIST + b]++;
  strip->bits += payload(a) + payload(b);
}

#ifndef QUICKWEBP_NO_LOSSLESS
/* A four-pixel run is two identical pairs of identical colours. */
static inline int same_four(const uint32_t *p) {
  uint64_t a, b;
  memcpy(&a, p, sizeof(a));
  memcpy(&b, p + 2, sizeof(b));
  return a == b && (uint32_t)a == (uint32_t)(a >> 32);
}

/* A run is known to have three matching pixels already. Long stretches
 * of zero residuals dominate the margins of cutouts and icons. */
static inline int long_run(const uint32_t *p, int max) {
  int n = 3;
  const uint32_t word = p[0];
  const uint32x4_t ref = vdupq_n_u32(word);
  if (!word) {
    while (n + 16 <= max) {
      uint32x4_t a = vorrq_u32(vld1q_u32(p + n), vld1q_u32(p + n + 4));
      uint32x4_t b = vorrq_u32(vld1q_u32(p + n + 8), vld1q_u32(p + n + 12));
      if (vmaxvq_u32(vorrq_u32(a, b))) break;
      n += 16;
    }
  }
  while (n + 4 <= max && !vmaxvq_u32(veorq_u32(vld1q_u32(p + n), ref))) n += 4;
  while (n < max && p[n] == word) n++;
  return n;
}

static inline int repeat_length(const uint32_t *p, const uint32_t *q, int max) {
  int n = 0;
  while (n + 4 <= max) {
    uint32x4_t diff = veorq_u32(vld1q_u32(p + n), vld1q_u32(q + n));
    if (vmaxvq_u32(diff)) break;
    n += 4;
  }
  while (n < max && p[n] == q[n]) n++;
  return n;
}
#endif

#include "write_search.h"

#ifndef QUICKWEBP_NO_LOSSLESS
#include "write_tune.h"

/* Only stop the dense histogram loop when one aligned group of four
 * has a constant value. Shorter repeats are cheap to leave as literals. */
static inline int constant_group(const uint32_t *p) {
  uint32x4_t a = vld1q_u32(p), b = vld1q_u32(p + 4);
  uint32x4_t c = vld1q_u32(p + 8), d = vld1q_u32(p + 12);
  uint32x4_t hi = vpmaxq_u32(vpmaxq_u32(a, b), vpmaxq_u32(c, d));
  uint32x4_t lo = vpminq_u32(vpminq_u32(a, b), vpminq_u32(c, d));
  return vmaxvq_u32(vceqq_u32(hi, lo)) != 0;
}

WRITE_INLINE void tokenize(Strip *strip, const uint32_t *p, int rgb, int alpha) {
  uint32_t *h = strip->hist;
  uint32_t banks[4][CACHE] = {{0}};
  int i = strip->start, end = strip->end;
  count_pixel(h, p[i++], rgb, alpha);
  while (i < end) {
    if (i + 16 <= end && !constant_group(p + i)) {
      WRITE_FOUR
      for (int j = 0; j < 16; j++) count_pixel(banks[j & 3], p[i + j], rgb, alpha);
      i += 16;
      continue;
    }
    int stop = qw_min(i + 16, end);
    while (i < stop) {
      if (i + 2 < end && same_four(p + i - 1) &&
          (rgb || (i + 4 < end && p[i + 3] == p[i] && p[i + 4] == p[i]))) {
        int n = long_run(p + i, qw_min(end - i, 4096));
        copy_pixels(strip, h, i, n, 2);
        i += n;
        break;
      }
      count_pixel(h, p[i++], rgb, alpha);
    }
  }
  for (int j = 0; j < 4; j++)
    for (int k = 0; k < CACHE; k++) h[k] += banks[j][k];
  /* An omitted plane can be live in the global table. */
  if (!rgb || !alpha) {
    unsigned total = 0;
    for (int j = GREEN; j < LENGTH; j++) total += h[j];
    if (!rgb) h[RED] = h[BLUE] = total;
    if (!alpha) h[ALPHA] = total;
  }
}

#endif

/* The low 6 bits of a sum of codes give its total length for <= 4
 * literal alphabets. The shifts depend only on this low part. */
static inline uint64_t triple(Code g, Code r, Code b) {
  return (g >> 8) | ((uint64_t)(r >> 8) << (g & 63)) | ((uint64_t)(b >> 8) << ((g + r) & 63));
}

/* Store ahead within this strip and keep only the incomplete byte. A
 * long symbol or a command can leave more than one word to flush. */
static inline void packet(Sink *s, uint64_t bits, int len) {
  int n = s->used + len;
  if (n >= 64) {
    put(s, bits, len);
    return;
  }
  uint64_t word = s->bits | bits << s->used;
  memcpy(s->dst, &word, 8);
  s->dst += n >> 3;
  s->used = n & 7;
  s->bits = word >> (n & 56);
}

WRITE_INLINE void literals(Sink *s, const uint32_t *p, int n, const Code *table, int rgb,
                           int alpha, int packed, const uint16_t *alpha_symbols) {
  if (packed && alpha) {
    for (int i = 0; i < n; ++i) {
      unsigned x = p[i];
      Code g = table[x & 4095];
      Code r = table[RED + ((x >> 12) & 511)];
      Code b = table[BLUE + (x >> 21)];
      Code a = table[alpha_symbols[i]];
      int prior = (g + r + b) & 63;
      uint64_t bits = triple(g, r, b) | ((uint64_t)(a >> 8) << prior);
      int len = (prior + a) & 63;
      if (s->end - s->dst >= 8)
        packet(s, bits, len);
      else
        put(s, bits, len);
    }
    return;
  }
  if (!rgb && !alpha) {
    while (n >= 4 && s->end - s->dst >= 8) {
      const uint8_t *q = (const uint8_t *)p;
      Code a = table[GREEN + q[1]], b = table[GREEN + q[5]], c = table[GREEN + q[9]],
           d = table[GREEN + q[13]];
      uint64_t bits = triple(a, b, c) | (uint64_t)(d >> 8) << ((a + b + c) & 63);
      packet(s, bits, (a + b + c + d) & 63);
      p += 4;
      n -= 4;
    }
  }
  if (rgb && !alpha) {
    while (n >= 2 && s->end - s->dst >= 8) {
      Code g, r, b, u, v, w;
      if (packed) {
        uint32_t first = p[0], second = p[1];
        g = table[first & 4095];
        r = table[RED + ((first >> 12) & 511)];
        b = table[BLUE + (first >> 21)];
        u = table[second & 4095];
        v = table[RED + ((second >> 12) & 511)];
        w = table[BLUE + (second >> 21)];
      } else {
        const uint8_t *q = (const uint8_t *)p;
        g = table[GREEN + q[1]];
        r = table[RED + q[0]];
        b = table[BLUE + q[2]];
        u = table[GREEN + q[5]];
        v = table[RED + q[4]];
        w = table[BLUE + q[6]];
      }
      /* Pack red and blue before shifting past green. The shifts for the
       * two pixels are independent of their total code lengths. */
      uint64_t first = (g >> 8) | ((r >> 8) | ((uint64_t)(b >> 8) << (r & 63))) << (g & 63);
      uint64_t second = (u >> 8) | ((v >> 8) | ((uint64_t)(w >> 8) << (v & 63))) << (u & 63);
      int a = (g + r + b) & 255, d = (u + v + w) & 255;
      if (a + d > 63) {
        put(s, first, a);
        put(s, second, d);
      } else {
        packet(s, first | (second << a), a + d);
      }
      p += 2;
      n -= 2;
    }
  }
  for (int i = 0; i < n; i++) {
    unsigned x = p[i];
    if (packed) {
      Code g = table[x & 4095];
      Code r = table[RED + ((x >> 12) & 511)];
      Code b = table[BLUE + (x >> 21)];
      put(s, triple(g, r, b), (g + r + b) & 255);
      continue;
    }
    Code green = table[GREEN + ((x >> 8) & 255)];
    uint64_t bits = green >> 8;
    int len = green & 255;
    if (rgb) {
      Code red = table[RED + (x & 255)], blue = table[BLUE + ((x >> 16) & 255)];
      bits |= (uint64_t)(red >> 8) << len;
      len += red & 255;
      bits |= (uint64_t)(blue >> 8) << len;
      len += blue & 255;
    }
    if (alpha) {
      Code a = table[ALPHA + (x >> 24)];
      bits |= (uint64_t)(a >> 8) << len;
      len += a & 255;
    }
    if (s->end - s->dst >= 8)
      packet(s, bits, len);
    else
      put(s, bits, len);
  }
}

static inline int send_command(Sink *s, const Command *c, const Code *table) {
  unsigned n = (c->item & 4095) + 1;
  if (n == 1) {
    send(s, table[CACHE + (c->item >> 12)]);
  } else {
    number(s, table + LENGTH, n);
    number(s, table + DIST, (c->item >> 12) + 1);
  }
  return c->at + n;
}

WRITE_INLINE void body(Strip *strip, const uint32_t *p, const Code *table, int rgb,
                       int alpha) {
  Sink s = strip->tail;
  int i = strip->start;
  for (Command *c = strip->begin; c < strip->cursor; c++) {
    /* Back-to-back copies may extend beyond the materialized row period. */
    if (i < c->at) literals(&s, p + i, c->at - i, table, rgb, alpha, 0, NULL);
    i = send_command(&s, c, table);
  }
  if (i < strip->end) literals(&s, p + i, strip->end - i, table, rgb, alpha, 0, NULL);
  strip->tail = s;
}

#ifndef QUICKWEBP_NO_LOSSY
/* Alpha literals live in the green alphabet. Read the original bytes again
 * while emitting the stream, so even a large mask needs no RGBA scratch. */
static void mask_body(Strip *st, const uint8_t *p, const Code *table) {
  Sink s = st->tail;
  int i = st->start;
  Command *cmd = st->begin;
  for (;;) {
    int end = cmd == st->cursor ? st->end : cmd->at;
    while (i + 4 <= end && s.end - s.dst >= 8) {
      Code a = table[GREEN + p[i]], b = table[GREEN + p[i + 1]],
           c = table[GREEN + p[i + 2]], d = table[GREEN + p[i + 3]];
      packet(&s, triple(a, b, c) | ((uint64_t)(d >> 8) << ((a + b + c) & 63)),
             (a + b + c + d) & 63);
      i += 4;
    }
    while (i < end) send(&s, table[GREEN + p[i++]]);
    if (cmd == st->cursor) break;
    i = send_command(&s, cmd++, table);
  }
  st->tail = s;
}
#endif

#include "write_stream.h"
#include "write_palette.h"
#ifndef QUICKWEBP_NO_LOSSLESS
#ifdef QUICKWEBP_X86_DISPATCH
static WritePixels *pixel_kernel(void) {
  static WritePixels *const filters[] = {qw_write_pixels_base, qw_write_pixels_sse41,
                                         qw_write_pixels_avx2};
  return filters[qw_x86_level()];
}
#endif

#include "write_adaptive.h"
#include "write_compact.h"

/* Estimate code lengths on evenly spaced rows. The number of leading zeros
 * in each signed residual magnitude estimates bits saved over a flat code. */
static int fast_mode(const uint8_t *rgba, int width, int height, size_t stride) {
  if (width < 17 || height < 4 || width * height < 512) return 11;
  int rows = qw_min(height - 1, 16);
  int span = qw_min(width - 1, 32);
  uint16x8_t benefit[5] = {0};
  for (int j = 0; j < rows; ++j) {
    int y = 1 + (height - 1) * (2 * j + 1) / (2 * rows);
    int off = 1 + ((j * 13 + 5) & 15) * (width - 1 - span) / 15;
    const uint8_t *p = rgba + y * stride + off * 4;
    for (int x = 0; x + 4 <= span; x += 4, p += 16) {
      uint8x16_t c = vld1q_u8(p);
      uint8x16_t l = vld1q_u8(p - 4);
      uint8x16_t u = vld1q_u8(p - stride);
      uint8x16_t d = vld1q_u8(p - stride - 4);
      uint8x16_t guess = choose(subtract_green(l), subtract_green(u), subtract_green(d));
      uint8x16_t errors[] = {vsubq_u8(subtract_green(c), guess),
                             subtract_green(vsubq_u8(c, choose(l, u, d))),
                             subtract_green(vsubq_u8(c, l)), subtract_green(vsubq_u8(c, u)),
                             subtract_green(vsubq_u8(c, vhaddq_u8(l, u)))};
      WRITE_UNROLL
      for (int i = 0; i < 5; i++) benefit[i] = tally(benefit[i], precision(errors[i]));
    }
  }
  static const int modes[] = {11, SELECT_RGB, 1, 2, 7};
  unsigned best = 0;
  int mode = 11;
  for (int i = 0; i < 5; i++) {
    unsigned score = vaddlvq_u16(benefit[i]);
    if (score > best) {
      best = score;
      mode = modes[i];
    }
  }
  return mode;
}

/* A one-bit code for zero would otherwise be paid at every opaque pixel.
 * Give tiles containing alpha residuals their own set of five codes. */
static void alpha_regions(const Layout *fmt, const uint32_t *p, int first, int last,
                          uint8_t *regions) {
  int w = fmt->pitch, block = 1 << fmt->tile_bits;
  for (int y = first; y < last; y += block) {
    for (int x = 0; x < w; x += block) {
      int end = qw_min(x + block, w);
      uint32x4_t seen = vdupq_n_u32(0);
      unsigned tail = 0;
      for (int j = y; j < qw_min(y + block, last); j++) {
        const uint32_t *row = p + j * w;
        if (end - x == 16) {
          const uint32_t *tile = row + x;
          uint32x4_t a = vorrq_u32(vld1q_u32(tile), vld1q_u32(tile + 4));
          uint32x4_t b = vorrq_u32(vld1q_u32(tile + 8), vld1q_u32(tile + 12));
          seen = vorrq_u32(seen, vorrq_u32(a, b));
        } else {
          for (int i = x; i < end; i++) tail |= row[i];
        }
      }
      regions[(y >> fmt->tile_bits) * fmt->columns + (x >> fmt->tile_bits)] =
          !!((tail | vmaxvq_u32(seen)) >> 24);
    }
  }
}

typedef struct {
  int count;
  int jobs;
  Strip *strips;
  int rows;
  int block;
  int height;
  int width;
  uint32_t *hist;
  int symbols;
  Command *events;
  const uint8_t *rgba;
  size_t stride;
  uint32_t *p;
  int split;
  const Layout *layout;
  uint8_t *regions;
  int mode;
#ifdef QUICKWEBP_X86_DISPATCH
  WritePixels *filter;
#endif
} FastWork;

static void fast_strips(void *opaque, size_t task) {
  const FastWork *ctx = opaque;
#ifdef QUICKWEBP_X86_DISPATCH
  WritePixels *filter_pixels = ctx->filter;
#endif
  for (int i = (int)task; i < ctx->count; i += ctx->jobs) {
    Strip *st = ctx->strips + i;
    int first = i * ctx->rows / ctx->count * ctx->block;
    int last = qw_min(ctx->height, (i + 1) * ctx->rows / ctx->count * ctx->block);
    st->start = first * ctx->width;
    st->end = last * ctx->width;
    st->hist = ctx->hist + i * ctx->symbols;
    st->begin = st->cursor = ctx->events + st->start / 3;
    st->mask =
        filter_pixels(ctx->rgba, ctx->width, ctx->stride, first, last, ctx->p, ctx->mode);
    if ((st->mask >> 24) && ctx->split) {
      alpha_regions(ctx->layout, ctx->p, first, last, ctx->regions);
      regional_counts(ctx->layout, st, ctx->p, 1, 1, 1);
    } else if (st->mask >> 24)
      tokenize(st, ctx->p, 1, 1);
    else if (st->mask & 0x00ff00ffu)
      tokenize(st, ctx->p, 1, 0);
    else
      tokenize(st, ctx->p, 0, 0);
  }
}

wll_status qw_vp8l_write(wll_mem *mem, int workers, int level, const uint8_t *rgba, int width,
                         int height, size_t stride, uint8_t **out, size_t *out_size) {
  uint32_t first_pixel = read_pixel(rgba);
  if (one_colour(rgba, width, height, stride, first_pixel)) {
    *out = solid(mem, width, height, first_pixel, 0, out_size);
    return *out ? WLL_OK : WLL_ERR_OUT_OF_MEMORY;
  }
  if (level != WLL_LEVEL_FAST) {
    int success = compact(mem, workers, level == WLL_LEVEL_HIGH, rgba, width, height, stride,
                          out, out_size);
    return success ? WLL_OK : WLL_ERR_OUT_OF_MEMORY;
  }
  int pixels = width * height;
  int bits = 4;
  int block = 1 << bits;
  int rows = (height + block - 1) >> bits, cols = (width + block - 1) >> bits;
  int count = qw_min(rows, qw_min(MAX_STRIPS, qw_max(1, pixels / 40000)));
  int split = pixels >= 32768;
  uint8_t *regions = split ? wll_mem_calloc(mem, (size_t)rows * cols, 1) : NULL;
  int symbols = split ? CACHE * 2 : CACHE;
  int mode = fast_mode(rgba, width, height, stride);
  Layout fmt = {.width = width,
                .height = height,
                .pitch = width,
                .green = mode == 11 ? 1 : 2,
                .predictor = mode == SELECT_RGB ? 11 : mode,
                .groups = 1,
                .tile_bits = bits,
                .columns = cols,
                .blocks = rows * cols,
                .regions = regions};
  int jobs = qw_workers(workers, count, 1);
  Strip *strips = wll_mem_calloc(mem, count, sizeof(Strip));
  uint32_t *hist = wll_mem_calloc(mem, (size_t)count * symbols, sizeof(*hist));
  uint32_t *p = wll_mem_alloc(mem, (size_t)pixels * sizeof(*p));
  Command *events = wll_mem_alloc(mem, (size_t)(pixels / 3 + count) * sizeof(*events));
  int ok = 0;
  if (!strips || !hist || !p || !events || (split && !regions)) goto done;
  FastWork work = {.count = count,
                   .jobs = jobs,
                   .strips = strips,
                   .rows = rows,
                   .block = block,
                   .height = height,
                   .width = width,
                   .hist = hist,
                   .symbols = symbols,
                   .events = events,
                   .rgba = rgba,
                   .stride = stride,
                   .p = p,
                   .split = split,
                   .layout = &fmt,
                   .regions = regions,
                   .mode = mode};
#ifdef QUICKWEBP_X86_DISPATCH
  work.filter = pixel_kernel();
#endif
  qw_parallel(jobs, &work, fast_strips);
  if (split) {
    for (int i = 0; i < count; i++)
      if (strips[i].mask >> 24) fmt.groups = 2;
  }
  ok = emit(mem, &fmt, p, strips, count, jobs, out, out_size);
done:
  wll_mem_free(mem, regions);
  wll_mem_free(mem, events);
  wll_mem_free(mem, p);
  wll_mem_free(mem, hist);
  wll_mem_free(mem, strips);
  return ok ? WLL_OK : WLL_ERR_OUT_OF_MEMORY;
}

#endif

#ifndef QUICKWEBP_NO_LOSSY
#include "write_mask.h"
#endif
#endif
