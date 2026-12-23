/* Copyright 2026 Anlatan Inc.
 * Parts derived from libwebp, Copyright (c) 2010, Google Inc. (see NOTICE).
 * Modified for QuickWebP.
 * SPDX-License-Identifier: Apache-2.0 AND BSD-3-Clause */

/* Lossless WebP (VP8L) decoder: all lossless features (the four
 * transforms, meta prefix codes, LZ77 copies and color caches), in simple
 * or extended (VP8X) files. VP8 stills are delegated to the lossy codec
 * when linked. Animated files are unsupported.
 *
 * The input is untrusted: every code is validated before its lookup table is
 * built, table sizes are computed before filling, and all copies and reads
 * are bounds checked. Reading past the end of the data is an error.
 */
#include <arm_neon.h>
#include <dispatch/dispatch.h>
#include <stdlib.h>
#include <string.h>

#include "internal.h"
#include "mem.h"
#include "timing.h"
#include "wll.h"
#ifdef QUICKWEBP_VP8
#include "lossy/codec.h"
#endif

#define NUM_LITERALS 256
#define NUM_LENGTH_CODES 24
#define NUM_DISTANCE_CODES 40
#define GREEN_ALPHABET (NUM_LITERALS + NUM_LENGTH_CODES)
#define MAX_CACHE_BITS 11
#define MAX_GREEN_ALPHABET (GREEN_ALPHABET + (1 << MAX_CACHE_BITS))
#define MAX_CODE_LENGTH 15
#define NUM_CODE_LENGTH_CODES 19
#define ARGB_BLACK 0xff000000u

enum { GREEN = 0, RED, BLUE, ALPHA, DIST, CODES_PER_GROUP };
enum {
  PREDICTOR_TRANSFORM = 0,
  CROSS_COLOR_TRANSFORM = 1,
  SUBTRACT_GREEN_TRANSFORM = 2,
  COLOR_INDEXING_TRANSFORM = 3
};

static const int kAlphabetSize[CODES_PER_GROUP] = {GREEN_ALPHABET, NUM_LITERALS,
                                                   NUM_LITERALS, NUM_LITERALS,
                                                   NUM_DISTANCE_CODES};

/* ------------------------------------------------------------------------ */
/* Bit reader (LSB first) */

/* buf and pos are not adjacent: GCC 13 otherwise packs them into one vector
 * register around the stores before calls, which puts vector moves on the
 * decoding loop's critical path. */
typedef struct {
  const uint8_t* data;
  size_t size;
  uint64_t buf; /* bits [0, nbits) are valid */
  int nbits;
  size_t pos; /* next byte to load; may pass size (zeros are loaded) */
} bitreader;

static inline uint64_t load64le(const uint8_t* p) {
  uint64_t v;
  memcpy(&v, p, 8);
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
  v = __builtin_bswap64(v);
#endif
  return v;
}

/* Makes at least 56 bits available. */
static inline void br_refill(bitreader* br) {
  if (br->pos + 8 <= br->size) {
    br->buf |= load64le(br->data + br->pos) << br->nbits;
    br->pos += (size_t)((63 - br->nbits) >> 3);
    br->nbits |= 56;
  } else {
    while (br->nbits <= 56) {
      const uint64_t byte = br->pos < br->size ? br->data[br->pos] : 0;
      br->buf |= byte << br->nbits;
      ++br->pos;
      br->nbits += 8;
    }
  }
}

/* The next n <= 32 bits; the caller makes sure they are available. */
static inline uint32_t br_peek(const bitreader* br, int n) {
  return (uint32_t)(br->buf & (((uint64_t)1 << n) - 1));
}

static inline void br_skip(bitreader* br, int n) {
  br->buf >>= n;
  br->nbits -= n;
}

static inline uint32_t br_take(bitreader* br, int n) {
  const uint32_t v = br_peek(br, n);
  br_skip(br, n);
  return v;
}

/* Reads n <= 32 bits, refilling as needed (for headers). */
static uint32_t br_read(bitreader* br, int n) {
  if (br->nbits < n) br_refill(br);
  return br_take(br, n);
}

/* Whether more bits were consumed than the data holds. */
static inline int br_overrun(const bitreader* br) {
  return (uint64_t)br->pos * 8 - (uint64_t)br->nbits > (uint64_t)br->size * 8;
}

/* ------------------------------------------------------------------------ */
/* Prefix code lookup tables
 *
 * A table starts with 1 << root_bits entries indexed by the next root_bits
 * bits. An entry either gives a symbol and the number of bits to consume, or
 * (sub != 0) points at a second-level table of 1 << sub entries, indexed by
 * the bits after the root bits, at offset `value` from the table start. */

typedef struct {
  uint16_t value;
  uint8_t bits;
  uint8_t sub;
} hentry;

typedef struct {
  uint32_t offset; /* into the decoder's entry array */
  uint8_t root_bits;
  uint8_t direct; /* Only literals, no secondary table. */
  uint8_t byte;   /* All 256 byte values with exactly 8 bits per code. */
} hcode;

typedef struct {
  hentry* entries;
  size_t size, cap;
  wll_mem* mem;
} htables;

static int htables_reserve(htables* t, size_t extra) {
  if (t->cap - t->size >= extra) return 1;
  size_t cap = t->cap ? t->cap : 4096;
  while (cap - t->size < extra) {
    if (cap > ((size_t)1 << 30)) return 0;
    cap *= 2;
  }
  hentry* e = (hentry*)wll_mem_resize(t->mem, t->entries,
                                       cap * sizeof(hentry));
  if (e == NULL) return 0;
  t->entries = e;
  t->cap = cap;
  return 1;
}

static inline uint32_t reverse_bits(uint32_t code, int len) {
  const uint32_t r = __builtin_bitreverse32(code) >> (32 - len);
  return r;
}

/* A symbol-length pair fits in sixteen bits. Only nonempty codes are
 * stored and the pairs are already ordered by symbol. The length and
 * prefix-space checks below still cover the entire alphabet. */
static int build_code(htables* t, const uint16_t* pairs, int num, int max_root,
                      hcode* out, unsigned* hist) {
  int count[MAX_CODE_LENGTH + 1] = {0};
  int max_len = 0;
  for (int i = 0; i < num; i++) {
    int len = pairs[i] & 15;
    ++count[len];
    if (hist && (pairs[i] >> 4) < NUM_LITERALS) hist[len]++;
    if (len > max_len) max_len = len;
  }
  if (num == 0) return 0;
  const int single = pairs[num - 1] >> 4;
  out->offset = (uint32_t)t->size;
  out->direct = single < 256 && max_len <= max_root;
  out->byte = count[8] == 256 && single == 255;
  if (num == 1) {
    if (!htables_reserve(t, 1)) return -1;
    t->entries[t->size++] = (hentry){(uint16_t)single, 0, 0};
    if (hist && single < NUM_LITERALS) {
      hist[0] = 1;
      hist[pairs[0] & 15] = 0;
    }
    out->root_bits = 0;
    return 1;
  }
  int left = 1;
  for (int l = 1; l <= MAX_CODE_LENGTH; ++l) {
    left = (left << 1) - count[l];
    if (left < 0) return 0;
  }
  if (left != 0) return 0;

  /* Codes with no secondary table are common on small images and
   * code-length alphabets. Assign canonical codes directly in symbol
   * order. Prefix validation above is identical for both paths. */
  if (max_len <= max_root) {
    const unsigned size = 1u << max_len;
    if (!htables_reserve(t, size)) return -1;
    unsigned next[MAX_CODE_LENGTH + 1] = {0};
    for (int k = 1; k <= max_len; ++k)
      next[k] = 2 * (next[k - 1] + count[k - 1]);
    hentry* base = t->entries + t->size;
    for (int i = 0; i < num; ++i) {
      const int s = pairs[i] >> 4;
      const int l = pairs[i] & 15;
      unsigned key = reverse_bits(next[l]++, l);
      for (unsigned j = key; j < size; j += 1u << l)
        base[j] = (hentry){(uint16_t)s, (uint8_t)l, 0};
    }
    out->root_bits = (uint8_t)max_len;
    t->size += size;
    return 1;
  }
  /* Symbols sorted by code length, then symbol: canonical code order. */
  uint16_t sorted[MAX_GREEN_ALPHABET];
  int start[MAX_CODE_LENGTH + 2];
  start[1] = 0;
  for (int l = 1; l <= MAX_CODE_LENGTH; ++l) start[l + 1] = start[l] + count[l];
  for (int i = 0; i < num; ++i) sorted[start[pairs[i] & 15]++] = pairs[i];

  const int root = max_len < max_root ? max_len : max_root;
  /* Sorted codes fill each incomplete root prefix in sequence. Consume
   * the counts in blocks, without replaying every symbol to size the table. */
  unsigned left_root = 1;
  for (int i = 1; i <= root; ++i) left_root = left_root * 2 - count[i];
  size_t total = (size_t)1 << root;
  int remain[MAX_CODE_LENGTH + 1];
  memcpy(remain, count, sizeof(remain));
  for (unsigned i = 0; i < left_root; ++i) {
    int need = 2, k = root + 1;
    while (k < max_len && need > remain[k]) {
      need = 2 * (need - remain[k]);
      remain[k++] = 0;
    }
    if (need > remain[k]) return 0;
    remain[k] -= need;
    total += (size_t)1 << (k - root);
  }
  /* Entries address second-level tables with 16 bits. */
  if (total > 0xffff) return 0;
  if (!htables_reserve(t, total)) return -1;
  hentry* tab = t->entries + t->size;
  out->root_bits = (uint8_t)root;

  /* Second pass: fill. */
  int remaining[MAX_CODE_LENGTH + 1];
  memcpy(remaining, count, sizeof(remaining));
  uint32_t code = 0;
  int prev_len = 0;
  uint32_t prefix = UINT32_MAX;
  size_t next_sub = (size_t)1 << root;
  size_t sub_offset = 0;
  int sub_bits = 0;
  for (int i = 0; i < num; ++i) {
    const int s = sorted[i] >> 4;
    const int l = sorted[i] & 15;
    code <<= (l - prev_len);
    prev_len = l;
    const uint32_t key = reverse_bits(code, l);
    if (l <= root) {
      for (uint32_t k = key; k < (1u << root); k += 1u << l) {
        tab[k] = (hentry){(uint16_t)s, (uint8_t)l, 0};
      }
    } else {
      const uint32_t p = code >> (l - root);
      if (p != prefix) {
        prefix = p;
        int sub = l - root, avail = 1 << sub;
        while (sub + root < max_len) {
          avail -= remaining[sub + root];
          if (avail <= 0) break;
          ++sub;
          avail <<= 1;
        }
        sub_offset = next_sub;
        sub_bits = sub;
        next_sub += (size_t)1 << sub;
        tab[key & ((1u << root) - 1)] =
            (hentry){(uint16_t)sub_offset, (uint8_t)root, (uint8_t)sub};
      }
      const int sl = l - root;
      if (sl > sub_bits) return 0; /* cannot happen for complete codes */
      for (uint32_t k = key >> root; k < (1u << sub_bits); k += 1u << sl) {
        tab[sub_offset + k] = (hentry){(uint16_t)s, (uint8_t)sl, 0};
      }
    }
    --remaining[l];
    ++code;
  }
  t->size += total;
  return 1;
}

/* ------------------------------------------------------------------------ */
/* Reading prefix codes */

static const uint8_t kCodeLengthOrder[NUM_CODE_LENGTH_CODES] = {
    17, 18, 0, 1, 2, 3, 4, 5, 16, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};

/* A simple Huffman code has at most two symbols. Build the sorted
 * one- or two-entry table directly instead of scanning a zero-filled
 * alphabet of up to 2328 symbols. */
static int read_simple(bitreader* br, htables* tab, int n, hcode* code,
                       unsigned* hist) {
  const int pair = (int)br_read(br, 1);
  const int width = br_read(br, 1) ? 8 : 1;
  int a = (int)br_read(br, width);
  int b = pair ? (int)br_read(br, 8) : a;
  if (br_overrun(br)) return 0;
  if (a > b) {
    int tmp = a;
    a = b;
    b = tmp;
  }
  if (a >= n) return 0;
  const int two = a != b && b < n;
  if (!htables_reserve(tab, 1 + two)) return -1;
  code->offset = (uint32_t)tab->size;
  code->direct = 1;
  code->byte = 0;
  code->root_bits = (uint8_t)two;
  tab->entries[tab->size++] = (hentry){(uint16_t)a, (uint8_t)two, 0};
  if (two) tab->entries[tab->size++] = (hentry){(uint16_t)b, 1, 0};
  if (hist) hist[two] = 1 + two;
  return 1;
}

/* Reads the code lengths of a prefix code for an alphabet of n symbols.
 * Returns 0 on invalid data. */
static int read_code_lengths(bitreader* br, htables* scratch, int n,
                             uint16_t* pairs, int* count) {
  int used = 0;
  uint8_t cl_len[NUM_CODE_LENGTH_CODES] = {0};
  const int num_codes = (int)br_read(br, 4) + 4;
  for (int i = 0; i < num_codes; ++i) {
    cl_len[kCodeLengthOrder[i]] = (uint8_t)br_read(br, 3);
  }
  scratch->size = 0;
  hcode cl;
  uint16_t cl_pairs[NUM_CODE_LENGTH_CODES];
  int nc = 0;
  for (int i = 0; i < NUM_CODE_LENGTH_CODES; ++i)
    if (cl_len[i]) cl_pairs[nc++] = (uint16_t)((i << 4) | cl_len[i]);
  const int r = build_code(scratch, cl_pairs, nc, 7, &cl, NULL);
  if (r <= 0) return r;
  const hentry* cl_tab = scratch->entries + cl.offset;

  int max_symbol = n;
  if (br_read(br, 1)) {
    const int bits = 2 + 2 * (int)br_read(br, 3);
    max_symbol = 2 + (int)br_read(br, bits);
    if (max_symbol > n) return 0;
  }
  int prev_len = 8;
  int s = 0;
  /* The code-length tree has maximum length seven. Together with
   * the longest repeat payload the next token needs at most 14 bits. */
  while (s < n) {
    if (max_symbol-- == 0) break;
    if (br->nbits < 14) br_refill(br);
    const hentry e = cl_tab[br_peek(br, cl.root_bits)];
    const int c = e.value;
    br_skip(br, e.bits);
    if (c < 16) {
      if (c) {
        prev_len = c;
        pairs[used++] = (uint16_t)((s << 4) | c);
      }
      ++s;
    } else {
      static const int kExtraBits[3] = {2, 3, 7};
      static const int kOffset[3] = {3, 3, 11};
      const int repeat = (int)br_take(br, kExtraBits[c - 16]) + kOffset[c - 16];
      if (s + repeat > n) return 0;
      if (c == 16)
        for (int i = 0; i < repeat; ++i)
          pairs[used++] = (uint16_t)(((s + i) << 4) | prev_len);
      s += repeat;
    }
  }
  *count = used;
  return !br_overrun(br);
}

/* ------------------------------------------------------------------------ */
/* Decoder state */

/* Pair tables decode green and red with one lookup of the next PAIR_BITS
 * bits. An entry holds the bits to consume (bits 0-5, so that the entry
 * itself can be a 64-bit shift count), flags, and green (12 bits) from bit
 * 8, with red from bit 16 for PAIR_RED, so that a literal's green and red
 * are in place. PAIR_GREEN: green fits; PAIR_LITERAL: green is a literal
 * (so its bits 16 and up are clear); PAIR_RED: red fits too; PAIR_CACHE:
 * green is a color cache code. Without PAIR_GREEN, green takes the normal
 * table. */
#define PAIR_BITS 13
#define MANY_PAIR_BITS 11 /* with many groups */
#define PAIR_LEN_MASK 63u
#define PAIR_GREEN (1u << 6)
#define PAIR_LITERAL (1u << 7)
#define PAIR_RED (1u << 24)
#define PAIR_CACHE (1u << 25)
/* In a non-literal entry, bit 30 marks a length and a complete
 * distance-one code. This bit also belongs to the blue byte of
 * fused literals, so test PAIR_LITERAL first. */
#define PAIR_REPEAT (1u << 30)
/* Groups covering fewer pixels decode without a pair table. */
#define PAIR_MIN_PIXELS 512

typedef struct {
  hcode codes[CODES_PER_GROUP];
  /* Set by finish_groups(). */
  const hentry* tab[CODES_PER_GROUP];
  uint32_t mask[CODES_PER_GROUP]; /* root table index masks */
  uint32_t* pair_tab;             /* or NULL */
  const uint32_t* aux;
  uint32_t pair_mask; /* pair table index mask */
  uint16_t rgb[PAIR_BITS + 1 - 8];
  int green_only;
  int alpha_trivial; /* alpha has a single symbol: alpha_bits */
  uint32_t alpha_bits;
} group;

typedef struct {
  int type;
  int width;      /* of the rows the inverse transform outputs */
  int bits;       /* tile size (predictor, cross color), or color
                     indexing's bundling (pixels per byte = 1 << bits) */
  int xsize;      /* sub-image width in tiles */
  uint32_t* data; /* sub-image, or the 256-entry color table */
} transform;

struct wll_decoder {
  int multi;
  dispatch_queue_t row_queue;
  int workers;
  size_t max_pixels;
  size_t max_input;
  wll_mem mem;
  htables tables;
  htables scratch;
  group* groups;
  size_t groups_cap;
  uint32_t* pairs; /* pair tables */
  size_t pairs_cap;
  uint32_t* rows; /* row buffers for the inverse transforms */
  size_t rows_cap;
  uint32_t cache[1 << MAX_CACHE_BITS]; /* color cache */
};

/* For a copy, code = distance << 12 | (length - 1). The largest
 * distance is 2^20 - 120, and a distance of zero is impossible.
 * Reserve distance zero for a color cache slot (at most 2047). */
typedef struct {
  uint32_t pos, code;
} match_item;
typedef struct {
  size_t cap, count;
  match_item* items;
} match_log;
/* An earlier deferred item may resolve to any color. A match whose
 * source starts after every such item is independent of the missing
 * prefix. Overlap is safe by the same induction as a normal LZ copy. */
