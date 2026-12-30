/* SPDX-License-Identifier: Apache-2.0 */
/* RFC 9649, sections 3.6 and 3.7. Prefix coding for the VP8L writer. */
#ifndef QUICKWEBP_WRITE_CODES_H
#define QUICKWEBP_WRITE_CODES_H
#include <stdint.h>
#include <string.h>
#include "core/parallel.h"

/* The variable part of the green alphabet follows the fixed alphabets. */
enum {
  RED = 0,
  BLUE = 257,
  ALPHA = 514,
  DIST = 770,
  GREEN = 810,
  LENGTH = GREEN + 256,
  CACHE = LENGTH + 24,
  MAX_GREEN = 280 + 2048
};

typedef struct {
  uint8_t *dst;
  uint64_t bits;
  int used;
  uint8_t *end;
} Sink;

/* All targets are little endian. Never store a partial word from a worker
 * until its neighbours have finished writing their complete words. */
static inline void put(Sink *s, uint64_t bits, int count) {
  s->bits |= bits << s->used;
  s->used += count;
  if (s->used >= 64) {
    memcpy(s->dst, &s->bits, 8);
    s->dst += 8;
    s->used -= 64;
    s->bits = bits >> (count - s->used);
  }
}

static size_t bit_position(const Sink *s, const uint8_t *base) {
  return 8 * (size_t)(s->dst - base) + s->used;
}

/* The low byte holds the length. The remaining bits are already in wire
 * order. A degenerate tree identifies its only symbol using zero bits. */
typedef uint32_t Code;

static inline void send(Sink *s, Code word) {
  put(s, word >> 8, word & 255);
}

/* Integer prefix class. Values are one-based, class IDs zero-based. */
static inline int prefix(unsigned value) {
  if (value <= 4) return (int)value - 1;
  int shift = 30 - __builtin_clz(value - 1);
  return 2 * shift + (int)((value - 1) >> shift);
}

static inline int payload(int id) {
  return id < 4 ? 0 : (id >> 1) - 1;
}

static inline void number(Sink *s, const Code *codes, unsigned value) {
  int id = prefix(value);
  int n = payload(id);
  send(s, codes[id]);
  put(s, (value - 1) & ((1u << n) - 1), n);
}

/* Use a monotone bucket queue for Huffman merging. Within one octave,
 * frequencies are quantized to 4 significant bits. This keeps the queue
 * small and groups similar counts in symbol order for the length runs. */
static inline int grade(unsigned count) {
  if (count < 16) return (int)count;
  int scale = 28 - __builtin_clz(count);
  return 8 * scale + (int)(count >> scale);
}

/* A singleton is described with length one but uses no payload bits.
 * Report whether more than one symbol actually needs a code. */
static int lengths(const uint32_t *freq, int size, int limit, uint8_t *lens) {
  int16_t links[MAX_GREEN * 2];
  uint32_t mass[MAX_GREEN * 2];
  int16_t queue[240];
  /* If an exceptionally skewed distribution needs too many levels, lift
   * the floor on positive frequencies. Equal weights always fit. */
  for (uint32_t floor = 1;; floor *= 2) {
    memset(queue, -1, sizeof(queue));
    int active = 0, last = 0;
    for (int i = 0; i < size; i++) {
      if (!freq[i]) continue;
      mass[i] = freq[i] < floor ? floor : freq[i];
      int b = grade(mass[i]);
      links[i] = queue[b];
      queue[b] = (int16_t)i;
      active++;
      last = i;
    }
    if (active < 2) {
      memset(lens, 0, (size_t)size);
      lens[last] = 1;
      return 0;
    }
    int b = 1, end = size + active - 1;
    for (int i = size; i < end; i++) {
      while (queue[b] < 0) b++;
      int a = queue[b];
      queue[b] = links[a];
      while (queue[b] < 0) b++;
      int c = queue[b];
      queue[b] = links[c];
      links[a] = links[c] = (int16_t)i;
      mass[i] = mass[a] + mass[c];
      int key = grade(mass[i]);
      links[i] = queue[key];
      queue[key] = (int16_t)i;
    }
    /* Walk from root to leaves, reusing the links for depths. */
    links[end - 1] = 0;
    for (int i = end - 2; i >= size; i--) links[i] = links[links[i]] + 1;
    int longest = 0;
    for (int i = 0; i < size; i++) {
      int n = freq[i] ? links[links[i]] + 1 : 0;
      lens[i] = (uint8_t)n;
      longest = qw_max(longest, n);
    }
    if (longest <= limit) return 1;
  }
}

static inline unsigned reverse_bits(unsigned word) {
#ifdef __clang__
  return __builtin_bitreverse32(word);
#else
  word = ((word & 0x55555555u) << 1) | ((word >> 1) & 0x55555555u);
  word = ((word & 0x33333333u) << 2) | ((word >> 2) & 0x33333333u);
  word = ((word & 0x0f0f0f0fu) << 4) | ((word >> 4) & 0x0f0f0f0fu);
  return __builtin_bswap32(word);
#endif
}

