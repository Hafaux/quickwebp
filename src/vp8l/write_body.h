/* SPDX-License-Identifier: Apache-2.0 */
/* The pixels of a strip in the bitstream. */
#ifndef QUICKWEBP_WRITE_BODY_H
#define QUICKWEBP_WRITE_BODY_H
#include "write_strip.h"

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

#endif