static inline int local_match(const match_log* log, size_t pos, size_t dist) {
  if (pos < dist) return 0;
  if (!log->count) return 1;
  const match_item last = log->items[log->count - 1];
  const size_t end =
      last.pos + ((last.code >> 12) ? (last.code & 4095) + 1 : 1);
  return pos - dist >= end;
}
/* Color cache of the image stream. Fill lazily in raster order before
 * lookups, or record dependencies in a worker's private pending log. */
typedef struct {
  match_log* pending;
  uint32_t* table; /* NULL without a color cache */
  int shift;       /* 32 - cache bits */
  size_t cached;   /* pixels before this index are inserted */
} colorcache;

static inline void cache_catch_up(colorcache* cc, const uint32_t* data,
                                  size_t pos) {
  for (size_t i = cc->cached; i < pos; ++i) {
    cc->table[(0x1e35a7bdu * data[i]) >> cc->shift] = data[i];
  }
  cc->cached = pos;
}

typedef struct {
  wll_decoder* dec;
  bitreader br;
  int width, height;
  int xsize; /* width of the coded image (less with bundling) */
  transform transforms[4];
  int num_transforms;
  /* Main image prefix codes. */
  uint32_t* meta; /* group per tile, or NULL for one group */
  int meta_bits, meta_xsize;
  uint32_t* pixels; /* decoded main image, before inverse transforms */
  /* Output. */
  uint8_t* rgba;
  size_t stride;
  uint32_t* tmp;       /* one row */
  uint32_t* tmp2;      /* one row, for color indexing's output */
  uint32_t* pred_rows; /* two history rows and four working rows */
  dispatch_queue_t queue;
  int gray, may_repeat, top;
  enum { GENERAL, GREEN_BYTES, RGB_BYTES, RGBA_BYTES, SHORT_TREES } raw;
  int submitted, batch;
  int next_row; /* first row not yet written */
  colorcache cc;
} state;

/* Reads an image stream's color cache bits (0 for none); -1 if invalid. */
static int read_cache_bits(bitreader* br) {
  if (!br_read(br, 1)) return 0;
  const int bits = (int)br_read(br, 4);
  return bits >= 1 && bits <= MAX_CACHE_BITS ? bits : -1;
}

/* Starts an image stream's (empty) color cache of 1 << bits entries. */
static void cache_start(state* st, int bits) {
  st->cc.table = NULL;
  st->cc.cached = 0;
  if (bits == 0) return;
  st->cc.table = st->dec->cache;
  st->cc.shift = 32 - bits;
  memset(st->cc.table, 0, sizeof(uint32_t) << bits);
}

/* Reads the prefix code groups of an image stream with a color cache of
 * 1 << cache_bits entries (or none for 0) into dec->groups. With `used`
 * (tiles per group index), groups not used are validated but not kept.
 * Returns 1, 0 (invalid data) or -1 (out of memory). */
static int read_groups(state* st, int num_groups, const uint32_t* used,
                       int max_root, int cache_bits, int prepare) {
  wll_decoder* dec = st->dec;
  /* Each code takes at least 4 bits. */
  if ((uint64_t)num_groups * CODES_PER_GROUP * 4 >
      (uint64_t)(st->br.size + 8) * 8) {
    return 0;
  }
  if ((size_t)num_groups > dec->groups_cap) {
    group* g = (group*)wll_mem_resize(&dec->mem, dec->groups,
                                      (size_t)num_groups * sizeof(group));
    if (g == NULL) return -1;
    dec->groups = g;
    dec->groups_cap = (size_t)num_groups;
  }
  uint16_t pairs[MAX_GREEN_ALPHABET];
  for (int i = 0; i < num_groups; ++i) {
    const size_t mark = dec->tables.size;
    unsigned freq[3][16] = {0};
    for (int c = 0; c < CODES_PER_GROUP; ++c) {
      const int n = kAlphabetSize[c] +
                    (c == GREEN && cache_bits > 0 ? 1 << cache_bits : 0);
      hcode* out = &dec->groups[i].codes[c];
      unsigned* hist = prepare && c <= BLUE ? freq[c] : NULL;
      int r;
      if (br_read(&st->br, 1)) {
        r = read_simple(&st->br, &dec->tables, n, out, hist);
      } else {
        int count;
        r = read_code_lengths(&st->br, &dec->scratch, n, pairs, &count);
        if (r <= 0) return r;
        r = build_code(&dec->tables, pairs, count, max_root, out, hist);
      }
      if (r <= 0) return r;
    }
    if (used != NULL && !used[i])
      dec->tables.size = mark;
    else if (prepare && !dec->groups[i].codes[ALPHA].root_bits) {
      /* A code of length l occupies 2^(k-l) indices in a k-bit table.
       * Convolve the three length counts once to count complete RGB
       * entries exactly, without building a second copy of the table. */
      unsigned blue[PAIR_BITS + 1], rb[PAIR_BITS + 1];
      unsigned full = 0;
      for (int k = 0; k <= PAIR_BITS; ++k) {
        blue[k] = full = 2 * full + freq[BLUE][k];
        rb[k] = 0;
        for (int j = 0; j <= k; ++j) rb[k] += freq[RED][j] * blue[k - j];
      }
      for (int k = 8; k <= PAIR_BITS; ++k) {
        unsigned count = 0;
        for (int j = 0; j <= k; ++j) count += freq[GREEN][j] * rb[k - j];
        dec->groups[i].rgb[k - 8] = (uint16_t)count;
      }
    }
  }
  return 1;
}

/* Decodes a symbol from the low bits of `bits` (zero beyond what is known);
 * *len receives its code length. */
static int peek_symbol(const hentry* tab, int root_bits, uint32_t bits,
                       int* len) {
  const hentry e = tab[bits & ((1u << root_bits) - 1)];
  if (e.sub) {
    const hentry e2 =
        tab[e.value + ((bits >> root_bits) & ((1u << e.sub) - 1))];
    *len = root_bits + e2.bits;
    return e2.value;
  }
  *len = e.bits;
  return e.value;
}

static inline unsigned prefix_extra(unsigned sym) {
  return sym < 4 ? 0 : (sym >> 1) - 1;
}
static inline uint32_t expand_prefix(unsigned sym, uint32_t bits) {
  if (sym < 4) return sym + 1;
  const unsigned extra = prefix_extra(sym);
  return ((2 + (sym & 1)) << extra) + (bits & ((1u << extra) - 1)) + 1;
}

/* Fills a pair table indexed by `bits` <= PAIR_BITS bits. */
static void build_pairs(const group* g, uint32_t* pairs, int bits) {
  /* The measured break-even point is near half the table on Apple
   * Silicon. The remaining entries still decode green, or green+red. */
  const int fuse = g->alpha_trivial && g->rgb[bits - 8] >= (10u << bits) / 16;
  for (uint32_t idx = 0; idx < (1u << bits); ++idx) {
    int gl, rl;
    const int green =
        peek_symbol(g->tab[GREEN], g->codes[GREEN].root_bits, idx, &gl);
    uint32_t e = 0;
    /* A decoded length within `bits` only used known bits. */
    if (gl <= bits) {
      e = (uint32_t)green << 8 | (uint32_t)gl | PAIR_GREEN;
      if (green >= GREEN_ALPHABET) e |= PAIR_CACHE;
      if (green >= NUM_LITERALS && green < GREEN_ALPHABET) {
        /* Plane code 2 is the previous pixel at every image width. */
        const unsigned code = green - NUM_LITERALS;
        const unsigned skip = gl + prefix_extra(code);
        if (skip <= (unsigned)bits) {
          int dl = 0;
          const unsigned d = peek_symbol(g->tab[DIST], g->codes[DIST].root_bits,
                                         idx >> skip, &dl);
          if (d == 1 && skip + dl <= (unsigned)bits) {
            unsigned len = expand_prefix(code, idx >> gl);
            e = PAIR_REPEAT | ((len - 1) << 8) | (skip + dl);
          }
        }
      }

      if (green < NUM_LITERALS) {
        e |= PAIR_LITERAL;
        const int red =
            peek_symbol(g->tab[RED], g->codes[RED].root_bits, idx >> gl, &rl);
        if (gl + rl <= bits) {
          e = (uint32_t)red << 16 | (uint32_t)green << 8 | (uint32_t)(gl + rl) |
              PAIR_GREEN | PAIR_LITERAL | PAIR_RED;
        }
      }
    }
    if (fuse && (e & PAIR_RED)) {
      const int consumed = (int)(e & PAIR_LEN_MASK);
      int bl;
      const int blue = peek_symbol(g->tab[BLUE], g->codes[BLUE].root_bits,
                                   idx >> consumed, &bl);
      if (consumed + bl <= bits) {
        // A literal without PAIR_GREEN carries all three color channels.
        e = (e & 0x00ffff00u) | ((uint32_t)blue << 24) | PAIR_LITERAL |
            (uint32_t)(consumed + bl);
      }
    }
    pairs[idx] = e;
  }
}

/* A green-only group has constant values for R, B, A. When they fit,
 * resolve two literals or a complete short match with a single lookup.
 * Keep the first literal length separately to stop at tile boundaries. */
enum { GREEN_PAIR = 64, GREEN_LITERAL = 128 };
#define GREEN_MATCH (1u << 31)

static void build_green(const group* g, uint32_t* table, int bits) {
  const hentry* base = g->tab[GREEN];
  const int root = g->codes[GREEN].root_bits;
  for (uint32_t i = 0; i < (1u << bits); ++i) {
    int l0, l1;
    const int first = peek_symbol(base, root, i, &l0);
    uint32_t entry = 0;
    if (l0 <= bits) {
      if (first < NUM_LITERALS) {
        const int second = peek_symbol(base, root, i >> l0, &l1);
        entry = ((uint32_t)first << 8) | (uint32_t)l0 << 24 | GREEN_LITERAL |
                (uint32_t)l0;
        if (second < NUM_LITERALS && l1 + l0 <= bits)
          entry += ((uint32_t)second << 16) | GREEN_PAIR | (uint32_t)l1;
      } else {
        entry = (uint32_t)first << 8 | PAIR_GREEN | (uint32_t)l0;
        if (first >= GREEN_ALPHABET) {
          entry |= PAIR_CACHE;
        } else {
          const unsigned code = first - NUM_LITERALS;
          const unsigned after_len = l0 + prefix_extra(code);
          if (after_len <= (unsigned)bits) {
            const unsigned d = peek_symbol(
                g->tab[DIST], g->codes[DIST].root_bits, i >> after_len, &l1);
            const unsigned used = after_len + l1 + prefix_extra(d);
            if (used <= (unsigned)bits) {
              const uint32_t distance = expand_prefix(d, i >> (after_len + l1));
              const uint32_t length = expand_prefix(code, i >> l0);
              if (distance < 2048)
                entry =
                    GREEN_MATCH | (distance << 20) | ((length - 1) << 8) | used;
            }
          }
        }
      }
    }
    table[i] = entry;
  }
}

static int single_literal(const group* g, uint32_t* value) {
  if (!g->green_only || g->mask[GREEN] ||
      g->tab[GREEN][0].value >= NUM_LITERALS)
    return 0;
  *value = g->alpha_bits | ((uint32_t)g->tab[RED][0].value << 16) |
           ((uint32_t)g->tab[GREEN][0].value << 8) | g->tab[BLUE][0].value;
  return 1;
}

static uint32_t to_rgba(uint32_t v) {
  return (v & 0xff00ff00u) | (v & 255) << 16 | ((v >> 16) & 255);
}

static void fill_color(uint8_t* dst, size_t n, uint32_t color) {
  for (size_t i = 0; i < n; ++i) memcpy(dst + 4 * i, &color, 4);
}

/* For alternating constant-alpha groups, the second lookup resolves either
 * Red + Blue or just Blue. Entries pack consumed bits in 0..5, blue in
 * 8..15 and red in 16..23. Bit 7 means use the ordinary symbol reader.
 * PAIR_RED in the first entry selects the upper half of this table. */
#define AUX_BITS 8
#define AUX_SIZE (1u << AUX_BITS)
static void build_aux(group* g, uint32_t* table) {
  g->aux = table;
  for (unsigned i = 0; i < AUX_SIZE; ++i) {
    int r, b, d;
    unsigned red = peek_symbol(g->tab[RED], g->codes[RED].root_bits, i, &r);
    unsigned blue =
        peek_symbol(g->tab[BLUE], g->codes[BLUE].root_bits, i >> r, &b);
    unsigned last = peek_symbol(g->tab[BLUE], g->codes[BLUE].root_bits, i, &d);
    table[i] = r + b <= AUX_BITS ? (red << 16) | (blue << 8) | (r + b) : 0x80;
    table[i + AUX_SIZE] = d <= AUX_BITS ? (last << 8) | d : 0x80;
  }
}
/* For variable alpha, finish blue and alpha together after the
 * green/red lookup. A miss (bit 7) consumes no bits. */
#define BA_BITS 10
#define BA_SIZE (1u << BA_BITS)
static void build_ba(group* g, uint32_t* table) {
  g->aux = table;
  for (unsigned i = 0; i < BA_SIZE; ++i) {
    int b, a;
    unsigned blue = peek_symbol(g->tab[BLUE], g->codes[BLUE].root_bits, i, &b);
    unsigned alpha =
        peek_symbol(g->tab[ALPHA], g->codes[ALPHA].root_bits, i >> b, &a);
    table[i] = b + a <= BA_BITS ? (alpha << 24) | (blue << 8) | (b + a) : 128;
  }
}
/* Prepares groups [0, num_groups) for decoding: table pointers, trivial
 * alpha, and pair tables of pair_bits for groups of at least
 * PAIR_MIN_PIXELS pixels (`pixels` per group, or NULL for none). Groups
 * without pixels have no tables (read_groups() dropped them) and are left
 * out. Returns 0 when out of memory. */
static int finish_groups(wll_decoder* dec, int num_groups,
                         const uint64_t* pixels, int pair_bits) {
  size_t need = 0;
  const int skip = pair_bits == 0;
  /* Each auxiliary table is at most 4 KiB. Bound their combined size
   * to 16 MiB even when the stream has many different groups. */
  dec->multi = num_groups > 1 && num_groups <= 4096 && pixels != NULL;
  for (int j = 0; dec->multi && j < num_groups; j++) {
    const hcode* c = dec->groups[j].codes;
    if (pixels[j] &&
        ((!c[RED].root_bits && !c[BLUE].root_bits) || c[ALPHA].root_bits))
      dec->multi = 0;
  }

  for (int i = 0; i < num_groups; ++i) {
    dec->groups[i].pair_mask = 0;
    if (skip || !pixels || pixels[i] < PAIR_MIN_PIXELS ||
        (num_groups > 4096 && dec->groups[i].codes[ALPHA].root_bits))
      continue;
    int bits = pair_bits;
    while (bits > 8 && pixels[i] < (4u << bits)) --bits;
    if (pixels[i] >= (1u << 17)) bits = PAIR_BITS;
    /* Adjacent tiles switch alphabets. Limit the combined footprint
     * of the frequently accessed tables as the group count grows. */
    if (dec->multi) {
      const int target = num_groups <= 4 ? 12 : (num_groups <= 8 ? 11 : 10);
      if (bits > target) bits = target;
    }
    dec->groups[i].pair_mask = (1u << bits) - 1;
    need += (size_t)1 << bits;
    if (dec->multi)
      need += AUX_SIZE * 2;
    else if (dec->groups[i].codes[ALPHA].root_bits)
      need += BA_SIZE;
  }
  if (need > dec->pairs_cap) {
    uint32_t* pairs = (uint32_t*)wll_mem_resize(
        &dec->mem, dec->pairs, need * sizeof(uint32_t));
    if (!pairs) return 0;
    dec->pairs = pairs;
    dec->pairs_cap = need;
  }
  size_t next = 0;
  for (int i = 0; i < num_groups; ++i) {
    group* g = &dec->groups[i];
    if (pixels != NULL && pixels[i] == 0) {
      memset(g, 0, sizeof(*g));
      continue;
    }
    for (int c = 0; c < CODES_PER_GROUP; ++c) {
      g->tab[c] = dec->tables.entries + g->codes[c].offset;
      g->mask[c] = (1u << g->codes[c].root_bits) - 1;
    }
    g->alpha_trivial = g->codes[ALPHA].root_bits == 0;
    g->alpha_bits = (uint32_t)g->tab[ALPHA][0].value << 24;
    g->green_only = g->alpha_trivial && !g->mask[RED] && !g->mask[BLUE];
    g->pair_tab = NULL;

    uint32_t fixed;
    if (g->pair_mask && !single_literal(g, &fixed)) {
      g->pair_tab = dec->pairs + next;
      next += g->pair_mask + 1;
      if (dec->multi)
        next += AUX_SIZE * 2;
      else if (!g->alpha_trivial)
        next += BA_SIZE;
    } else {
      g->pair_mask = 0;
    }
  }
  /* The offsets above give each group a disjoint table. There is
   * no shared builder state, and all tables finish before decoding. */
  if (!next) return 1;
  int jobs = dec->workers < num_groups ? dec->workers : num_groups;
  if (jobs > 6) jobs = 6;
  if (next < 4096) jobs = 1;
  void (^construct)(size_t) = ^(size_t first) {
    for (int i = (int)first; i < num_groups; i += jobs) {
      group* g = &dec->groups[i];
      if (!g->pair_tab) continue;
      uint32_t* table = g->pair_tab;
      const int bits = __builtin_ctz(g->pair_mask + 1);
      if (g->green_only)
        build_green(g, table, bits);
      else
        build_pairs(g, table, bits);
      table += g->pair_mask + 1;
      if (dec->multi)
        build_aux(g, table);
      else if (!g->alpha_trivial)
        build_ba(g, table);
    }
  };
  if (jobs > 1)
    dispatch_apply(jobs, dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0),
                   construct);
  else
    construct(0);
  return 1;
}

