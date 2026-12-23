/* SPDX-License-Identifier: Apache-2.0 */
/* Prefix codes in the VP8L stream. See RFC 9649, sections 3.6 and 3.7. */
#ifndef QUICKWEBP_READ_CODES_H
#define QUICKWEBP_READ_CODES_H

enum { ROOT = 9, MAX_ALPHABET = 280 + 2048 };

typedef struct {
  const uint8_t *src;
  size_t bit, end, tail_bit;
  uint64_t tail;
} Bits;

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

static void code_free(wll_mem *m, Code *c) {
  if (c->table != c->tiny) wll_mem_free(m, c->table);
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
static wll_status compile_code(wll_mem *m, Code *c, const uint8_t *lens, unsigned count,
                               uint32_t *local) {
  unsigned hist[16] = {0}, start[16] = {0}, depth = 0;
  for (unsigned i = 0; i < count; ++i) hist[lens[i]]++;
  if (hist[1] == 1 && hist[0] + 1 == count) {
    unsigned i = 0;
    while (!lens[i]) ++i;
    short_code(c, i, i);
    return WLL_OK;
  }
  unsigned end = 0;
  for (unsigned len = 1; len <= 15; ++len) {
    start[len] = end * 2;
    end = start[len] + hist[len];
    if (end > (1u << len)) return WLL_ERR_INVALID_DATA;
    if (hist[len]) depth = len;
  }
  if (end != 32768) return WLL_ERR_INVALID_DATA;
  const unsigned head = depth > ROOT ? ROOT : depth;
  unsigned size = 1u << head;
  c->depth = depth;
  c->mask = size - 1;
  /* Longer codes with the same first ROOT bits share a subtable.
   * In canonical order a length occupies one consecutive interval. */
  uint8_t extra[1 << ROOT];
  if (depth > ROOT) {
    memset(extra, 0, sizeof(extra));
    for (unsigned n = 1; n <= depth - ROOT; ++n) {
      unsigned a = start[ROOT + n], b = a + hist[ROOT + n];
      if (a < b) memset(extra + (a >> n), n, ((b - 1) >> n) + 1 - (a >> n));
    }
    for (unsigned i = 0; i <= c->mask; ++i)
      if (extra[i]) size += 1u << extra[i];
  }
  /* local is the 128 slots for code-length symbols (depth <= 7). */
  c->table = local ? local : size <= 2 ? c->tiny : wll_mem_alloc(m, size * sizeof(uint32_t));
  if (!c->table) return WLL_ERR_OUT_OF_MEMORY;
  if (depth > ROOT) {
    unsigned off = 1u << ROOT;
    for (unsigned i = 0; i <= c->mask; ++i) {
      if (!extra[i]) continue;
      c->table[reverse_code(i, ROOT)] = (off << 8) | 128 | extra[i];
      off += 1u << extra[i];
    }
  }
  for (unsigned i = 0; i < count; ++i) {
    unsigned len = lens[i];
    if (!len) continue;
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
  return WLL_OK;
}

static wll_status read_code(Bits *b, wll_mem *m, Code *code, unsigned alphabet) {
  if (take(b, 1)) {
    unsigned pair = take(b, 1);
    unsigned a = take(b, take(b, 1) ? 8 : 1);
    unsigned z = pair ? take(b, 8) : a;
    if (a >= alphabet || z >= alphabet || b->bit > b->end) return WLL_ERR_INVALID_DATA;
    short_code(code, a, z);
    return WLL_OK;
  }

  uint8_t rank[19] = {0};
  const unsigned n = 4 + take(b, 4);
  for (unsigned i = 0; i < n; ++i) {
    unsigned k = i < 2 ? i + 17 : i < 8 ? i - 2 : i == 8 ? 16 : i - 3;
    rank[k] = (uint8_t)take(b, 3);
  }
  unsigned limit = alphabet;
  if (take(b, 1)) limit = 2 + take(b, 2 + 2 * take(b, 3));
  if (b->bit > b->end || limit > alphabet) return WLL_ERR_INVALID_DATA;
  uint32_t pool[128];
  Code meta;
  if (compile_code(m, &meta, rank, 19, pool) != WLL_OK) return WLL_ERR_INVALID_DATA;

  /* The limit counts length instructions, including repetitions, while
   * the alphabet bounds the total number of lengths they expand into. */
  uint8_t lens[MAX_ALPHABET];
  unsigned used = 0, prior = 8;
  while (limit-- && used < alphabet) {
    uint32_t instr = lookup(&meta, look(b, b->bit));
    b->bit += instr & 255;
    unsigned op = instr >> 8;
    if (op < 16) {
      if (op) prior = op;
      lens[used++] = (uint8_t)op;
    } else {
      unsigned times = op == 18 ? 11 + take(b, 7) : 3 + take(b, op - 14);
      if (times > alphabet - used) return WLL_ERR_INVALID_DATA;
      memset(lens + used, op == 16 ? prior : 0, times);
      used += times;
    }
  }
  if (b->bit > b->end) return WLL_ERR_INVALID_DATA;
  return compile_code(m, code, lens, used, NULL);
}

#endif