static int alphabet(const uint32_t *freq, int size, int limit, Code *out, uint8_t *lens) {
  if (out) memset(out, 0, (size_t)size * sizeof(*out));
  if (!lengths(freq, size, limit, lens)) return 0;
  if (!out) return 1;
  unsigned next[16] = {0};
  for (int i = 0; i < size; i++) next[lens[i]]++;
  unsigned head = 0;
  for (int i = 1; i <= limit; i++) {
    unsigned stop = head + next[i];
    next[i] = head;
    head = stop << 1;
  }
  for (int i = 0; i < size; i++) {
    int n = lens[i];
    if (n) {
      unsigned bits = reverse_bits(next[n]++) >> (32 - n);
      out[i] = (bits << 8) | (unsigned)n;
    }
  }
  return 1;
}

typedef struct {
  uint8_t symbol, bits;
} Repeat;

static int runs(const uint8_t *lens, int size, Repeat *seq) {
  int n = 0;
  for (int i = 0; i < size;) {
    uint8_t x = lens[i++];
    int first = i;
    while (i < size && lens[i] == x) i++;
    int left = i - first + 1;
    if (x != 0) {
      seq[n++] = (Repeat){x, 0};
      left--;
      while (left >= 3) {
        int rep = qw_min(left, 6);
        seq[n++] = (Repeat){16, (uint8_t)(rep - 3)};
        left -= rep;
      }
    } else {
      while (left >= 11) {
        int rep = qw_min(left, 138);
        seq[n++] = (Repeat){18, (uint8_t)(rep - 11)};
        left -= rep;
      }
      if (left >= 3) {
        seq[n++] = (Repeat){17, (uint8_t)(left - 3)};
        left = 0;
      }
    }
    while (left--) seq[n++] = (Repeat){x, 0};
  }
  return n;
}

/* With no output table, count the header and payload directly. The
 * grouping pass makes many of these comparisons before choosing a tree. */
static size_t describe(Sink *s, const uint32_t *freq, int size, Code *out) {
  static const uint8_t order[19] = {17, 18, 0, 1,  2,  3,  4,  5,  16, 6,
                                    7,  8,  9, 10, 11, 12, 13, 14, 15};
  uint8_t lens[MAX_GREEN];
  const int multiple = alphabet(freq, size, 15, out, lens);
  int last = size;
  while (!lens[last - 1]) last--;
  int first = 0;
  while (!lens[first]) first++;
  size_t cost = 0;
  if (!out && multiple)
    for (int i = first; i < last; i++) cost += (size_t)freq[i] * lens[i];
  if (last <= 256 && lens[first] == 1 && lens[last - 1] == 1) {
    int more = last > first + 1;
    if (!out) return cost + 3 + (first > 1 ? 8 : 1) + 8 * more;
    put(s, 1 + 2 * more + 4 * (first > 1), 3);
    put(s, first, first > 1 ? 8 : 1);
    if (more) put(s, last - 1, 8);
    return 0;
  }
  Repeat seq[MAX_GREEN];
  int n = runs(lens, size, seq);
  /* Stop at a repeat boundary when a long zero suffix is expensive. */
  int trim = n;
  while (trim > 2 && seq[trim - 1].symbol >= 17) trim--;
  int k = trim > 2 ? (31 - __builtin_clz((unsigned)trim - 2)) / 2 : 0;
  if (8 * (n - trim) < 6 + 2 * k) trim = n;
  uint32_t hist[19] = {0};
  for (int i = 0; i < trim; i++) hist[seq[i].symbol]++;
  Code secondary[19];
  uint8_t widths[19];
  const int varied = alphabet(hist, 19, 7, out ? secondary : NULL, widths);
  int used = 19;
  while (used > 4 && !widths[order[used - 1]]) used--;
  if (!out) {
    if (varied)
      for (int i = 0; i < 19; i++) cost += hist[i] * widths[i];
    return cost + 6 + 3 * used + (trim < n ? 5 + 2 * k : 0) +
           2 * hist[16] + 3 * hist[17] + 7 * hist[18];
  }
  put(s, (used - 4) * 2, 5);
  for (int i = 0; i < used; i++) put(s, widths[order[i]], 3);
  put(s, trim < n, 1);
  if (trim < n) {
    put(s, k, 3);
    put(s, trim - 2, 2 + 2 * k);
  }
  for (int i = 0; i < trim; i++) {
    int x = seq[i].symbol;
    send(s, secondary[x]);
    if (x >= 16) put(s, seq[i].bits, x == 16 ? 2 : x == 17 ? 3 : 7);
  }
  return 0;
}

static size_t tables(Sink *s, const uint32_t *freq, int colors, Code *out) {
  static const int start[] = {GREEN, RED, BLUE, ALPHA, DIST};
  const int count[] = {280 + colors, 256, 256, 256, 40};
  if (out) out[RED + 256] = out[BLUE + 256] = 0;
  size_t bits = 0;
  for (int i = 0; i < 5; i++)
    bits += describe(s, freq + start[i], count[i], out ? out + start[i] : NULL);
  return bits;
}

/* Usage at a strip boundary determines its exact starting bit. */
static size_t bit_cost(const uint32_t *hist, const Code *codes, int n) {
  uint64_t total = 0;
  for (int i = 0; i < n; i++) total += (uint64_t)hist[i] * (codes[i] & 255u);
  return (size_t)total;
}

#endif