static inline uint32_t prefix_value(bitreader* br, int sym) {
  if (sym < 4) return (uint32_t)sym + 1;
  const int extra = (sym - 2) >> 1;
  const uint32_t offset = (uint32_t)(2 + (sym & 1)) << extra;
  return offset + br_take(br, extra) + 1;
}

static const uint8_t kCodeToPlane[120] = {
    0x18, 0x07, 0x17, 0x19, 0x28, 0x06, 0x27, 0x29, 0x16, 0x1a, 0x26, 0x2a,
    0x38, 0x05, 0x37, 0x39, 0x15, 0x1b, 0x36, 0x3a, 0x25, 0x2b, 0x48, 0x04,
    0x47, 0x49, 0x14, 0x1c, 0x35, 0x3b, 0x46, 0x4a, 0x24, 0x2c, 0x58, 0x45,
    0x4b, 0x34, 0x3c, 0x03, 0x57, 0x59, 0x13, 0x1d, 0x56, 0x5a, 0x23, 0x2d,
    0x44, 0x4c, 0x55, 0x5b, 0x33, 0x3d, 0x68, 0x02, 0x67, 0x69, 0x12, 0x1e,
    0x66, 0x6a, 0x22, 0x2e, 0x54, 0x5c, 0x43, 0x4d, 0x65, 0x6b, 0x32, 0x3e,
    0x78, 0x01, 0x77, 0x79, 0x53, 0x5d, 0x11, 0x1f, 0x64, 0x6c, 0x42, 0x4e,
    0x76, 0x7a, 0x21, 0x2f, 0x75, 0x7b, 0x31, 0x3f, 0x63, 0x6d, 0x52, 0x5e,
    0x00, 0x74, 0x7c, 0x41, 0x4f, 0x10, 0x20, 0x62, 0x6e, 0x30, 0x73, 0x7d,
    0x51, 0x5f, 0x40, 0x72, 0x7e, 0x61, 0x6f, 0x50, 0x71, 0x7f, 0x60, 0x70};

static inline size_t plane_code_to_distance(int xsize, uint32_t code) {
  if (code > 120) return code - 120;
  const int dist_code = kCodeToPlane[code - 1];
  const int yoffset = dist_code >> 4;
  const int xoffset = 8 - (dist_code & 0xf);
  const long dist = (long)yoffset * xsize + xoffset;
  return dist >= 1 ? (size_t)dist : 1;
}

static void process_rows(state* st, int end_row);

/* read_symbol with the root mask precomputed. */
static inline int read_sym(const hentry* tab, uint32_t mask, int root_bits,
                           bitreader* br) {
  hentry e = tab[br->buf & mask];
  if (e.sub) {
    br_skip(br, root_bits);
    e = tab[e.value + br_peek(br, e.sub)];
  }
  br_skip(br, e.bits);
  return e.value;
}

/* LZ77 copy of `length` pixels to dst from dist pixels back (dist >= 1),
 * pixel by pixel in effect: the source may overlap the destination. */
static inline void copy_pixels(uint32_t* dst, size_t dist, size_t length) {
  const uint32_t* src = dst - dist;
  if (length == 1) {
    dst[0] = src[0];
    return;
  }
  if (dist == 1) {
    const uint32_t v = src[0];
    for (size_t i = 0; i < length; ++i) dst[i] = v;
    return;
  }
  if (dist >= length) {
    if (length <= 4) {
      memcpy(dst, src, 8);
      memcpy(dst + length - 2, src + length - 2, 8);
    } else if (length <= 8) {
      memcpy(dst, src, 16);
      memcpy(dst + length - 4, src + length - 4, 16);
    } else {
      memcpy(dst, src, length * 4);
    }
    return;
  }
  while (length > dist) {
    memcpy(dst, src, dist * 4);
    dst += dist;
    length -= dist;
    dist *= 2;
  }
  memcpy(dst, src, length * 4);
}

/* Decodes one literal or copy at data[*pos] with group g's tables. `e` is
 * the pair table entry for the next bits (0 without a pair table), not one
 * with PAIR_LITERAL; if it has PAIR_GREEN, green was decoded but its bits
 * are not consumed yet. Returns 0 on invalid data. */
static inline __attribute__((always_inline)) int decode_item_impl(
    const group* g, uint32_t e, bitreader* br, uint32_t* data, size_t* pos,
    size_t n, int xsize, colorcache* cc) {
  br_refill(br);
  int green;
  if (e & PAIR_GREEN) {
    green = (int)((e >> 8) & 0xfff);
    br_skip(br, (int)(e & PAIR_LEN_MASK));
  } else {
    green =
        read_sym(g->tab[GREEN], g->mask[GREEN], g->codes[GREEN].root_bits, br);
  }
  if (green < NUM_LITERALS) {
    const int red =
        read_sym(g->tab[RED], g->mask[RED], g->codes[RED].root_bits, br);
    br_refill(br);
    const int blue =
        read_sym(g->tab[BLUE], g->mask[BLUE], g->codes[BLUE].root_bits, br);
    const uint32_t alpha =
        g->alpha_trivial ? g->alpha_bits
                         : (uint32_t)read_sym(g->tab[ALPHA], g->mask[ALPHA],
                                              g->codes[ALPHA].root_bits, br)
                               << 24;
    data[(*pos)++] =
        alpha | (uint32_t)red << 16 | (uint32_t)green << 8 | (uint32_t)blue;
    return 1;
  }
  if (green >= GREEN_ALPHABET) {
    if (cc->pending) {
      match_log* log = cc->pending;
      if (log->count >= log->cap) return 0;
      log->items[log->count++] =
          (match_item){(uint32_t)(*pos)++, (uint32_t)(green - GREEN_ALPHABET)};
      return 1;
    }
    /* Color cache codes only exist with a cache, within its size. */
    if (cc->table == NULL) return 0;
    cache_catch_up(cc, data, *pos);
    data[(*pos)++] = cc->table[green - GREEN_ALPHABET];
    return 1;
  }
  const size_t length = prefix_value(br, green - NUM_LITERALS);
  br_refill(br);
  const int dist_sym =
      read_sym(g->tab[DIST], g->mask[DIST], g->codes[DIST].root_bits, br);
  const size_t dist = plane_code_to_distance(xsize, prefix_value(br, dist_sym));
  const size_t p = *pos;
  if (length > n - p) return 0;
  if (cc->pending && !local_match(cc->pending, p, dist)) {
    match_log* log = cc->pending;
    if (log->count >= log->cap) return 0;
    log->items[log->count++] =
        (match_item){(uint32_t)p, (uint32_t)((dist << 12) | (length - 1))};
    *pos = p + length;
    return 1;
  }
  if (dist > p) return 0;
  copy_pixels(data + p, dist, length);
  *pos = p + length;
  return 1;
}

typedef int (*decode_item_fn)(const group*, uint32_t, bitreader*, uint32_t*,
                              size_t*, size_t, int, colorcache*);

static __attribute__((noinline)) int decode_item(const group* g, uint32_t e,
                                                 bitreader* br, uint32_t* data,
                                                 size_t* pos, size_t n,
                                                 int xsize, colorcache* cc) {
  return decode_item_impl(g, e, br, data, pos, n, xsize, cc);
}

/* Decodes data[*pos, end) in a group with a pair table. Literals whose
 * green the pair table decodes (and with_cache, color cache codes) take
 * this loop, with the bit reader in local variables; other items go through
 * `item`. with_alpha: alpha is not constant. With a color cache
 * (with_cache), pixels are inserted as they are decoded. Returns 0 on
 * invalid data. */
static inline __attribute__((always_inline)) int fast_run(
    const group* g, bitreader* br_out, uint32_t* data, size_t* pos_out,
    size_t end, size_t n, int xsize, colorcache* cc, decode_item_fn item,
    const int with_cache, const int with_alpha, size_t in_limit) {
  const uint32_t* pair_tab = g->pair_tab;
  const uint32_t pair_mask = g->pair_mask;
  const hentry *red_tab = g->tab[RED], *blue_tab = g->tab[BLUE];
  const hentry* alpha_tab = g->tab[ALPHA];
  const uint32_t red_mask = g->mask[RED], blue_mask = g->mask[BLUE];
  const uint32_t alpha_mask = g->mask[ALPHA];
  const int red_root = g->codes[RED].root_bits;
  const int blue_root = g->codes[BLUE].root_bits;
  const int alpha_root = g->codes[ALPHA].root_bits;
  const uint32_t alpha_bits = g->alpha_bits;
  uint32_t* cache = cc->table;
  const int cache_shift = cc->shift;
  bitreader br = *br_out;
  const uint8_t* in = br.data;
  const size_t in_fast_end = br.size >= 8 ? br.size - 8 : 0;
  uint64_t buf = br.buf;
  int nbits = br.nbits;
  size_t in_pos = br.pos;
  size_t pos = *pos_out;
  if (with_cache) cache_catch_up(cc, data, pos);
#define REFILL()                                       \
  do {                                                 \
    if (in_pos <= in_fast_end && br.size >= 8) {       \
      buf |= load64le(in + in_pos) << nbits;           \
      in_pos += (size_t)((63 - nbits) >> 3);           \
      nbits |= 56;                                     \
    } else {                                           \
      br.buf = buf, br.nbits = nbits, br.pos = in_pos; \
      br_refill(&br);                                  \
      buf = br.buf, nbits = br.nbits, in_pos = br.pos; \
    }                                                  \
  } while (0)
#define CACHE_INSERT(px) \
  if (with_cache) cache[(0x1e35a7bdu * (px)) >> cache_shift] = (px)
  /* At the top of the loop at least PAIR_BITS bits are buffered: since the
   * last refill to 56 or more bits, at most PAIR_BITS + 2 * 15 were
   * consumed. So the pair lookup goes first and the refill, off the
   * critical path, after. */
  REFILL();
  while (pos < end && in_pos < in_limit) {
    const uint32_t e = pair_tab[buf & pair_mask];
    REFILL();
    if (e & PAIR_LITERAL) {
      const int len = (int)(e & PAIR_LEN_MASK);
      buf >>= len;
      nbits -= len;
      if (!with_alpha && !(e & PAIR_GREEN)) {
        const uint32_t px = alpha_bits | (e & 0x00ffff00u) | (e >> 24);
        data[pos++] = px;
        CACHE_INSERT(px);
        continue;
      }
      uint32_t green_red = e & 0x00ffff00u;
      if (!(e & PAIR_RED)) {
        hentry r = red_tab[buf & red_mask];
        if (r.sub) {
          buf >>= red_root;
          nbits -= red_root;
          r = red_tab[r.value + (buf & ((1u << r.sub) - 1))];
        }
        buf >>= r.bits;
        nbits -= r.bits;
        green_red |= (uint32_t)r.value << 16;
        REFILL(); /* for blue */
      }
      if (with_alpha) {
        const unsigned ba = g->aux[buf & (BA_SIZE - 1)];
        if (!(ba & 192)) {
          buf >>= ba & 63;
          nbits -= ba & 63;
          const uint32_t px =
              green_red | (ba & 0xff000000u) | ((ba >> 8) & 255);
          data[pos++] = px;
          CACHE_INSERT(px);
          continue;
        }
      }
      /* After a pair, blue fits the bits left from the first refill. */
      hentry b = blue_tab[buf & blue_mask];
      if (b.sub) {
        buf >>= blue_root;
        nbits -= blue_root;
        b = blue_tab[b.value + (buf & ((1u << b.sub) - 1))];
      }
      buf >>= b.bits;
      nbits -= b.bits;
      uint32_t alpha = alpha_bits;
      if (with_alpha) {
        /* Pair, blue and alpha take at most 43 of the refilled bits. */
        hentry a = alpha_tab[buf & alpha_mask];
        if (a.sub) {
          buf >>= alpha_root;
          nbits -= alpha_root;
          a = alpha_tab[a.value + (buf & ((1u << a.sub) - 1))];
        }
        buf >>= a.bits;
        nbits -= a.bits;
        alpha = (uint32_t)a.value << 24;
      }
      const uint32_t px = alpha | green_red | b.value;
      data[pos++] = px;
      CACHE_INSERT(px);
    } else if (e & PAIR_REPEAT) {
      size_t len = ((e >> 8) & 4095) + 1;
      if (len > n - pos) return 0;
      buf >>= e & 63;
      nbits -= e & 63;
      /* Repeating the previous pixel leaves the decoder cache unchanged. */
      if (cc->pending && !local_match(cc->pending, pos, 1)) {
        match_log* log = cc->pending;
        if (log->count >= log->cap) return 0;
        log->items[log->count++] =
            (match_item){(uint32_t)pos, 4096u | (uint32_t)(len - 1)};
      } else {
        if (!pos) return 0;
        const uint32_t v = data[pos - 1];
        for (size_t j = 0; j < len; ++j) data[pos + j] = v;
      }
      pos += len;
    } else if (with_cache && (e & PAIR_CACHE)) {
      const int len = (int)(e & PAIR_LEN_MASK);
      buf >>= len;
      nbits -= len;
      const uint32_t px = cache[((e >> 8) & 0xfff) - GREEN_ALPHABET];
      data[pos++] = px;
      CACHE_INSERT(px);
    } else {
      br.buf = buf, br.nbits = nbits, br.pos = in_pos;
      if (with_cache) cc->cached = pos;
      if (!item(g, e, &br, data, &pos, n, xsize, cc)) return 0;
      if (with_cache) cache_catch_up(cc, data, pos);
      buf = br.buf, nbits = br.nbits, in_pos = br.pos;
      REFILL();
    }
  }
#undef REFILL
#undef CACHE_INSERT
  if (with_cache) cc->cached = pos;
  br.buf = buf, br.nbits = nbits, br.pos = in_pos;
  *br_out = br;
  *pos_out = pos;
  return 1;
}

/* A store beyond a one-literal result is inside this run and will be
 * overwritten before use. A copy reads only completed earlier pixels. */
static __attribute__((noinline)) int green_run(const group* g, bitreader* br,
                                               uint32_t* data, size_t* pos,
                                               size_t end, size_t n, int xsize,
                                               colorcache* cc, size_t until) {
  const uint32_t fixed = g->alpha_bits |
                         ((uint32_t)g->tab[RED][0].value << 16) |
                         g->tab[BLUE][0].value;
  const uint32_t* table = g->pair_tab;
  const uint32_t mask = g->pair_mask;
  bitreader b = *br;
  size_t p = *pos;
  br_refill(&b);
  while (p < end && b.pos < until) {
    const uint32_t e = table[b.buf & mask];
    br_refill(&b);
    if (e & GREEN_LITERAL) {
      const uint32_t a = fixed | (e & 0x0000ff00);
      if (p + 1 < end) {
        const uint32_t z = fixed | ((e >> 8) & 0x0000ff00);
        const uint64_t both = a | ((uint64_t)z << 32);
        memcpy(data + p, &both, sizeof(both));
        br_skip(&b, (int)(e & 63));
        p += 1 + ((e >> 6) & 1);
      } else {
        br_skip(&b, (int)(e >> 24));
        data[p++] = a;
      }
    } else if (e & GREEN_MATCH) {
      const uint32_t length = ((e >> 8) & 4095) + 1;
      const uint32_t code = (e >> 20) & 2047;
      const size_t dist = plane_code_to_distance(xsize, code);
      if (length > n - p) return 0;
      if (cc->pending && !local_match(cc->pending, p, dist)) {
        match_log* log = cc->pending;
        if (log->count >= log->cap) return 0;
        log->items[log->count++] =
            (match_item){(uint32_t)p, (uint32_t)((dist << 12) | (length - 1))};
        br_skip(&b, (int)(e & 63));
        p += length;
        continue;
      }
      if (dist > p) return 0;
      br_skip(&b, (int)(e & 63));
      copy_pixels(data + p, dist, length);
      p += length;
    } else if (e & PAIR_CACHE) {
      if (cc->pending) {
        match_log* log = cc->pending;
        if (log->count >= log->cap) return 0;
        br_skip(&b, (int)(e & 63));
        log->items[log->count++] =
            (match_item){(uint32_t)p++, ((e >> 8) & 4095) - GREEN_ALPHABET};
        continue;
      }
      if (!cc->table) return 0;
      br_skip(&b, (int)(e & 63));
      cache_catch_up(cc, data, p);
      data[p++] = cc->table[((e >> 8) & 4095) - GREEN_ALPHABET];
    } else {
      if (!decode_item_impl(g, e, &b, data, &p, n, xsize, cc)) return 0;
      br_refill(&b);
    }
  }
  *pos = p;
  *br = b;
  return 1;
}

/* The shared serial queue belongs to the calling decoder. Publish only
 * complete residual rows. A 48-row handoff amortizes dispatch overhead
 * on long scans, with smaller batches for wide, short images. */
static inline void publish_rows(state* st, int row, int height) {
  if (!st->queue) {
    if (row - st->next_row >= 24) process_rows(st, row);
  } else if (row - st->submitted >= st->batch || row == height) {
    st->submitted = row;
    dispatch_async(st->queue, ^{
      process_rows(st, row);
    });
  }
}

/* One reader for the many short, alternating prefix-code runs common
 * after higher-effort encoding. */
