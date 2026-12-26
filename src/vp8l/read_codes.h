/* SPDX-License-Identifier: Apache-2.0 */
/* Prefix codes in the VP8L stream. See RFC 9649, sections 3.6 and 3.7. */
#ifndef QUICKWEBP_READ_CODES_H
#define QUICKWEBP_READ_CODES_H
#include <string.h>
#include "core/frame.h"
#include "core/parallel.h"

enum { ROOT = 9, MAX_ALPHABET = 280 + 2048 };
_Static_assert(MAX_ALPHABET <= 4096, "A packed code has twelve symbol bits");

typedef struct {
  const uint8_t *src;
  size_t bit, end, tail_bit;
  uint64_t tail;
  int cut; /* the last error was the end of the data */
} Bits;

static inline Bits start_bits(const uint8_t *src, size_t size) {
  const size_t tail = size > 8 ? size - 8 : 0;
  Bits b = {src, 0, size * 8, tail * 8, 0, 0};
  memcpy(&b.tail, src + tail, size - tail);
  return b;
}

/* For data that turns out to be invalid after reading up to `at`. */
static inline qw_status damaged(Bits *b, size_t at) {
  b->cut = at > b->end;
  return QW_ERR_INVALID_DATA;
}

/* Zero-extension is for lookahead only. Every committed position is
 * checked against end, including when a tree consumes no bits. */
static inline uint64_t look(const Bits *b, size_t pos) {
  if (__builtin_expect(pos >= b->tail_bit, 0))
    return pos < b->end ? b->tail >> (pos - b->tail_bit) : 0;
  uint64_t word;
  memcpy(&word, b->src + (pos >> 3), 8);
  return word >> (pos & 7);
}

static inline unsigned take(Bits *b, unsigned n) {
  unsigned v = (unsigned)look(b, b->bit);
  b->bit += n;
  return v & ((1u << n) - 1);
}

/* A leaf stores symbol:24 and consumed bits:8. An interior slot has the
 * 0x80 flag, an offset and the number of bits for a second lookup. */
typedef struct {
  uint32_t *table;
  unsigned mask, depth;
  uint32_t tiny[2];
} Code;

static inline uint32_t lookup(const Code *c, uint64_t word) {
  uint32_t entry = c->table[word & c->mask];
  if (entry & 128) {
    unsigned suffix = (unsigned)(word >> ROOT) & ((1u << (entry & 15)) - 1);
    entry = c->table[(entry >> 8) + suffix];
  }
  return entry;
}

static void code_free(qw_workspace *m, Code *c) {
  if (c->table != c->tiny) qw_drop(m, c->table);
}

static void short_code(Code *c, unsigned a, unsigned b) {
  c->table = c->tiny;
  c->depth = c->mask = a != b;
  c->table[0] = ((a < b ? a : b) << 8) | c->mask;
  c->table[1] = ((a < b ? b : a) << 8) | c->mask;
}

static inline uint32_t reverse_bits(uint32_t x) {
#if defined(__has_builtin)
#if __has_builtin(__builtin_bitreverse32)
  return __builtin_bitreverse32(x);
#endif
#endif
  x = ((x & 0x55555555u) << 1) | ((x >> 1) & 0x55555555u);
  x = ((x & 0x33333333u) << 2) | ((x >> 2) & 0x33333333u);
  x = ((x & 0x0f0f0f0fu) << 4) | ((x >> 4) & 0x0f0f0f0fu);
  return __builtin_bswap32(x);
}

static inline unsigned reverse_code(unsigned code, unsigned len) {
  return reverse_bits(code) >> (32 - len);
}

/* Count the occupied intervals in the full 15-bit code space first.
 * Only after the partition has been verified can it define table sizes. */
static qw_status compile_code(qw_workspace *m, Code *c, const uint16_t *symbols, unsigned count,
                               uint32_t *local, const unsigned hist[16]) {
  unsigned start[16] = {0}, depth = 0;
  /* A single symbol takes no bits. As in libwebp its length may be any. */
  if (count == 1) {
    unsigned i = symbols[0] >> 4;
    short_code(c, i, i);
    return QW_OK;
  }
  unsigned end = 0;
  for (unsigned len = 1; len <= 15; ++len) {
    start[len] = end * 2;
    end = start[len] + hist[len];
    if (end > (1u << len)) return QW_ERR_INVALID_DATA;
    if (hist[len]) depth = len;
  }
  if (end != 32768) return QW_ERR_INVALID_DATA;
  const unsigned head = depth > ROOT ? ROOT : depth;
  unsigned size = 1u << head;
  c->depth = depth;
  c->mask = size - 1;
  /* Longer codes with the same first ROOT bits share a subtable.
   * In canonical order a length occupies one consecutive interval. */
  uint8_t extra[1 << ROOT];
  if (depth > ROOT) {
    /* The complete canonical tree covers every remaining root slot
     * from the first longer prefix to the end of the root table. */
    for (unsigned n = 1; n <= depth - ROOT; ++n) {
      unsigned a = start[ROOT + n], b = a + hist[ROOT + n];
      if (a < b) memset(extra + (a >> n), n, ((b - 1) >> n) + 1 - (a >> n));
    }
    for (unsigned i = start[ROOT + 1] >> 1; i <= c->mask; ++i)
      size += 1u << extra[i];
  }
  /* local is the 128 slots for code-length symbols (depth <= 7). */
  c->table = local ? local : size <= 2 ? c->tiny : qw_scratch(m, size * sizeof(uint32_t));
  if (!c->table) return QW_ERR_OUT_OF_MEMORY;
  if (depth > ROOT) {
    unsigned off = 1u << ROOT;
    for (unsigned i = start[ROOT + 1] >> 1; i <= c->mask; ++i) {
      c->table[reverse_code(i, ROOT)] = (off << 8) | 128 | extra[i];
      off += 1u << extra[i];
    }
  }
  for (unsigned j = 0; j < count; ++j) {
    unsigned len = symbols[j] & 15, i = symbols[j] >> 4;
    unsigned index = reverse_code(start[len]++, len);
    unsigned step = 1u << len, slots = 1u << head;
    uint32_t *table = c->table;
    if (len > ROOT) {
      uint32_t branch = table[index & c->mask];
      table += branch >> 8;
      slots = 1u << (branch & 15);
      index >>= ROOT;
      step >>= ROOT;
    }
    for (; index < slots; index += step) table[index] = (i << 8) | len;
  }
  return QW_OK;
}