static __attribute__((noinline)) int multi_run(state* st, uint32_t* data, int w,
                                               int h, int with_cache) {
  bitreader b = st->br;
  colorcache* cc = &st->cc;
  uint32_t* cache = cc->table;
  const int shift = cc->shift;
  const size_t n = (size_t)w * h;
  size_t p = 0;
  const int bits = st->meta_bits;
  const int tiles = st->meta_xsize;
  const group* groups = st->dec->groups;
  br_refill(&b);
  for (int y = 0; y < h; ++y) {
    const uint32_t* ids = st->meta + (size_t)(y >> bits) * tiles;
    const size_t start = (size_t)y * w;
    const size_t finish = start + w;
    while (p < finish) {
      int tile = (int)(p - start) >> bits;
      const uint32_t id = ids[tile];
      const group* g = groups + id;
      while (++tile < tiles && ids[tile] == id) {
      }
      const size_t end = tile == tiles ? finish : start + (tile << bits);
      const uint32_t* table = g->pair_tab;
      const uint32_t mask = g->pair_mask;
      const hentry* blue = g->tab[BLUE];
      const uint32_t blue_mask = g->mask[BLUE];
      const uint32_t alpha = g->alpha_bits;
      if (table) {
        while (p < end) {
          uint32_t e = table[b.buf & mask];
          br_refill(&b);
          if (__builtin_expect(e == 0, 0)) {
            const unsigned v = read_sym(g->tab[GREEN], g->mask[GREEN],
                                        g->codes[GREEN].root_bits, &b);
            /* A 15-bit green followed by two 15-bit channels could leave
             * fewer than PAIR_BITS bits for the next iteration. */
            if (v < NUM_LITERALS) br_refill(&b);
            e = PAIR_GREEN | (v << 8) |
                (v < NUM_LITERALS      ? PAIR_LITERAL
                 : v >= GREEN_ALPHABET ? PAIR_CACHE
                                       : 0);
          }
          uint32_t px;
          if (__builtin_expect(!!(e & PAIR_LITERAL), 1)) {
            br_skip(&b, e & 63);
            if (!(e & PAIR_GREEN)) {
              px = alpha | (e & 0x00ffff00u) | (e >> 24);
            } else {
              const unsigned last =
                  g->aux[((e >> 24) << AUX_BITS) | (b.buf & (AUX_SIZE - 1))];
              if (!(last & 0x80)) {
                br_skip(&b, last & 63);
                px = alpha | (e & 0x00ffff00u) | (last & 0x00ff0000u) |
                     ((last >> 8) & 255);
              } else {
                uint32_t argb = e & 0x00ffff00u;
                if (!(e & PAIR_RED)) {
                  argb |= (uint32_t)read_sym(g->tab[RED], g->mask[RED],
                                             g->codes[RED].root_bits, &b)
                          << 16;
                }
                px = argb | alpha |
                     read_sym(blue, blue_mask, g->codes[BLUE].root_bits, &b);
              }
            }
          } else if (e & PAIR_REPEAT) {
            const size_t len = ((e >> 8) & 4095) + 1;
            if (!p || len > n - p) return 0;
            br_skip(&b, e & 63);
            for (size_t j = 0; j < len; ++j) data[p + j] = data[p - 1];
            p += len;
            continue;
          } else if (with_cache && (e & PAIR_CACHE)) {
            br_skip(&b, e & 63);
            px = cache[((e >> 8) & 4095) - GREEN_ALPHABET];
          } else {
            if (with_cache) cc->cached = p;
            if (!decode_item(g, e, &b, data, &p, n, w, cc)) return 0;
            if (with_cache) cache_catch_up(cc, data, p);
            br_refill(&b);
            continue;
          }
          data[p++] = px;
          if (with_cache) cache[(0x1e35a7bdu * px) >> shift] = px;
        }
      } else {
        if (with_cache) cc->cached = p;
        while (p < end)
          if (!decode_item_impl(g, 0, &b, data, &p, n, w, cc)) return 0;
        if (with_cache) cache_catch_up(cc, data, p);
        br_refill(&b);
      }
    }
    if (br_overrun(&b)) return 0;
    publish_rows(st, y + 1, h);
  }
  st->br = b;
  return 1;
}

#define SYNC_BYTES 128
/* With a single prefix group the token lengths depend only on the
 * bits. Workers can start at arbitrary bit offsets and record literals,
 * pending LZ copies and color-cache references in private memory.
 * A short lead-in improves the chance of reaching an actual boundary.
 * It carries no correctness assumption. When replaying, resolve every
 * copy and cache entry in stream order, inserting all preceding pixels.
 * A prefix traversal from the real start must visit the worker's exact bit
 * position before any of these results are used. Non-convergence simply
 * resumes the normal decoding loop from the last verified position. */
static inline size_t bit_offset(const bitreader* b) {
  return 8 * b->pos - (size_t)b->nbits;
}

typedef struct {
  uint32_t* literals;
  size_t count, cap, join;
  bitreader end;
  match_log log;
  int ok;
} suffix;

#define MAX_PARTS 16
static inline int decode_span(const group* g, bitreader* b, uint32_t* dst,
                              size_t* p, size_t end, size_t n, int width,
                              colorcache* cc, size_t until) {
  if (g->green_only) return green_run(g, b, dst, p, end, n, width, cc, until);
  return g->alpha_trivial ? fast_run(g, b, dst, p, end, n, width, cc,
                                     decode_item, 0, 0, until)
                          : fast_run(g, b, dst, p, end, n, width, cc,
                                     decode_item, 0, 1, until);
}

static void decode_suffix(const group* g, bitreader b, int width, size_t cut,
                          size_t until, suffix* s) {
  b.buf = 0;
  b.nbits = 0;
  b.pos = cut - SYNC_BYTES;
  colorcache scratch = {.pending = &s->log};
  size_t p = 0;
  if (!decode_span(g, &b, s->literals, &p, s->cap, s->cap, width, &scratch,
                   cut + 24))
    return;
  if (p == s->cap || br_overrun(&b) || bit_offset(&b) < cut * 8) return;
  s->join = bit_offset(&b);
  s->log.count = 0;
  p = 0;
  if (!decode_span(g, &b, s->literals, &p, s->cap, s->cap, width, &scratch,
                   until))
    return;
  if (br_overrun(&b)) return;
  s->end = b;
  s->count = p;
  s->ok = 1;
}

static int decode_prefix(state* st, const group* g, bitreader* b, size_t* p,
                         size_t n, size_t cut) {
  const size_t width = st->xsize;
  while (*p < n && b->pos < cut) {
    size_t end = *p + width * 24;
    if (end > n) end = n;
    if (!decode_span(g, b, st->pixels, p, end, n, (int)width, &st->cc, cut))
      return 0;
    process_rows(st, (int)(*p / width));
  }
  return !br_overrun(b);
}

static int split_pixels(state* st, size_t n, int parts, int discount,
                        uint32_t* workspace, size_t cap, size_t logs) {
  const group* g = st->dec->groups;
  const int width = st->xsize;
  const bitreader input = st->br;
  bitreader prefix = input;
  bitreader* b = &prefix;
  size_t pos = 0, *p = &pos;
  int good = 0, *result = &good;
  suffix items[MAX_PARTS] = {0};
  size_t offsets[MAX_PARTS + 1];
  suffix* slices = items;
  size_t* cuts = offsets;
  for (int i = 1; i < parts; ++i) {
    cuts[i] = input.pos + (input.size - input.pos) * (100 * i - discount) /
                              (100 * parts - discount);
    slices[i].cap = cap;
    slices[i].literals = workspace;
    slices[i].log.items = (match_item*)(workspace + cap);
    slices[i].log.cap = logs;
    workspace += cap + 2 * logs;
  }
  cuts[parts] = input.size - 16;
  dispatch_apply(parts, dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0),
                 ^(size_t part) {
                   if (part == 0)
                     *result = decode_prefix(st, g, b, p, n, cuts[1]);
                   else
                     decode_suffix(g, input, width, cuts[part], cuts[part + 1],
                                   &slices[part]);
                 });
  if (!good) return 0;
  for (int i = 1; i < parts && pos < n; i++) {
    suffix* tail = slices + i;
    if (!tail->ok || bit_offset(b) > tail->join) continue;
    if (b->pos < cuts[i] &&
        !decode_span(g, b, st->pixels, &pos, n, n, width, &st->cc, cuts[i]))
      return 0;
    while (pos < n && bit_offset(b) < tail->join) {
      if (!decode_item(g, 0, b, st->pixels, &pos, n, width, &st->cc)) return 0;
    }
    if (bit_offset(b) == tail->join && tail->count <= n - pos) {
      memcpy(st->pixels + pos, tail->literals, tail->count * 4);
      for (size_t j = 0; j < tail->log.count; ++j) {
        const match_item m = tail->log.items[j];
        const size_t at = pos + m.pos, dist = m.code >> 12,
                     len = (m.code & 4095) + 1;
        if (!dist) {
          if (!st->cc.table || at >= n) return 0;
          cache_catch_up(&st->cc, st->pixels, at);
          st->pixels[at] = st->cc.table[m.code];
          continue;
        }
        if (dist > at || len > n - at) return 0;
        copy_pixels(st->pixels + at, dist, len);
      }
      pos += tail->count;
      *b = tail->end;
      /* The verification above has committed a complete prefix.
       * Subsequent tokens may read it, but never overwrite it. */
      if (st->queue && i + 1 < parts) {
        const int row = (int)(pos / width);
        dispatch_async(st->queue, ^{
          process_rows(st, row);
        });
      }
    }
  }
  if (pos < n &&
      !decode_span(g, b, st->pixels, &pos, n, n, width, &st->cc, SIZE_MAX))
    return 0;
  st->br = *b;
  return !br_overrun(b);
}

/* Aligned byte trees with only a possible subtract-green transform can
 * go straight to the caller's RGBA buffer. No prediction history or
 * residual allocation is needed. Retain the general reader for other
 * offsets, transforms and padded destinations. */
static inline __attribute__((always_inline)) void byte_span(
    const uint8_t* src, uint8_t* dst, size_t n, int channels, int add, int red,
    int blue, int alpha) {
  while (n >= 16) {
    uint8x16_t r, b, g, a;
    if (channels == 4) {
      const uint8x16x4_t p = vld4q_u8(src);
      g = vrbitq_u8(p.val[0]);
      r = vrbitq_u8(p.val[1]);
      b = vrbitq_u8(p.val[2]);
      a = vrbitq_u8(p.val[3]);
    } else if (channels == 3) {
      const uint8x16x3_t p = vld3q_u8(src);
      g = vrbitq_u8(p.val[0]);
      r = vrbitq_u8(p.val[1]);
      b = vrbitq_u8(p.val[2]);
      a = vdupq_n_u8(alpha);
    } else {
      g = vrbitq_u8(vld1q_u8(src));
      r = vdupq_n_u8(red);
      b = vdupq_n_u8(blue);
      a = vdupq_n_u8(alpha);
    }
    if (add) {
      r = vaddq_u8(r, g);
      b = vaddq_u8(b, g);
    }
    const uint8x16x4_t out = {{r, g, b, a}};
    vst4q_u8(dst, out);
    dst += 64;
    src += 16 * channels;
    n -= 16;
  }
  for (size_t i = 0; i < n; ++i, dst += 4, src += channels) {
    const uint8_t g = __builtin_bitreverse8(src[0]);
    const uint8_t r = channels == 1 ? red : __builtin_bitreverse8(src[1]);
    const uint8_t b = channels == 1 ? blue : __builtin_bitreverse8(src[2]);
    dst[0] = r + (add ? g : 0);
    dst[1] = g;
    dst[2] = b + (add ? g : 0);
    dst[3] = channels == 4 ? __builtin_bitreverse8(src[3]) : alpha;
  }
}
static int byte_output(state* st, size_t n) {
  const size_t pos = bit_offset(&st->br) >> 3;
  const int channels = st->raw == RGBA_BYTES ? 4 : st->raw == RGB_BYTES ? 3 : 1;
  if (pos > st->br.size || n * channels > st->br.size - pos) return 0;
  const uint8_t* src = st->br.data + pos;
  uint8_t* dst = st->rgba;
  const int add = st->num_transforms != 0;
  const group* g = st->dec->groups;
  const int r = g->tab[RED][0].value, b = g->tab[BLUE][0].value,
            a = g->alpha_bits >> 24;
  size_t jobs = n / 131072;
  if (jobs > (size_t)st->dec->workers) jobs = st->dec->workers;
  if (jobs < 1) jobs = 1;
  void (^run)(size_t) = ^(size_t i) {
    size_t start = (n * i / jobs) & ~(size_t)15;
    size_t end = i + 1 == jobs ? n : (n * (i + 1) / jobs) & ~(size_t)15;
    const uint8_t* in = src + start * channels;
    uint8_t* out = dst + start * 4;
    if (channels == 4)
      byte_span(in, out, end - start, 4, add, r, b, a);
    else if (channels == 3)
      byte_span(in, out, end - start, 3, add, r, b, a);
    else
      byte_span(in, out, end - start, 1, add, r, b, a);
  };
  if (jobs == 1)
    run(0);
  else
    dispatch_apply(jobs, dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0),
                   run);
  return 1;
}

/* A complete 256-symbol tree of depth 8 has canonical code i for
 * symbol i. VP8L transmits these low bit first. The payload may start
 * at any bit offset, so merge neighboring bytes before reversing bits. */
static inline __attribute__((always_inline)) int byte_pixels(state* st,
                                                             size_t n,
                                                             int channels) {
  const group* g = st->dec->groups;
  const bitreader* b = &st->br;
  size_t bits = bit_offset(b);
  if (bits > 8 * b->size || n * channels > (8 * b->size - bits) / 8) return 0;
  const unsigned shift = bits & 7;
  const uint8_t* p = b->data + (bits >> 3);
  const uint8_t* end = b->data + b->size;
  const uint8x16_t rgba = {2,  0, 1, 3,  6,  4,  5,  7,
                           10, 8, 9, 11, 14, 12, 13, 15};
  const uint8x16_t rgb = {2, 0, 1, 255, 5,  3, 4,  255,
                          8, 6, 7, 255, 11, 9, 10, 255};
  const uint8x16_t gray = {255, 0, 255, 255, 255, 1, 255, 255,
                           255, 2, 255, 255, 255, 3, 255, 255};
  const uint8x16_t map = channels == 4 ? rgba : channels == 3 ? rgb : gray;
  uint32_t fill = channels < 4 ? g->alpha_bits : 0;
  if (channels == 1)
    fill |= (uint32_t)g->tab[RED][0].value << 16 | g->tab[BLUE][0].value;
  size_t i = 0;
  for (; i + 4 <= n && end - p >= 17; i += 4, p += 4 * channels) {
    const uint8x16_t lo = vshlq_u8(vld1q_u8(p), vdupq_n_s8(-(int)shift));
    const uint8x16_t hi = vshlq_u8(vld1q_u8(p + 1), vdupq_n_s8(8 - shift));
    const uint8x16_t v = vrbitq_u8(vorrq_u8(lo, hi));
    const uint32x4_t px = vreinterpretq_u32_u8(vqtbl1q_u8(v, map));
    vst1q_u32(st->pixels + i, vorrq_u32(px, vdupq_n_u32(fill)));
  }
  for (; i < n; ++i, p += channels) {
    uint64_t v = 0;
    memcpy(&v, p, channels + (shift != 0));
    const uint32_t m = __builtin_bitreverse32((uint32_t)(v >> shift));
    uint32_t px = fill | ((m >> 16) & 0xff00u);
    if (channels > 1) px |= (m & 0xff0000u) | ((m >> 8) & 255u);
    if (channels == 4) px |= m << 24;
    st->pixels[i] = px;
  }
  return 1;
}

/* The direct flag on all four channels excludes cache tokens, copies
 * and sub-tables. At most four 10-bit symbols follow a 56-bit refill,
 * leaving at least 16 bits for the next green lookup. */
static inline __attribute__((always_inline)) int direct_literals(state* st,
                                                                 size_t n,
                                                                 int alpha) {
  const group* g = st->dec->groups;
  const hentry *r = g->tab[RED], *b = g->tab[BLUE], *green = g->tab[GREEN],
               *a = g->tab[ALPHA];
  bitreader br = st->br;
  br_refill(&br);
  for (size_t i = 0; i < n; ++i) {
    hentry eg = green[br.buf & g->mask[GREEN]];
    br_refill(&br);
    br_skip(&br, eg.bits);
    hentry er = r[br.buf & g->mask[RED]];
    br_skip(&br, er.bits);
    hentry eb = b[br.buf & g->mask[BLUE]];
    br_skip(&br, eb.bits);
    uint32_t v = g->alpha_bits;
    if (alpha) {
      hentry ea = a[br.buf & g->mask[ALPHA]];
      br_skip(&br, ea.bits);
      v = (uint32_t)ea.value << 24;
    }
    st->pixels[i] =
        v | ((uint32_t)er.value << 16) | ((uint32_t)eg.value << 8) | eb.value;
  }
  return !br_overrun(&br);
}

static int easy_prediction(const state* st) {
  for (int i = 0; i < st->num_transforms; ++i) {
    const transform* t = st->transforms + i;
    if (t->type != PREDICTOR_TRANSFORM) continue;
    int rows = (st->height + (1 << t->bits) - 1) >> t->bits;
    for (int k = 0; k < rows * t->xsize; ++k) {
      const unsigned mode = (t->data[k] >> 8) & 15;
      if (mode == 11 || mode == 12 || mode == 13) return 0;
    }
  }
  return 1;
}

/* Decodes the entropy-coded pixels of an image with the groups in
 * dec->groups. For the main image finished rows are written out as decoding
 * goes. Returns 0 on invalid data.
 *
 * Pixels are decoded in runs over tiles of the meta image with the same
 * group; a copy past the run's end ends it. In groups with a pair
 * table, literals take a tight loop (fast_run()); everything else goes
 * through decode_item(). */
static inline __attribute__((always_inline)) int decode_pixels_impl(
    state* st, uint32_t* data, int xsize, int ysize, int is_main,
    decode_item_fn item) {
  bitreader br = st->br;
  const group* groups = st->dec->groups;
  const uint32_t* meta = is_main ? st->meta : NULL;
  const int meta_bits = st->meta_bits, meta_xsize = st->meta_xsize;
  const size_t n = (size_t)xsize * (size_t)ysize;
  size_t pos = 0;
  int col = 0, row = 0;
  while (pos < n) {
    const group* g = &groups[0];
    int run = xsize - col;
    if (meta == NULL) {
      int k = is_main ? (st->queue ? st->batch : 24) : ysize;
      if (k > ysize - row) k = ysize - row;
      run = xsize * k - col;
    } else {
      /* The run extends over the following tiles of the same group. */
      const uint32_t* tiles =
          meta + (size_t)(row >> meta_bits) * (size_t)meta_xsize;
      int t = col >> meta_bits;
      const uint32_t gi = tiles[t];
      g = &groups[gi];
      while (++t < meta_xsize && tiles[t] == gi) {
      }
      const int run_end = t << meta_bits;
      if (run_end - col < run) run = run_end - col;
    }
    const size_t start = pos, end = pos + (size_t)run;
    if (g->pair_tab != NULL) {
      const int cache = st->cc.table != NULL, alpha = !g->alpha_trivial;
      int ok;
      if (g->green_only) {
        ok = green_run(g, &br, data, &pos, end, n, xsize, &st->cc, SIZE_MAX);
      } else if (cache) {
        ok = alpha ? fast_run(g, &br, data, &pos, end, n, xsize, &st->cc, item,
                              1, 1, SIZE_MAX)
                   : fast_run(g, &br, data, &pos, end, n, xsize, &st->cc, item,
                              1, 0, SIZE_MAX);
      } else {
        ok = alpha ? fast_run(g, &br, data, &pos, end, n, xsize, &st->cc, item,
                              0, 1, SIZE_MAX)
                   : fast_run(g, &br, data, &pos, end, n, xsize, &st->cc, item,
                              0, 0, SIZE_MAX);
      }
      if (!ok) return 0;
    } else {
      while (pos < end) {
        if (!decode_item_impl(g, 0, &br, data, &pos, n, xsize, &st->cc))
          return 0;
      }
    }
    if (st->cc.table != NULL) cache_catch_up(&st->cc, data, pos);
    const size_t c = (size_t)col + (pos - start);
    if (c < (size_t)xsize) {
      col = (int)c;
    } else {
      row += (int)(c / (size_t)xsize);
      col = (int)(c % (size_t)xsize);
      if (br_overrun(&br)) return 0;
      // Hand off only complete rows. Later LZ copies can read these
      // residuals but never modify them. One serial worker owns inverse
      // transforms and the output, including the predictor history.
      if (is_main) publish_rows(st, row, ysize);
    }
  }
  st->br = br;
  return !br_overrun(&br);
}

static int decode_pixels(state* st, uint32_t* data, int xsize, int ysize,
                         int is_main) {
  return decode_pixels_impl(st, data, xsize, ysize, is_main, decode_item);
}

/* Reads and decodes an image stream that is not the main image (no
 * transforms, one group) of xsize * ysize pixels into a new buffer. Returns
 * a wll_status. */
static wll_status decode_sub_image(state* st, int xsize, int ysize,
                                   uint32_t** out) {
  const int cache_bits = read_cache_bits(&st->br);
  if (cache_bits < 0) return WLL_ERR_INVALID_DATA;
  const int r = read_groups(st, 1, NULL, 8, cache_bits, 0);
  if (r == 0) return WLL_ERR_INVALID_DATA;
  if (r < 0 || !finish_groups(st->dec, 1, NULL, PAIR_BITS)) {
    return WLL_ERR_OUT_OF_MEMORY;
  }
  uint32_t* data = (uint32_t*)wll_mem_alloc(
      &st->dec->mem, (size_t)xsize * (size_t)ysize * 4);
  if (data == NULL) return WLL_ERR_OUT_OF_MEMORY;
  /* Sub-images use the first entries of the table array; the main image's
   * groups are read after all sub-images. */
  cache_start(st, cache_bits);
  uint32_t color;
  int ok;
  if (single_literal(st->dec->groups, &color)) {
    fill_color((uint8_t*)data, (size_t)xsize * ysize, color);
    ok = !br_overrun(&st->br);
  } else
    ok = decode_pixels(st, data, xsize, ysize, 0);
  cache_start(st, 0);
  if (!ok) {
    wll_mem_free(&st->dec->mem, data);
    return WLL_ERR_INVALID_DATA;
  }
  st->dec->tables.size = 0;
  *out = data;
  return WLL_OK;
}

/* ------------------------------------------------------------------------ */
/* Inverse transforms */

static inline uint32_t add_pixels(uint32_t a, uint32_t b) {
  const uint32_t ag = (a & 0xff00ff00u) + (b & 0xff00ff00u);
  const uint32_t rb = (a & 0x00ff00ffu) + (b & 0x00ff00ffu);
  return (ag & 0xff00ff00u) | (rb & 0x00ff00ffu);
}

static inline uint32_t average2(uint32_t a, uint32_t b) {
  return (((a ^ b) & 0xfefefefeu) >> 1) + (a & b);
}

static inline int ch(uint32_t v, int shift) {
  return (int)((v >> shift) & 0xff);
}

static inline uint32_t clip255(int v) {
  return v < 0 ? 0u : v > 255 ? 255u : (uint32_t)v;
}

static inline uint32_t clamped_add_subtract_full(uint32_t a, uint32_t b,
                                                 uint32_t c) {
  uint32_t r = 0;
  for (int s = 0; s < 32; s += 8) {
    r |= clip255(ch(a, s) + ch(b, s) - ch(c, s)) << s;
  }
  return r;
}

static inline uint32_t clamped_add_subtract_half(uint32_t c0, uint32_t c1,
                                                 uint32_t c2) {
  const uint32_t ave = average2(c0, c1);
  uint32_t r = 0;
  for (int s = 0; s < 32; s += 8) {
    const int a = ch(ave, s);
    r |= clip255(a + (a - ch(c2, s)) / 2) << s;
  }
  return r;
}

static inline uint32_t select_pred(uint32_t a, uint32_t b, uint32_t c) {
  int pa_minus_pb = 0;
  for (int s = 0; s < 32; s += 8) {
    pa_minus_pb += abs(ch(b, s) - ch(c, s)) - abs(ch(a, s) - ch(c, s));
  }
  return pa_minus_pb <= 0 ? a : b;
}

/* Prediction for x > 0, y > 0; top points at the pixel above. */
static inline uint32_t predict(int mode, uint32_t left, const uint32_t* top) {
  switch (mode) {
    case 1:
      return left;
    case 2:
      return top[0];
    case 3:
      return top[1];
    case 4:
      return top[-1];
    case 5:
      return average2(average2(left, top[1]), top[0]);
    case 6:
      return average2(left, top[-1]);
    case 7:
      return average2(left, top[0]);
    case 8:
      return average2(top[-1], top[0]);
    case 9:
      return average2(top[0], top[1]);
    case 10:
      return average2(average2(left, top[-1]), average2(top[0], top[1]));
    case 11:
      return select_pred(top[0], left, top[-1]);
    case 12:
      return clamped_add_subtract_full(left, top[0], top[-1]);
    case 13:
      return clamped_add_subtract_half(left, top[0], top[-1]);
    default:
      return ARGB_BLACK; /* 0, and 14 and 15 as libwebp */
  }
}

/* Mode 11 (select) for x in [x0, x1), x0 >= 1. Serial through the left
 * pixel, which stays in a vector register; psadbw sums the channel
 * differences. */
static void select_run(const uint32_t* in, const uint32_t* up, uint32_t* out,
                       int x0, int x1) {
  uint8x8_t l = vreinterpret_u8_u32(vdup_n_u32(out[x0 - 1]));
  const uint32x2_t z = vdup_n_u32(0);
  const uint8x8_t one = vdup_n_u8(1);
  for (int x = x0; x < x1; ++x) {
    const uint8x8_t t = vreinterpret_u8_u32(vdup_n_u32(up[x]));
    const uint8x8_t tl = vreinterpret_u8_u32(vdup_n_u32(up[x - 1]));
    const uint8x8_t r = vreinterpret_u8_u32(vdup_n_u32(in[x]));
    const uint32x2_t dl = vdot_u32(z, vabd_u8(l, tl), one);
    const uint32x2_t dt = vdot_u32(z, vabd_u8(t, tl), one);
    l = vbsl_u8(vreinterpret_u8_u32(vcgt_u32(dl, dt)), vadd_u8(l, r),
                vadd_u8(t, r));
    out[x] = vget_lane_u32(vreinterpret_u32_u8(l), 0);
  }
}

/* Inclusive per-byte prefix sums, with no carry between channels. */
static inline void prefix_run(const uint32_t* in, uint32_t* out, int x,
                              int end) {
  uint8x16_t carry = vreinterpretq_u8_u32(vdupq_n_u32(out[x - 1]));
  const uint8x16_t zero = vdupq_n_u8(0);
  for (; x + 4 <= end; x += 4) {
    uint8x16_t p = vreinterpretq_u8_u32(vld1q_u32(in + x));
    p = vaddq_u8(p, vextq_u8(zero, p, 12));
    p = vaddq_u8(p, vextq_u8(zero, p, 8));
    p = vaddq_u8(p, carry);
    const uint32x4_t words = vreinterpretq_u32_u8(p);
    vst1q_u32(out + x, words);
    carry = vreinterpretq_u8_u32(vdupq_laneq_u32(words, 3));
  }
  for (; x < end; ++x) out[x] = add_pixels(in[x], out[x - 1]);
}

/* Inverse predictor `mode` for x in [x0, x1), 1 <= x0, x1 < width (so that
 * the top-right pixel is up[x + 1]). */
static void predict_run(int mode, const uint32_t* in, const uint32_t* up,
                        uint32_t* out, int x0, int x1) {
  uint32_t left = out[x0 - 1];
#define FROM_ABOVE(pred)                                            \
  for (int x = x0; x < x1; ++x) out[x] = add_pixels(in[x], (pred)); \
  break
#define FROM_LEFT(pred)               \
  for (int x = x0; x < x1; ++x) {     \
    left = add_pixels(in[x], (pred)); \
    out[x] = left;                    \
  }                                   \
  break
#define AT(px) vreinterpret_u8_u32(vdup_n_u32(px))
#define LEFT_NEON(expression)                            \
  do {                                                   \
    uint8x8_t l = AT(left);                              \
    for (int x = x0; x < x1; ++x) {                      \
      l = vadd_u8(AT(in[x]), expression);                \
      out[x] = vget_lane_u32(vreinterpret_u32_u8(l), 0); \
    }                                                    \
  } while (0);                                           \
  break
  switch (mode) {
    case 1:
      prefix_run(in, out, x0, x1);
      break;
    case 2:
      FROM_ABOVE(up[x]);
    case 3:
      FROM_ABOVE(up[x + 1]);
    case 4:
      FROM_ABOVE(up[x - 1]);
    case 5:
      LEFT_NEON(vhadd_u8(vhadd_u8(l, AT(up[x + 1])), AT(up[x])));
    case 6:
      LEFT_NEON(vhadd_u8(l, AT(up[x - 1])));
    case 7:
      LEFT_NEON(vhadd_u8(l, AT(up[x])));
    case 8:
      FROM_ABOVE(average2(up[x - 1], up[x]));
    case 9:
      FROM_ABOVE(average2(up[x], up[x + 1]));
    case 10:
      LEFT_NEON(vhadd_u8(vhadd_u8(l, AT(up[x - 1])),
                         vhadd_u8(AT(up[x]), AT(up[x + 1]))));
    case 11:
      select_run(in, up, out, x0, x1);
      break;
    case 12: {
      uint8x8_t p = vreinterpret_u8_u32(vdup_n_u32(left));
      for (int x = x0; x < x1; ++x) {
        const uint8x8_t t = vreinterpret_u8_u32(vdup_n_u32(up[x]));
        const uint8x8_t tl = vreinterpret_u8_u32(vdup_n_u32(up[x - 1]));
        const uint16x8_t a = vaddw_u8(vsubl_u8(t, tl), p);
        const uint8x8_t pred = vqmovun_s16(vreinterpretq_s16_u16(a));
        p = vadd_u8(pred, vreinterpret_u8_u32(vdup_n_u32(in[x])));
        out[x] = vget_lane_u32(vreinterpret_u32_u8(p), 0);
      }
      break;
    }
    case 13: {
      uint8x8_t p = vreinterpret_u8_u32(vdup_n_u32(left));
      for (int x = x0; x < x1; ++x) {
        const uint8x8_t t = vreinterpret_u8_u32(vdup_n_u32(up[x]));
        const uint8x8_t tl = vreinterpret_u8_u32(vdup_n_u32(up[x - 1]));
        const uint8x8_t r = vreinterpret_u8_u32(vdup_n_u32(in[x]));
        const uint8x8_t avg = vhadd_u8(p, t);
        const uint8x8_t sub = vshr_n_u8(vqsub_u8(tl, avg), 1);
        const uint8x8_t add = vshr_n_u8(vqsub_u8(avg, tl), 1);
        p = vadd_u8(r, vqadd_u8(vqsub_u8(avg, sub), add));
        out[x] = vget_lane_u32(vreinterpret_u32_u8(p), 0);
      }
      break;
    }
    default:
      FROM_ABOVE(ARGB_BLACK); /* 0, and 14 and 15 as libwebp */
  }
#undef FROM_ABOVE
#undef FROM_LEFT
#undef AT
#undef LEFT_NEON
}

/* Inverse predictor of row y: out = in + prediction from out's left and
 * `up` (the previous output row; NULL for y == 0). */
static void inverse_predictor_row(const transform* t, int y, int width,
                                  const uint32_t* in, const uint32_t* up,
                                  uint32_t* out) {
  if (up == NULL) {
    out[0] = add_pixels(in[0], ARGB_BLACK);
    prefix_run(in, out, 1, width);
    return;
  }
  out[0] = add_pixels(in[0], up[0]);
  const uint32_t* modes = t->data + (size_t)(y >> t->bits) * (size_t)t->xsize;
  const int tile = 1 << t->bits;
  for (int x0 = 0, x1; x0 < width; x0 = x1) {
    const int mode = (int)((modes[x0 >> t->bits] >> 8) & 15);
    x1 = x0 + tile;
    while (x1 < width && (int)((modes[x1 >> t->bits] >> 8) & 15) == mode)
      x1 += tile;
    if (x1 > width) x1 = width;
    /* The last pixel's top-right is the first pixel of this row. */
    const int run_end = x1 < width ? x1 : width - 1;
    const int run_start = x0 > 0 ? x0 : 1;
    if (run_start < run_end) predict_run(mode, in, up, out, run_start, run_end);
    if (x1 == width && width > 1) {
      const int x = width - 1;
      const uint32_t top[3] = {up[x - 1], up[x], out[0]};
      out[x] = add_pixels(in[x], predict(mode, out[x - 1], top + 1));
    }
  }
}

static inline int color_delta(int8_t pred, int8_t color) {
  return ((int)pred * color) >> 5;
}

WLL_TARGET_CLONES
static void inverse_cross_color_row(const transform* t, int y, int width,
                                    const uint32_t* in, uint32_t* out) {
  const uint32_t* codes = t->data + (size_t)(y >> t->bits) * (size_t)t->xsize;
  const int tile = 1 << t->bits;
  for (int x0 = 0; x0 < width; x0 += tile) {
    const uint32_t m = codes[x0 >> t->bits];
    const int8_t g2r = (int8_t)(m & 0xff), g2b = (int8_t)((m >> 8) & 0xff);
    const int8_t r2b = (int8_t)((m >> 16) & 0xff);
    const int x1 = x0 + tile < width ? x0 + tile : width;
    int x = x0;
    for (; x + 8 <= x1; x += 8) {
      uint8x8x4_t p = vld4_u8((const uint8_t*)(in + x));
      const int8x8_t g = vreinterpret_s8_u8(p.val[1]);
      const int8x8_t dr = vshrn_n_s16(vmull_s8(g, vdup_n_s8(g2r)), 5);
      const int8x8_t db = vshrn_n_s16(vmull_s8(g, vdup_n_s8(g2b)), 5);
      p.val[2] = vadd_u8(p.val[2], vreinterpret_u8_s8(dr));
      const int8x8_t r = vreinterpret_s8_u8(p.val[2]);
      const int8x8_t rb = vshrn_n_s16(vmull_s8(r, vdup_n_s8(r2b)), 5);
      p.val[0] = vadd_u8(p.val[0], vreinterpret_u8_s8(vadd_s8(db, rb)));
      vst4_u8((uint8_t*)(out + x), p);
    }
    for (; x < x1; ++x) {
      const uint32_t v = in[x];
      const int8_t green = (int8_t)(v >> 8);
      const int red =
          (int)(((v >> 16) + (uint32_t)color_delta(g2r, green)) & 0xff);
      const int blue = (int)((v + (uint32_t)color_delta(g2b, green) +
                              (uint32_t)color_delta(r2b, (int8_t)red)) &
                             0xff);
      out[x] = (v & 0xff00ff00u) | (uint32_t)red << 16 | (uint32_t)blue;
    }
  }
}

WLL_TARGET_CLONES
static void add_green_row(int width, const uint32_t* in, uint32_t* out) {
  for (int x = 0; x < width; ++x) {
    const uint32_t v = in[x];
    const uint32_t g = (v >> 8) & 0xff;
    out[x] =
        (v & 0xff00ff00u) | (((v & 0x00ff00ffu) + (g << 16 | g)) & 0x00ff00ffu);
  }
}

/* ARGB to RGBA bytes, adding green to red and blue first if add_green. */
WLL_TARGET_CLONES
static void write_rgba_row(int width, const uint32_t* argb, uint8_t* out,
                           int add_green) {
  if (add_green) {
    for (int x = 0; x < width; ++x) {
      const uint32_t v = argb[x];
      const uint32_t g = (v >> 8) & 0xff;
      const uint32_t w = (((v >> 16) + g) & 0xff) | (v & 0xff00u) |
                         ((v + g) & 0xff) << 16 | (v & 0xff000000u);
      memcpy(out + 4 * x, &w, 4);
    }
  } else {
    for (int x = 0; x < width; ++x) {
      const uint32_t v = argb[x];
      const uint32_t w = ((v >> 16) & 0xff) | (v & 0xff00u) | (v & 0xff) << 16 |
                         (v & 0xff000000u);
      memcpy(out + 4 * x, &w, 4);
    }
  }
}

/* If color indexing is the last inverse transform, pre-expand every
 * possible packed green byte to 1, 2, 4 or 8 final RGBA values. */
static void expand_palette(transform* t) {
  uint32_t* v = t->data;
  if (!t->bits) {
    for (int i = 0; i < 256; i++) v[i] = to_rgba(v[i]);
  } else {
    uint32_t small[16];
    const int count = 1 << t->bits;
    const int depth = 8 >> t->bits;
    const int mask = (1 << depth) - 1;
    for (int j = 0; j <= mask; ++j) small[j] = to_rgba(v[j]);
    for (unsigned i = 0; i < 256; ++i) {
      for (int k = 0; k < count; ++k)
        v[count * i + k] = small[(i >> (depth * k)) & mask];
    }
  }
}