static qw_status read_code(Bits *b, qw_workspace *m, Code *code, unsigned alphabet) {
  uint64_t header = look(b, b->bit);
  if (header & 1) {
    const unsigned pair = (header >> 1) & 1;
    const unsigned bits = (header & 4) ? 8 : 1;
    const unsigned a = (header >> 3) & ((1u << bits) - 1);
    const unsigned z = pair ? (header >> (3 + bits)) & 255 : a;
    b->bit += 3 + bits + pair * 8;
    if (a >= alphabet || z >= alphabet || b->bit > b->end) return damaged(b, b->bit);
    short_code(code, a, z);
    return QW_OK;
  }

  /* Even an unaligned lookahead includes all 19 three-bit lengths. */
  static const uint8_t order[19] = {
      17, 18, 0, 1, 2, 3, 4, 5, 16, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
  uint8_t rank[19] = {0};
  const unsigned n = 4 + ((header >> 1) & 15);
  uint64_t packed = look(b, b->bit + 5);
  for (unsigned i = 0; i < n; ++i) {
    rank[order[i]] = packed & 7;
    packed >>= 3;
  }
  b->bit += 5 + n * 3;
  unsigned limit = alphabet;
  unsigned sizes = (unsigned)look(b, b->bit);
  if (sizes & 1) {
    unsigned bits = 2 + 2 * ((sizes >> 1) & 7);
    limit = 2 + ((sizes >> 4) & ((1u << bits) - 1));
    b->bit += 4 + bits;
  } else {
    ++b->bit;
  }
  if (b->bit > b->end || limit > alphabet) return damaged(b, b->bit);
  uint32_t pool[128];
  Code meta;
  unsigned hist[16] = {0};
  /* Store only used symbols in canonical order within each length.
   * Four low bits hold the length. Zero runs need no writes. */
  uint16_t symbols[MAX_ALPHABET];
  unsigned count = 0;
  for (unsigned i = 0; i < 19; ++i) {
    hist[rank[i]]++;
    if (rank[i]) symbols[count++] = (uint16_t)((i << 4) | rank[i]);
  }
  if (compile_code(m, &meta, symbols, count, pool, hist) != QW_OK)
    return QW_ERR_INVALID_DATA;
  count = 0;
  memset(hist, 0, sizeof(hist));

  /* The limit counts length instructions, including repetitions, while
   * the alphabet bounds the total number of lengths they expand into. */
  unsigned used = 0, prior = 8;
  size_t at = b->bit;
  size_t checkpoint = at;
  uint64_t buffer = look(b, at);
  while (limit-- && used < alphabet) {
    /* A refill supplies at least 57 bits, including zero extension
     * at the end. An instruction uses at most 7 + 7 bits. */
    if (at - checkpoint > 43) {
      buffer = look(b, at);
      checkpoint = at;
    }
    uint64_t word = buffer >> (at - checkpoint);
    /* The code-length tree has at most seven bits and no subtables. */
    unsigned instr = meta.table[word & meta.mask];
    unsigned bits = instr & 255, op = instr >> 8;
    at += bits;
    if (op < 16) {
      if (op) {
        hist[op]++;
        prior = op;
        symbols[count++] = (uint16_t)((used << 4) | op);
      }
      ++used;
    } else {
      unsigned extra = op == 18 ? 7 : op - 14;
      unsigned times = (op == 18 ? 11 : 3) + ((word >> bits) & ((1u << extra) - 1));
      at += extra;
      if (times > alphabet - used) return damaged(b, at);
      if (op == 16) {
        hist[prior] += times;
        for (unsigned i = 0; i < times; ++i)
          symbols[count++] = (uint16_t)(((used + i) << 4) | prior);
      }
      used += times;
    }
  }
  b->bit = at;
  if (b->bit > b->end) return damaged(b, b->bit);
  return compile_code(m, code, symbols, count, NULL, hist);
}

#endif