static inline __attribute__((always_inline)) void write_palette(
    const uint32_t* colors, int width, const uint32_t* in, uint8_t* out,
    int bits) {
  const size_t count = 1u << bits;
  const int blocks = width >> bits;
  for (int x = 0; x < blocks; ++x) {
    const unsigned i = (in[x] >> 8) & 255;
    memcpy(out + x * (4 * count), colors + count * i, 4 * count);
  }
  if (width & (count - 1)) {
    const unsigned i = (in[blocks] >> 8) & 255;
    memcpy(out + blocks * (4 * count), colors + count * i,
           4 * (width & (count - 1)));
  }
}

static void palette_row(const transform* t, const uint32_t* in, uint8_t* out) {
  switch (t->bits) {
    case 0:
      write_palette(t->data, t->width, in, out, 0);
      break;
    case 1:
      write_palette(t->data, t->width, in, out, 1);
      break;
    case 2:
      write_palette(t->data, t->width, in, out, 2);
      break;
    case 3:
      write_palette(t->data, t->width, in, out, 3);
      break;
  }
}

/* Inverse color indexing to `width` pixels: color table entries for the
 * indices in the green bytes of `in`, 1 << t->bits indices per byte. */
static void inverse_color_indexing_row(const transform* t, int width,
                                       const uint32_t* in, uint32_t* out) {
  const uint32_t* colors = t->data;
  if (t->bits == 0) {
    for (int x = 0; x < width; ++x) out[x] = colors[(in[x] >> 8) & 0xff];
    return;
  }
  const int index_bits = 8 >> t->bits;
  const uint32_t index_mask = (1u << index_bits) - 1;
  const int per_byte_mask = (1 << t->bits) - 1;
  for (int x = 0; x < width; ++x) {
    const uint32_t packed = (in[x >> t->bits] >> 8) & 0xff;
    out[x] =
        colors[(packed >> ((x & per_byte_mask) * index_bits)) & index_mask];
  }
}

// Four consecutive Select rows form a wavefront. At column x the four
// lanes reconstruct (y,x), (y+1,x-1), (y+2,x-2), (y+3,x-3). For lanes
// 1..3, the pixel above is one lane back in the previous result.
static inline uint32x4_t diagonal_load(const uint32_t* p, int step) {
  return (uint32x4_t){p[0], p[step], p[2 * step], p[3 * step]};
}

static inline uint32x4_t select_step(uint32x4_t left, uint32x4_t top,
                                     uint32x4_t tl, uint32x4_t r) {
  const uint8x16_t a = vreinterpretq_u8_u32(tl);
  const uint8x16_t b = vreinterpretq_u8_u32(top);
  const uint8x16_t c = vreinterpretq_u8_u32(left);
  const uint32x4_t dl =
      vdotq_u32(vdupq_n_u32(0), vabdq_u8(c, a), vdupq_n_u8(1));
  const uint32x4_t dt =
      vdotq_u32(vdupq_n_u32(0), vabdq_u8(b, a), vdupq_n_u8(1));
  const uint32x4_t pred = vbslq_u32(vcleq_u32(dl, dt), top, left);
  return vreinterpretq_u32_u8(
      vaddq_u8(vreinterpretq_u8_u32(pred), vreinterpretq_u8_u32(r)));
}

/* Interior of a four-row Select run. Each row has already reconstructed
 * its first 3-i pixels, and the final i pixels use select_run. */
static inline void select_interior(const uint32_t* src, const uint32_t* up,
                                   uint32_t* dst, int w, int start, int end) {
  uint32x4_t left = diagonal_load(dst + start + 2, w - 1);
  uint32x4_t tl = {up[start + 2], dst[start + 1], dst[w + start],
                   dst[2 * w + start - 1]};
  for (int x = start + 3; x < end; ++x) {
    const uint32x4_t top = vextq_u32(vdupq_n_u32(up[x]), left, 3);
    left = select_step(left, top, tl, diagonal_load(src + x, w - 1));
    tl = top;
    dst[x] = left[0];
    dst[x + w - 1] = left[1];
    dst[x + 2 * (w - 1)] = left[2];
    dst[x + 3 * (w - 1)] = left[3];
  }
}

/* Advance several four-lane diagonals at once. The last lane of
 * the preceding vector supplies the upper neighbor of the next. */
static void select_twelve(state* st, int y, int w) {
  enum { ROWS = 12, BANKS = ROWS / 4 };
  const uint32_t* src = st->pixels + (size_t)y * w;
  const uint32_t* up = st->pred_rows + ((y - 1) & 1) * w;
  uint32_t* dst = st->pred_rows + 2 * w;
  for (int j = 0; j < ROWS; ++j) {
    const uint32_t* t = j ? dst + (j - 1) * w : up;
    dst[j * w] = add_pixels(src[j * w], t[0]);
    select_run(src + j * w, t, dst + j * w, 1, ROWS - j);
  }
  uint32x4_t left[BANKS], tl[BANKS];
  uint32x4_t top[BANKS];
  const int step = w - 1;
  for (int k = 0; k < BANKS; k++)
    left[k] = diagonal_load(dst + ROWS - 1 + 4 * k * step, step);
  tl[0] = (uint32x4_t){up[ROWS - 1], dst[ROWS - 2], dst[w + ROWS - 3],
                       dst[2 * w + ROWS - 4]};
  for (int k = 1; k < BANKS; k++)
    tl[k] = diagonal_load(dst + ROWS - 1 + 4 * k * step - w, step);
  for (int x = ROWS; x < w; x++) {
    top[0] = vextq_u32(vdupq_n_u32(up[x]), left[0], 3);
#pragma clang loop unroll(full)
    for (int k = 1; k < BANKS; ++k) top[k] = vextq_u32(left[k - 1], left[k], 3);
#pragma clang loop unroll(full)
    for (int k = 0; k < BANKS; ++k) {
      left[k] = select_step(left[k], top[k], tl[k],
                            diagonal_load(src + x + 4 * k * step, step));
      tl[k] = top[k];
      uint32_t* d = dst + x + 4 * k * step;
      d[0] = left[k][0];
      d[step] = left[k][1];
      d[2 * step] = left[k][2];
      d[3 * step] = left[k][3];
    }
  }
  for (int j = 0; j < ROWS; j++) {
    if (j) select_run(src + j * w, dst + (j - 1) * w, dst + j * w, w - j, w);
    write_rgba_row(w, dst + j * w, st->rgba + (size_t)(y + j) * st->stride, 1);
  }
  memcpy(st->pred_rows + ((y + ROWS - 1) & 1) * w, dst + (ROWS - 1) * w,
         (size_t)w * 4);
}

static void select_four(state* st, int y, int w) {
  const uint32_t* src = st->pixels + (size_t)y * w;
  const uint32_t* up = st->pred_rows + ((y - 1) & 1) * w;
  uint32_t* dst = st->pred_rows + 2 * w;
  for (int i = 0; i < 4; ++i) {
    const uint32_t* top = i == 0 ? up : dst + (i - 1) * w;
    dst[i * w] = add_pixels(src[i * w], top[0]);
    select_run(src + i * w, top, dst + i * w, 1, 4 - i);
  }
  select_interior(src, up, dst, w, 1, w);
  for (int i = 0; i < 4; ++i) {
    if (i) select_run(src + i * w, dst + (i - 1) * w, dst + i * w, w - i, w);
    write_rgba_row(w, dst + i * w, st->rgba + (size_t)(y + i) * st->stride, 1);
  }
  memcpy(st->pred_rows + ((y + 3) & 1) * w, dst + 3 * w, (size_t)w * 4);
}

/* Inverse cross-color into four temporary rows, then work across
 * predictor tiles. A row must not need its top-right neighbor beyond the
 * current run. Those modes and short, irregular runs take the row path.
 * y is a multiple of four, so all four rows see the same predictor map. */
static int mixed_four(state* st, int y, int w) {
  if (y == 0 || (y & 3) || w < 64 || st->num_transforms != 3 ||
      st->transforms[0].type != SUBTRACT_GREEN_TRANSFORM ||
      st->transforms[1].type != PREDICTOR_TRANSFORM ||
      st->transforms[2].type != CROSS_COLOR_TRANSFORM)
    return 0;
  const transform* t = st->transforms + 1;
  if ((1 << t->bits) < 32) return 0;
  const uint32_t* modes = t->data + (size_t)(y >> t->bits) * t->xsize;
  int selects = 0;
  for (int i = 0; i < t->xsize; i++) {
    unsigned v = (modes[i] >> 8) & 15;
    if (v == 3 || v == 5 || v == 9 || v == 10) return 0;
    selects += v == 11;
  }
  if (selects * 3 < t->xsize) return 0;
  const uint32_t* up = st->pred_rows + ((y - 1) & 1) * w;
  uint32_t *dst = st->pred_rows + 2 * w, *src = dst + 4 * w;
  for (int i = 0; i < 4; i++) {
    inverse_cross_color_row(t + 1, y + i, w, st->pixels + (size_t)(y + i) * w,
                            src + i * w);
    dst[i * w] = add_pixels(src[i * w], i ? dst[(i - 1) * w] : up[0]);
  }
  const int tile = 1 << t->bits;
  for (int x0 = 0, end; x0 < w; x0 = end) {
    const int mode = (modes[x0 >> t->bits] >> 8) & 15;
    end = x0 + tile;
    while (end < w && (int)((modes[end >> t->bits] >> 8) & 15) == mode)
      end += tile;
    if (end > w) end = w;
    const int start = x0 ? x0 : 1;
    if (mode == 11 && end - start >= 12) {
      for (int i = 0; i < 3; i++)
        select_run(src + i * w, i ? dst + (i - 1) * w : up, dst + i * w, start,
                   start + 3 - i);
      select_interior(src, up, dst, w, start, end);
      for (int i = 1; i < 4; i++)
        select_run(src + i * w, dst + (i - 1) * w, dst + i * w, end - i, end);
    } else {
      for (int i = 0; i < 4; i++)
        predict_run(mode, src + i * w, i ? dst + (i - 1) * w : up, dst + i * w,
                    start, end);
    }
  }
  for (int i = 0; i < 4; i++)
    write_rgba_row(w, dst + i * w, st->rgba + (size_t)(y + i) * st->stride, 1);
  memcpy(st->pred_rows + ((y + 3) & 1) * w, dst + 3 * w, (size_t)w * 4);
  return 1;
}
static int four_eligible(const state* st, int y) {
  if (y == 0 || st->width < 16 || st->num_transforms != 2 ||
      st->transforms[0].type != SUBTRACT_GREEN_TRANSFORM ||
      st->transforms[1].type != PREDICTOR_TRANSFORM)
    return 0;
  const transform* t = &st->transforms[1];
  for (int r = y >> t->bits; r <= (y + 3) >> t->bits; ++r)
    for (int i = 0; i < t->xsize; ++i)
      if (((t->data[r * t->xsize + i] >> 8) & 15) != 11) return 0;
  return 1;
}

/* The only nonzero residual channel is green. Starting at opaque black,
 * all 14 predictor modes preserve zero R/B and opaque alpha by induction.
 * Cache entries start at zero and copies preserve the same invariant.
 * Subtract-green is inverted last by replicating the reconstructed byte. */
static int gray_eligible(const state* st, int groups, const uint64_t* pixels) {
  if (st->num_transforms != 2 ||
      st->transforms[0].type != SUBTRACT_GREEN_TRANSFORM ||
      st->transforms[1].type != PREDICTOR_TRANSFORM)
    return 0;
  for (int i = 0; i < groups; ++i) {
    if (pixels[i] == 0) continue;
    const group* g = st->dec->groups + i;
    if (!g->green_only || g->alpha_bits || g->tab[RED][0].value ||
        g->tab[BLUE][0].value)
      return 0;
  }
  return 1;
}

static inline int gray_avg(int a, int b) { return (a + b) >> 1; }
static inline int gray_select(int left, int up, int ul) {
  return abs(left - ul) <= abs(up - ul) ? up : left;
}
static inline int gray_half(int left, int up, int ul) {
  const int a = gray_avg(left, up);
  return (int)clip255(a + (a - ul) / 2);
}

/* Specialize runs where the predictor is the same across four adjacent
 * grayscale rows. The last row is retained as history for the next run. */
static inline void gray_output(const state* st, int y, const uint8_t* out) {
  const int w = st->width;
  uint8_t* dest = st->rgba + (size_t)y * st->stride;
  int x = 0;
  for (; x + 16 <= w; x += 16) {
    const uint8x16_t a = vld1q_u8(out + x);
    const uint8x16x4_t c = {{a, a, a, vdupq_n_u8(255)}};
    vst4q_u8(dest + 4 * x, c);
  }
  for (; x < w; ++x) {
    const uint32_t v = ARGB_BLACK | (uint32_t)out[x] * 0x010101u;
    memcpy(dest + 4 * x, &v, 4);
  }
}

static inline int gray_step(int mode, int l, int t, int tl) {
  if (mode == 11) return gray_select(l, t, tl);
  if (mode == 12) return (int)clip255(l + t - tl);
  if (mode == 7) return gray_avg(l, t);
  return gray_half(l, t, tl);
}

static inline __attribute__((always_inline)) void gray_diagonal(state* st,
                                                                int y,
                                                                int mode) {
  const int w = st->width;
  const uint32_t* src = st->pixels + (size_t)y * w;
  uint8_t* base = (uint8_t*)st->pred_rows;
  uint8_t* dst = base + 2 * (w + 1);
  const uint8_t* up = base + ((y - 1) & 1) * (w + 1);
  for (int r = 0; r < 4; ++r) {
    uint8_t* out = dst + r * w;
    const uint8_t* in = r ? out - w : up;
    out[0] = (uint8_t)(in[0] + (src[r * w] >> 8));
    for (int x = 1; x < 4 - r; ++x)
      out[x] = (uint8_t)(gray_step(mode, out[x - 1], in[x], in[x - 1]) +
                         (src[r * w + x] >> 8));
  }
  unsigned l0 = dst[3], l1 = dst[w + 2], l2 = dst[2 * w + 1], l3 = dst[3 * w];
  unsigned c0 = up[3], c1 = dst[2], c2 = dst[w + 1], c3 = dst[2 * w];
  for (int x = 4; x < w; ++x) {
    unsigned t0 = up[x], t1 = l0, t2 = l1, t3 = l2;
    const uint32_t* p = src + x;
    l0 = (uint8_t)(gray_step(mode, l0, t0, c0) + (p[0] >> 8));
    l1 = (uint8_t)(gray_step(mode, l1, t1, c1) + (p[w - 1] >> 8));
    l2 = (uint8_t)(gray_step(mode, l2, t2, c2) + (p[2 * (w - 1)] >> 8));
    l3 = (uint8_t)(gray_step(mode, l3, t3, c3) + (p[3 * (w - 1)] >> 8));
    c0 = t0;
    c1 = t1;
    c2 = t2;
    c3 = t3;
    dst[x] = l0;
    dst[x + w - 1] = l1;
    dst[x + 2 * (w - 1)] = l2;
    dst[x + 3 * (w - 1)] = l3;
  }
  for (int r = 0; r < 4; ++r) {
    uint8_t* out = dst + r * w;
    const uint8_t* in = r ? out - w : up;
    for (int x = w - r; x < w; ++x)
      out[x] = (uint8_t)(gray_step(mode, out[x - 1], in[x], in[x - 1]) +
                         (src[r * w + x] >> 8));
    gray_output(st, y + r, out);
  }
  memcpy(base + ((y + 3) & 1) * (w + 1), dst + 3 * w, w);
}

static int gray_four(state* st, int y) {
  if (!y || st->width < 16) return 0;
  const transform* t = st->transforms + 1;
  int first = (y >> t->bits) * t->xsize;
  int last = (((y + 3) >> t->bits) + 1) * t->xsize;
  int m = (t->data[first] >> 8) & 15;
  for (int i = first + 1; i < last; i++)
    if (((t->data[i] >> 8) & 15) != m) return 0;
  switch (m) {
    case 11:
      gray_diagonal(st, y, 11);
      break;
    case 12:
      gray_diagonal(st, y, 12);
      break;
    case 13:
      gray_diagonal(st, y, 13);
      break;
    case 7:
      gray_diagonal(st, y, 7);
      break;
    default:
      return 0;
  }
  return 1;
}

static void gray_row(state* st, int y) {
  const int w = st->width;
  const transform* t = &st->transforms[1];
  const uint32_t* codes = t->data + (size_t)(y >> t->bits) * t->xsize;
  const uint32_t* in = st->pixels + (size_t)y * w;
  uint8_t* out = (uint8_t*)st->pred_rows + (size_t)(y & 1) * (w + 1);
  uint8_t* up = (uint8_t*)st->pred_rows + (size_t)((y & 1) ^ 1) * (w + 1);
  const int tile = 1 << t->bits;
  int left = 0;
  if (!y) {
    for (int x = 0; x < w; x++)
      out[x] = (uint8_t)(left += ((in[x] >> 8) & 255));
  } else {
    out[0] = (uint8_t)(up[0] + (in[0] >> 8));
    up[w] = out[0];  // VP8L substitutes first of current row at the right edge.
    for (int start = 0; start < w; start += tile) {
      const int mode = (int)((codes[start >> t->bits] >> 8) & 15);
      const int end = start + tile < w ? start + tile : w;
      const int begin = start == 0 ? 1 : start;
      left = out[begin - 1];
#define GRAY(P)                                  \
  do {                                           \
    for (int x = begin; x < end; x++) {          \
      left = (int)(uint8_t)((in[x] >> 8) + (P)); \
      out[x] = (uint8_t)left;                    \
    }                                            \
  } while (0)
      switch (mode) {
        case 1:
          GRAY(left);
          break;
        case 2:
          GRAY(up[x]);
          break;
        case 3:
          GRAY(up[x + 1]);
          break;
        case 4:
          GRAY(up[x - 1]);
          break;
        case 5:
          GRAY(gray_avg(gray_avg(left, up[x + 1]), up[x]));
          break;
        case 6:
          GRAY(gray_avg(left, up[x - 1]));
          break;
        case 7:
          GRAY(gray_avg(left, up[x]));
          break;
        case 8:
          GRAY(gray_avg(up[x - 1], up[x]));
          break;
        case 9:
          GRAY(gray_avg(up[x], up[x + 1]));
          break;
        case 10:
          GRAY(gray_avg(gray_avg(left, up[x - 1]), gray_avg(up[x], up[x + 1])));
          break;
        case 11:
          GRAY(gray_select(left, up[x], up[x - 1]));
          break;
        case 12:
          GRAY(clip255(left + up[x] - up[x - 1]));
          break;
        case 13:
          GRAY(gray_half(left, up[x], up[x - 1]));
          break;
        default:
          GRAY(0);
          break;
      }
#undef GRAY
    }
  }
  gray_output(st, y, out);
}

/* Writes rows [st->next_row, end_row) of the main image: the inverse
 * transforms in reverse order, then RGBA output. The decoded pixels stay
 * untouched, since later copies refer to them. */
/* For top, Select and clamped-gradient predictors, a zero-residual
 * row must equal its predecessor. The first column is predicted from
 * above. At every later position left equals top-left by induction,
 * so all three modes select the pixel above. */
static int may_repeat(const state* st) {
  if (st->num_transforms != 1 &&
      !(st->num_transforms == 2 &&
        st->transforms[0].type == SUBTRACT_GREEN_TRANSFORM))
    return 0;
  const transform* t = st->transforms + st->num_transforms - 1;
  if (t->type != PREDICTOR_TRANSFORM || st->width < 8) return 0;
  const int count = t->xsize * ((st->height + (1 << t->bits) - 1) >> t->bits);
  for (int j = 0; j < count; ++j) {
    const unsigned mode = (t->data[j] >> 8) & 15;
    if (mode != 2 && mode != 11 && mode != 12) return 0;
  }
  return 1;
}

static int zero_row(const uint32_t* p, int w) {
  if (p[0] || p[w - 1]) return 0;
  uint32x4_t v = vdupq_n_u32(0);
  int x = 0;
  for (; x + 4 <= w; x += 4) v = vorrq_u32(v, vld1q_u32(p + x));
  if (vmaxvq_u32(v)) return 0;
  for (; x < w; ++x)
    if (p[x]) return 0;
  return 1;
}

static void repeat_row(state* st, int y) {
  const int w = st->width;
  uint8_t* dest = st->rgba + (size_t)y * st->stride;
  memcpy(dest, dest - st->stride, 4 * w);
  uint8_t* hist = (uint8_t*)st->pred_rows;
  const int stride = st->gray ? w + 1 : 4 * w;
  memcpy(hist + (y & 1) * stride, hist + ((y + 1) & 1) * stride,
         st->gray ? w : 4 * w);
}

/* With top prediction, the color transform commutes with addition
 * modulo 256. Accumulate final pixels down the columns, keeping only
 * the last RGBA vector. The first row still uses the left predictor. */
static int top_only(const state* st) {
  if (st->num_transforms != 2 ||
      st->transforms[0].type != SUBTRACT_GREEN_TRANSFORM ||
      st->transforms[1].type != PREDICTOR_TRANSFORM || st->width < 8)
    return 0;
  const transform* t = st->transforms + 1;
  const int count = t->xsize * ((st->height + (1 << t->bits) - 1) >> t->bits);
  for (int j = 0; j < count; ++j)
    if (((t->data[j] >> 8) & 15) != 2) return 0;
  return 1;
}

static void top_rows(state* st, int end) {
  int first = st->next_row;
  if (!first && end) {
    inverse_predictor_row(st->transforms + 1, 0, st->width, st->pixels, NULL,
                          st->tmp);
    write_rgba_row(st->width, st->tmp, st->rgba, 1);
    first = 1;
  }

  const size_t stride = st->stride;
  const int w = st->width;
  int y = first;
  const uint8x16_t rb = {2, 1, 0, 3, 6, 5, 4, 7, 10, 9, 8, 11, 14, 13, 12, 15};
  const uint8x16_t green = {1, 255, 1, 255, 5,  255, 5,  255,
                            9, 255, 9, 255, 13, 255, 13, 255};
  for (; y < end;) {
    int x = 0;
    const uint32_t* in = st->pixels + (size_t)y * w;
    if (y + 4 <= end) {
      for (; x + 4 <= w; x += 4) {
        uint8x16_t sum = vld1q_u8(st->rgba + (size_t)(y - 1) * stride + 4 * x);
#pragma clang loop unroll(full)
        for (int k = 0; k < 4; k++) {
          const uint8x16_t p =
              vld1q_u8((const uint8_t*)(in + (size_t)k * w + x));
          const uint8x16_t v =
              vaddq_u8(vqtbl1q_u8(p, rb), vqtbl1q_u8(p, green));
          sum = vaddq_u8(sum, v);
          vst1q_u8(st->rgba + (size_t)(y + k) * stride + 4 * x, sum);
        }
      }
    }
    const int take = y + 4 <= end ? 4 : 1;
    for (int k = 0; k < take; ++k) {
      uint8_t* dst = st->rgba + (size_t)(y + k) * stride;
      const uint8_t* up = dst - stride;
      int q = x;
      for (; q + 4 <= w; q += 4) {
        const uint8x16_t p = vld1q_u8((const uint8_t*)(in + (size_t)k * w + q));
        const uint8x16_t v = vaddq_u8(vqtbl1q_u8(p, rb), vqtbl1q_u8(p, green));
        vst1q_u8(dst + 4 * q, vaddq_u8(vld1q_u8(up + 4 * q), v));
      }
      for (; q < w; q++) {
        const uint32_t v = in[(size_t)k * w + q];
        dst[4 * q] = up[4 * q] + (v >> 16) + (v >> 8);
        dst[4 * q + 1] = up[4 * q + 1] + (v >> 8);
        dst[4 * q + 2] = up[4 * q + 2] + v + (v >> 8);
        dst[4 * q + 3] = up[4 * q + 3] + (v >> 24);
      }
    }
    y += take;
  }
  st->next_row = end;
}

static void process_rows(state* st, int end_row) {
  if (st->top) {
    top_rows(st, end_row);
    return;
  }
  WLL_TIMER_START(timer);
  for (int y = st->next_row; y < end_row; ++y) {
    if (st->may_repeat && y &&
        zero_row(st->pixels + (size_t)y * st->xsize, st->xsize)) {
      repeat_row(st, y);
      continue;
    }
    if (st->gray) {
      if (y + 4 <= end_row && gray_four(st, y))
        y += 3;
      else
        gray_row(st, y);
      continue;
    }
    if (y + 4 <= end_row && mixed_four(st, y, st->width)) {
      y += 3;
      continue;
    }
    if (y + 12 <= end_row && st->width >= 64 && four_eligible(st, y + 0) &&
        four_eligible(st, y + 4) && four_eligible(st, y + 8)) {
      select_twelve(st, y, st->width);
      y += 11;
      continue;
    }
    if (y + 4 <= end_row && four_eligible(st, y)) {
      select_four(st, y, st->width);
      y += 3;
      continue;
    }
    const uint32_t* row = st->pixels + (size_t)y * (size_t)st->xsize;
    int add_green = 0;
    for (int i = st->num_transforms - 1; i >= 0; --i) {
      const transform* t = &st->transforms[i];
      const int width = t->width;
      if (t->type == CROSS_COLOR_TRANSFORM) {
        inverse_cross_color_row(t, y, width, row, st->tmp);
        row = st->tmp;
      } else if (t->type == SUBTRACT_GREEN_TRANSFORM) {
        if (i == 0) {
          add_green = 1; /* done while writing the output */
        } else {
          add_green_row(width, row, st->tmp);
          row = st->tmp;
        }
      } else if (t->type == COLOR_INDEXING_TRANSFORM) {
        if (i == 0) {
          palette_row(t, row, st->rgba + (size_t)y * st->stride);
          row = NULL;
          break;
        }
        /* The output is wider than the input, which may be tmp. */
        inverse_color_indexing_row(t, width, row, st->tmp2);
        row = st->tmp2;
      } else {
        /* The predictor's output rows are its inputs for the next row. */
        uint32_t* out = st->pred_rows + (size_t)(y & 1) * (size_t)width;
        const uint32_t* up =
            y > 0 ? st->pred_rows + (size_t)((y - 1) & 1) * (size_t)width
                  : NULL;
        inverse_predictor_row(t, y, width, row, up, out);
        row = out;
      }
    }
    if (row)
      write_rgba_row(st->width, row, st->rgba + (size_t)y * st->stride,
                     add_green);
  }
  st->next_row = end_row;
  WLL_TIMER_LAP(timer, WLL_T_D_ROWS);
}

/* ------------------------------------------------------------------------ */
/* Container and header */

static uint32_t le32(const uint8_t* p) {
  return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
         (uint32_t)p[3] << 24;
}

/* Finds the VP8L bitstream in a WebP file (or a bare VP8L stream) and reads
 * its dimensions. */
static wll_status parse_header(const uint8_t* data, size_t size,
                               const uint8_t** vp8l, size_t* vp8l_size,
                               int* width, int* height) {
  int canvas_width = 0, canvas_height = 0; /* of a VP8X header */
  if (data == NULL) return WLL_ERR_INVALID_ARG;
  if (size >= 12 && memcmp(data, "RIFF", 4) == 0 &&
      memcmp(data + 8, "WEBP", 4) == 0) {
    /* As libwebp: the RIFF payload holds at least a chunk header and fits
     * the data, and chunks lie within it. */
    const uint32_t riff_size = le32(data + 4);
    if (riff_size < 12 || riff_size > size - 8) return WLL_ERR_INVALID_DATA;
    size = (size_t)riff_size + 8;
    size_t p = 12;
    if (memcmp(data + p, "VP8X", 4) == 0) {
      /* Extended format: a VP8X chunk, then optional chunks (metadata,
       * which is skipped) up to the image chunk. */
      if (le32(data + p + 4) != 10 || size - p < 18) {
        return WLL_ERR_INVALID_DATA;
      }
      if (le32(data + p + 8) & 0x02) return WLL_ERR_UNSUPPORTED; /* anim */
      canvas_width = 1 + (int)(le32(data + p + 12) & 0xffffff);
      canvas_height = 1 + (int)(le32(data + p + 14) >> 8);
      p += 18;
      for (;;) {
        if (size - p < 8) return WLL_ERR_INVALID_DATA;
        if (memcmp(data + p, "VP8 ", 4) == 0 ||
            memcmp(data + p, "VP8L", 4) == 0) {
          break;
        }
        /* Payloads are padded to an even size. */
        const uint64_t chunk = (8 + (uint64_t)le32(data + p + 4) + 1) & ~1ull;
        if (chunk > size - p) return WLL_ERR_INVALID_DATA;
        p += (size_t)chunk;
      }
    }
    if (size - p < 8) return WLL_ERR_INVALID_DATA;
    if (memcmp(data + p, "VP8 ", 4) == 0) return WLL_ERR_UNSUPPORTED;
    if (memcmp(data + p, "VP8L", 4) == 0) {
      const uint32_t chunk_size = le32(data + p + 4);
      /* With VP8X the chunk counts with its padding, as optional chunks. */
      const uint64_t need = canvas_width != 0
                                ? (8 + (uint64_t)chunk_size + 1) & ~1ull
                                : 8 + (uint64_t)chunk_size;
      if (need > size - p) return WLL_ERR_INVALID_DATA;
      /* Only the declared payload belongs to the entropy decoder. */
      data += p + 8;
      size = chunk_size;
    } else {
      /* As libwebp: without a chunk header (and VP8X), the rest is a bare
       * bitstream. */
      data += p;
      size -= p;
    }
  } else if (size >= 8 && memcmp(data, "VP8 ", 4) == 0) {
    return WLL_ERR_UNSUPPORTED;
  } else if (size >= 8 && memcmp(data, "VP8L", 4) == 0) {
    /* As libwebp: an image chunk without a RIFF header. */
    if (le32(data + 4) > size - 8) return WLL_ERR_INVALID_DATA;
    size = le32(data + 4);
    data += 8;
  }
  if (size < 5 || data[0] != 0x2f || (data[4] >> 5) != 0) {
    /* Not VP8L. A bare lossy (VP8) key frame has a start code after its
     * 3-byte tag. */
    if (size >= 6 && data[3] == 0x9d && data[4] == 0x01 && data[5] == 0x2a) {
      return WLL_ERR_UNSUPPORTED;
    }
    return WLL_ERR_INVALID_DATA;
  }
  const uint32_t bits = le32(data + 1);
  *width = (int)(bits & 0x3fff) + 1;
  *height = (int)((bits >> 14) & 0x3fff) + 1;
  if (canvas_width != 0 &&
      (canvas_width != *width || canvas_height != *height)) {
    return WLL_ERR_INVALID_DATA;
  }
  *vp8l = data;
  *vp8l_size = size;
  return WLL_OK;
}

wll_status wll_get_info(const uint8_t* data, size_t size, int* width,
                        int* height) {
  const uint8_t* vp8l;
  size_t vp8l_size;
  int w, h;
  const wll_status st = parse_header(data, size, &vp8l, &vp8l_size, &w, &h);
#ifdef QUICKWEBP_VP8
  if (st == WLL_ERR_UNSUPPORTED) return qw_vp8_info(data, size, width, height);
#endif
  if (st != WLL_OK) return st;
  if (width != NULL) *width = w;
  if (height != NULL) *height = h;
  return WLL_OK;
}

/* ------------------------------------------------------------------------ */

/* These arrays keep their contents and capacity across calls. They are
 * charged to the same budget as the general-purpose cached work blocks. */
static void release_arrays(wll_decoder* dec) {
  wll_mem_discard(&dec->mem, dec->tables.entries);
  wll_mem_discard(&dec->mem, dec->scratch.entries);
  wll_mem_discard(&dec->mem, dec->groups);
  wll_mem_discard(&dec->mem, dec->pairs);
  wll_mem_discard(&dec->mem, dec->rows);
  dec->tables = (htables){.mem = &dec->mem};
  dec->scratch = (htables){.mem = &dec->mem};
  dec->groups = NULL;
  dec->pairs = dec->rows = NULL;
  dec->groups_cap = dec->pairs_cap = dec->rows_cap = 0;
}

static void trim(wll_decoder* dec) {
  if (dec->mem.allocated > dec->mem.limit) release_arrays(dec);
}

static dispatch_queue_t row_queue(wll_decoder* dec) {
  if (!dec->row_queue)
    dec->row_queue = dispatch_queue_create(
        "vp8l.rows", dispatch_queue_attr_make_with_qos_class(
                         DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INITIATED, 0));
  return dec->row_queue;
}

#ifdef QUICKWEBP_VP8
#include "alpha_mask.h"
#endif

static wll_status decode_vp8l(wll_decoder* dec, const uint8_t* vp8l,
                              size_t vp8l_size, size_t start, uint8_t* rgba,
                              int width, int height, size_t stride) {
#ifdef QUICKWEBP_VP8
  uint8_t* mask_dst = NULL;
#endif
  state st;
  memset(&st, 0, sizeof(st));
  wll_status status = WLL_OK;
  st.width = width;
  st.height = height;
  st.dec = dec;
  st.rgba = rgba;
  st.stride = stride;
  st.br = (bitreader){.data = vp8l, .size = vp8l_size, .pos = start};
  dec->tables.size = 0;
  uint32_t* used = NULL;   /* tiles per group */
  uint64_t* pixels = NULL; /* pixels per group */

  /* Transforms, each type at most once. Color indexing narrows the image
   * (several indices per pixel) for the transforms after it. */
  unsigned seen = 0;
  int xsize = width;
  while (br_read(&st.br, 1)) {
    const int type = (int)br_read(&st.br, 2);
    if (seen & (1u << type)) {
      status = WLL_ERR_INVALID_DATA;
      goto done;
    }
    seen |= 1u << type;
    transform* t = &st.transforms[st.num_transforms++];
    t->type = type;
    t->width = xsize;
    if (type == COLOR_INDEXING_TRANSFORM) {
      const int num_colors = (int)br_read(&st.br, 8) + 1;
      t->bits = num_colors > 16  ? 0
                : num_colors > 4 ? 1
                : num_colors > 2 ? 2
                                 : 3;
      uint32_t* colors;
      status = decode_sub_image(&st, num_colors, 1, &colors);
      if (status != WLL_OK) goto done;
      /* Delta-coded; indices past the colors give 0, as in libwebp. */
      t->data = (uint32_t*)wll_mem_calloc(&dec->mem,
          256u << (t == st.transforms ? t->bits : 0), sizeof(uint32_t));
      if (t->data == NULL) {
        wll_mem_free(&dec->mem, colors);
        status = WLL_ERR_OUT_OF_MEMORY;
        goto done;
      }
      t->data[0] = colors[0];
      for (int i = 1; i < num_colors; ++i) {
        t->data[i] = add_pixels(colors[i], t->data[i - 1]);
      }
      wll_mem_free(&dec->mem, colors);
      if (t == st.transforms) expand_palette(t);
      xsize = (xsize + (1 << t->bits) - 1) >> t->bits;
    } else if (type != SUBTRACT_GREEN_TRANSFORM) {
      t->bits = (int)br_read(&st.br, 3) + 2;
      t->xsize = (xsize + (1 << t->bits) - 1) >> t->bits;
      status = decode_sub_image(
          &st, t->xsize, (height + (1 << t->bits) - 1) >> t->bits, &t->data);
      if (status != WLL_OK) goto done;
    }
  }
  st.xsize = xsize;
  const int cache_bits = read_cache_bits(&st.br);
  if (cache_bits < 0) {
    status = WLL_ERR_INVALID_DATA;
    goto done;
  }

  /* Meta prefix codes. */
  int num_groups = 1, num_used = 1;
  if (br_read(&st.br, 1)) {
    st.meta_bits = (int)br_read(&st.br, 3) + 2;
    st.meta_xsize = (xsize + (1 << st.meta_bits) - 1) >> st.meta_bits;
    const int meta_ysize = (height + (1 << st.meta_bits) - 1) >> st.meta_bits;
    status = decode_sub_image(&st, st.meta_xsize, meta_ysize, &st.meta);
    if (status != WLL_OK) goto done;
    const size_t tiles = (size_t)st.meta_xsize * (size_t)meta_ysize;
    for (size_t i = 0; i < tiles; ++i) {
      st.meta[i] = (st.meta[i] >> 8) & 0xffff;
      if ((int)st.meta[i] >= num_groups) num_groups = (int)st.meta[i] + 1;
    }
    used = (uint32_t*)wll_mem_calloc(&dec->mem, (size_t)num_groups,
                                      sizeof(*used));
    if (used == NULL) {
      status = WLL_ERR_OUT_OF_MEMORY;
      goto done;
    }
    num_used = 0;
    for (size_t i = 0; i < tiles; ++i) num_used += used[st.meta[i]]++ == 0;
    if (num_groups == 1) {
      wll_mem_free(&dec->mem, st.meta);
      st.meta = NULL;
    }
  }
  {
    /* With many groups (which alternate along each row) smaller tables
     * keep more of them in the CPU caches. */
    const int many = num_used > 4;
    const int r =
        read_groups(&st, num_groups, used, many ? 9 : 10, cache_bits,
                    used || (size_t)xsize * height >= PAIR_MIN_PIXELS);
    if (r <= 0) {
      status = r < 0 ? WLL_ERR_OUT_OF_MEMORY : WLL_ERR_INVALID_DATA;
      goto done;
    }
    /* Pixels per group (tiles at the edges count fully). */
    pixels = (uint64_t*)wll_mem_alloc(&dec->mem,
                                      (size_t)num_groups * sizeof(*pixels));
    if (pixels == NULL) {
      status = WLL_ERR_OUT_OF_MEMORY;
      goto done;
    }
    for (int i = 0; i < num_groups; ++i) {
      pixels[i] = used != NULL ? (uint64_t)used[i] << (2 * st.meta_bits)
                               : (uint64_t)xsize * (uint64_t)height;
    }
    if (num_groups == 1) {
      const hcode* c = dec->groups[0].codes;
      if (c[GREEN].byte && !c[RED].root_bits && !c[BLUE].root_bits &&
          !c[ALPHA].root_bits)
        st.raw = GREEN_BYTES;
      if (c[GREEN].byte && c[RED].byte && c[BLUE].byte) {
        if (c[ALPHA].byte)
          st.raw = RGBA_BYTES;
        else if (!c[ALPHA].root_bits)
          st.raw = RGB_BYTES;
      }
      if (!st.raw && c[GREEN].direct && c[RED].direct && c[BLUE].direct &&
          c[ALPHA].direct && c[GREEN].root_bits >= 7 && c[RED].root_bits >= 7 &&
          c[BLUE].root_bits >= 7 &&
          (dec->workers == 1 || (size_t)xsize * height < 65536))
        st.raw = SHORT_TREES;
    }
    const int skip_pairs =
        st.raw || (num_groups == 1 && st.br.size < st.br.pos + 256);
    if (!finish_groups(dec, num_groups, pixels,
                       skip_pairs ? 0
                       : many     ? MANY_PAIR_BITS
                                  : PAIR_BITS)) {
      status = WLL_ERR_OUT_OF_MEMORY;
      goto done;
    }
#ifdef QUICKWEBP_VP8
    if (!start) {
      // Only ALPH starts at offset zero. For transforms or color caches
      // requiring the complete pixel, fall back to the full decoder.
      const int direct =
          cache_bits ? -1 : mask_pixels(&st, xsize, height, num_groups, pixels);
      if (direct >= 0) {
        status = direct ? WLL_OK : WLL_ERR_INVALID_DATA;
        goto done;
      }
      uint8_t* tmp = wll_mem_alloc(&dec->mem, (size_t)width * height * 4);
      if (!tmp) {
        status = WLL_ERR_OUT_OF_MEMORY;
        goto done;
      }
      mask_dst = rgba;
      st.rgba = rgba = tmp;
    }
#endif
    st.top = top_only(&st);
    st.gray = gray_eligible(&st, num_groups, pixels);
    st.may_repeat = st.br.size <= (size_t)xsize * height && may_repeat(&st);
  }

  /* Pixels. */
  {
    const size_t n = (size_t)xsize * (size_t)height;
    uint32_t color;
    const int fixed = !st.meta && single_literal(dec->groups, &color);
    if (fixed && !st.num_transforms) {
      if (br_overrun(&st.br)) {
        status = WLL_ERR_INVALID_DATA;
        goto done;
      }
      const uint32_t v = to_rgba(color);
      if (stride == 4 * (size_t)width)
        fill_color(rgba, n, v);
      else
        for (int y = 0; y < height; ++y)
          fill_color(rgba + (size_t)y * stride, width, v);
      status = WLL_OK;
      goto done;
    }
    if (st.raw >= GREEN_BYTES && st.raw <= RGBA_BYTES &&
        !(bit_offset(&st.br) & 7) && stride == (size_t)width * 4 &&
        (st.num_transforms == 0 ||
         (st.num_transforms == 1 &&
          st.transforms[0].type == SUBTRACT_GREEN_TRANSFORM))) {
      status = byte_output(&st, n) ? WLL_OK : WLL_ERR_INVALID_DATA;
      goto done;
    }
    const size_t rows = (st.num_transforms == 2   ? 16
                         : st.num_transforms == 3 ? 12
                                                  : 8) *
                        (size_t)width;
    st.pixels = (uint32_t*)wll_mem_alloc(&dec->mem, n * sizeof(uint32_t));
    if (rows > dec->rows_cap) {
      uint32_t* buf = (uint32_t*)wll_mem_resize(
          &dec->mem, dec->rows, rows * sizeof(uint32_t));
      if (!buf) {
        status = WLL_ERR_OUT_OF_MEMORY;
        goto done;
      }
      dec->rows = buf;
      dec->rows_cap = rows;
    }
    if (st.pixels == NULL || dec->rows == NULL) {
      status = WLL_ERR_OUT_OF_MEMORY;
      goto done;
    }
    st.tmp = dec->rows;
    st.tmp2 = dec->rows + width;
    st.pred_rows = dec->rows + 2 * (size_t)width;
    if (st.raw >= GREEN_BYTES && st.raw <= RGBA_BYTES) {
      const int valid = st.raw == RGBA_BYTES  ? byte_pixels(&st, n, 4)
                        : st.raw == RGB_BYTES ? byte_pixels(&st, n, 3)
                                              : byte_pixels(&st, n, 1);
      if (!valid) {
        status = WLL_ERR_INVALID_DATA;
        goto done;
      }
      process_rows(&st, height);
      status = WLL_OK;
      goto done;
    }
    if (st.raw == SHORT_TREES) {
      const int ok = dec->groups[0].alpha_trivial ? direct_literals(&st, n, 0)
                                                  : direct_literals(&st, n, 1);
      if (!ok) {
        status = WLL_ERR_INVALID_DATA;
        goto done;
      }
      process_rows(&st, height);
      status = WLL_OK;
      goto done;
    }
    if (fixed) {
      if (br_overrun(&st.br)) {
        status = WLL_ERR_INVALID_DATA;
        goto done;
      }
      fill_color((uint8_t*)st.pixels, n, color);
      process_rows(&st, height);
      status = WLL_OK;
      goto done;
    }
    cache_start(&st, cache_bits);
    if (dec->workers > 1 && n >= 16384 && !st.meta && dec->groups[0].pair_tab &&
        st.br.pos < st.br.size && st.br.size - st.br.pos >= 8192 &&
        (st.br.size - st.br.pos) * 8 > n * 3) {
      int parts = (int)(n / 8192) + 1;
      if (parts > dec->workers) parts = dec->workers;
      size_t max_bytes = (st.br.size - st.br.pos) / 1024;
      if ((size_t)parts > max_bytes) parts = (int)max_bytes;
      if (parts < 2) parts = 2;
      /* When every copy repeats the previous pixel and there is no
       * cache, only leading repeats are unresolved. Spend more of the
       * staging area on literals. Exhaustion restarts at a verified token. */
      const group* root = dec->groups;
      const int repeats = !cache_bits && !root->codes[DIST].root_bits &&
                          root->tab[DIST][0].value == 1;
      size_t cap = (repeats ? 2 * n / parts : n * 3 / (2 * parts)) + 1024;
      size_t logs = cache_bits ? n / parts : repeats ? 32 : n / (8 * parts);
      /* The serial decoder remains available if the staging area would
       * be too large, or if a suffix exhausts its own per-part log. */
      const size_t budget = (size_t)256 << 20;
      const size_t bytes = (parts - 1) * (cap + 2 * logs) * sizeof(uint32_t);
      uint32_t* workspace =
          bytes <= budget ? wll_mem_alloc(&dec->mem, bytes) : NULL;
      if (workspace) {
        if (n >= 81920 && parts >= 3) {
          st.queue = row_queue(dec);
        }
        const int joined = split_pixels(
            &st, n, parts, easy_prediction(&st) ? 5 : 18, workspace, cap, logs);
        if (st.queue)
          dispatch_sync(st.queue, ^{
                        });
        wll_mem_free(&dec->mem, workspace);
        if (!joined) {
          status = WLL_ERR_INVALID_DATA;
          goto done;
        }
        process_rows(&st, height);
        status = WLL_OK;
        goto done;
      }
    }
    if (dec->workers > 1 && n >= 32768 && st.br.size >= 1024 && height >= 32 &&
        (st.num_transforms != 1 ||
         st.transforms[0].type != COLOR_INDEXING_TRANSFORM)) {
      st.queue = row_queue(dec);
      st.batch = height >= 192 ? 48 : 4 * ((height + 15) / 16);
    }
    const int ok =
        dec->multi ? (cache_bits ? multi_run(&st, st.pixels, xsize, height, 1)
                                 : multi_run(&st, st.pixels, xsize, height, 0))
                   : decode_pixels(&st, st.pixels, xsize, height, 1);
    // Drain on both success and failure before returning any scratch memory.
    if (st.queue) {
      dispatch_sync(st.queue, ^{
                    });
    }
    if (!ok) {
      status = WLL_ERR_INVALID_DATA;
      goto done;
    }
    process_rows(&st, height);
  }
  status = WLL_OK;

done:
#ifdef QUICKWEBP_VP8
  if (mask_dst) {
    if (status == WLL_OK) {
      const size_t n = (size_t)width * height;
      size_t i = 0;
      for (; i + 16 <= n; i += 16) {
        const uint8x16x4_t data = vld4q_u8(rgba + 4 * i);
        vst1q_u8(mask_dst + i, data.val[1]);
      }
      for (; i < n; ++i) mask_dst[i] = rgba[4 * i + 1];
    }
    wll_mem_free(&dec->mem, rgba);
  }
#endif
  wll_mem_free(&dec->mem, st.pixels);
  wll_mem_free(&dec->mem, pixels);
  wll_mem_free(&dec->mem, used);
  wll_mem_free(&dec->mem, st.meta);
  for (int i = 0; i < st.num_transforms; ++i) wll_mem_free(&dec->mem, st.transforms[i].data);
  trim(dec);
  return status;
}

#ifdef QUICKWEBP_VP8
wll_status qw_decode_mask(wll_decoder* dec, int workers, const uint8_t* data,
                          size_t size, uint8_t* mask, int width, int height) {
  const int saved = dec->workers;
  dec->workers = workers;
  const wll_status st =
      decode_vp8l(dec, data, size, 0, mask, width, height, (size_t)width * 4);
  dec->workers = saved;
  return st;
}
#endif

static wll_status decode(wll_decoder* dec, const uint8_t* data, size_t size,
                         uint8_t* rgba, int width, int height, size_t stride) {
  const uint8_t* vp8l;
  size_t bytes;
  int w, h;
  wll_status status = parse_header(data, size, &vp8l, &bytes, &w, &h);
#ifdef QUICKWEBP_VP8
  if (status == WLL_ERR_UNSUPPORTED) {
    status = qw_vp8_decode(dec, &dec->mem, dec->workers, data, size, rgba,
                           width, height, stride);
    trim(dec);
    return status;
  }
#endif
  if (status != WLL_OK) return status;
  if (!rgba || w != width || h != height || stride < (size_t)width * 4 ||
      stride > SIZE_MAX / (size_t)height)
    return WLL_ERR_INVALID_ARG;
  return decode_vp8l(dec, vp8l, bytes, 5, rgba, w, h, stride);
}

wll_decoder* wll_decoder_new(void) {
  wll_decoder* dec = (wll_decoder*)calloc(1, sizeof(wll_decoder));
  if (dec != NULL) {
    wll_mem_init(&dec->mem, WLL_DEFAULT_CACHE_LIMIT);
    dec->mem.budget = WLL_DEFAULT_MAX_WORKSPACE_BYTES;
    dec->tables.mem = dec->scratch.mem = &dec->mem;
    dec->max_pixels = WLL_DEFAULT_MAX_PIXELS;
    dec->max_input = WLL_DEFAULT_MAX_INPUT_BYTES;
    dec->workers = MAX_PARTS;
  }
  return dec;
}

wll_status wll_decoder_set_limits(wll_decoder* dec, size_t max_pixels,
                                  size_t max_input_bytes,
                                  size_t max_workspace_bytes) {
  if (!dec || !max_pixels || !max_input_bytes || !max_workspace_bytes)
    return WLL_ERR_INVALID_ARG;
  if (max_workspace_bytes < dec->mem.allocated) {
    release_arrays(dec);
    wll_mem_release(&dec->mem);
  }
  dec->max_pixels = max_pixels;
  dec->max_input = max_input_bytes;
  dec->mem.budget = max_workspace_bytes;
  return WLL_OK;
}

wll_status wll_decoder_set_cache_limit(wll_decoder* dec, size_t bytes) {
  if (dec == NULL) return WLL_ERR_INVALID_ARG;
  wll_mem_set_limit(&dec->mem, bytes);
  trim(dec);
  return WLL_OK;
}

void wll_decoder_free(wll_decoder* dec) {
  if (dec == NULL) return;
  if (dec->row_queue) dispatch_release(dec->row_queue);
  wll_mem_release(&dec->mem);
  release_arrays(dec);
  free(dec);
}

wll_status wll_decoder_decode(wll_decoder* dec, const uint8_t* data,
                              size_t size, uint8_t* rgba, int width, int height,
                              size_t stride) {
  if (!dec || !data || !rgba || width < 1 || height < 1 ||
      width > WLL_MAX_DIMENSION || height > WLL_MAX_DIMENSION ||
      stride < (size_t)width * 4 || stride > SIZE_MAX / (size_t)height)
    return WLL_ERR_INVALID_ARG;
  if (size > dec->max_input || (size_t)width * height > dec->max_pixels)
    return WLL_ERR_LIMIT;
#ifdef WLL_TIMING
  /* Everything but the row processing counts as entropy decoding. */
  const double rows = wll_timing[WLL_T_D_ROWS];
  WLL_TIMER_START(timer);
#endif
  const int workers = dec->workers;
  wll_status st;
  for (int attempt = 0; ; ++attempt) {
    dec->mem.exceeded = 0;
    st = decode(dec, data, size, rgba, width, height, stride);
    if (!dec->mem.exceeded ||
        (st != WLL_ERR_OUT_OF_MEMORY && st != WLL_ERR_LIMIT))
      break;
    /* A cached array, a row ring or a VP8 lookup table may have fit while
     * starving a subsequent required allocation (notably compressed alpha).
     * Retry once with a fresh cache, no optional table and one worker. */
    release_arrays(dec);
    wll_mem_release(&dec->mem);
    st = WLL_ERR_LIMIT;
    if (attempt) break;
    dec->workers = 1;
    dec->mem.skip_optional = 1;
  }
  dec->workers = workers;
  dec->mem.skip_optional = 0;
#ifdef WLL_TIMING
  WLL_TIMER_LAP(timer, WLL_T_D_ENTROPY);
  wll_timing[WLL_T_D_ENTROPY] -= wll_timing[WLL_T_D_ROWS] - rows;
#endif
  return st;
}

wll_status wll_decoder_decode_alloc(wll_decoder* dec, const uint8_t* data,
                                    size_t size, uint8_t** rgba, int* width,
                                    int* height) {
  int w, h;
  if (!rgba) return WLL_ERR_INVALID_ARG;
  *rgba = NULL;
  if (!dec || !data) return WLL_ERR_INVALID_ARG;
  if (size > dec->max_input) return WLL_ERR_LIMIT;
  wll_status status = wll_get_info(data, size, &w, &h);
  if (status != WLL_OK) return status;
  if ((size_t)w * h > dec->max_pixels) return WLL_ERR_LIMIT;
  uint8_t* out = (uint8_t*)malloc((size_t)w * h * 4);
  if (!out) return WLL_ERR_OUT_OF_MEMORY;
  status = wll_decoder_decode(dec, data, size, out, w, h, (size_t)w * 4);
  if (status != WLL_OK) {
    free(out);
    return status;
  }
  *rgba = out;
  if (width) *width = w;
  if (height) *height = h;
  return WLL_OK;
}

wll_status wll_decode_rgba(const uint8_t* data, size_t size, uint8_t** rgba,
                           int* width, int* height) {
  if (!rgba) return WLL_ERR_INVALID_ARG;
  *rgba = NULL;
  wll_decoder* dec = wll_decoder_new();
  if (!dec) return WLL_ERR_OUT_OF_MEMORY;
  const wll_status st =
      wll_decoder_decode_alloc(dec, data, size, rgba, width, height);
  wll_decoder_free(dec);
  return st;
}

wll_status wll_decoder_set_threads(wll_decoder* dec, int threads) {
  if (!dec || threads < 0 || threads > MAX_PARTS) return WLL_ERR_INVALID_ARG;
  dec->workers = threads ? threads : MAX_PARTS;
  return WLL_OK;
}
