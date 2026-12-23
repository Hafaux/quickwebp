/* SPDX-License-Identifier: Apache-2.0 */
/* Combine consecutive literal codes into a single lookup. If the
 * prefix ends partway through a literal, retain the decoded components
 * and finish from the first undecided component. */
#ifndef QUICKWEBP_READ_JUMP_H
#define QUICKWEBP_READ_JUMP_H

enum { CACHE_HIT = 64, MATCH = 128, LONG_PIXEL = 192 };
enum { WIDEST = 14, GREEN_WIDTH = 11, ONE_BYTE = (1 << 8) | 8 };

/* A partially resolved literal can always resume before blue. Use
 * the second half of a wide table to resolve blue and alpha together. */
static void make_blue_alpha(Group *g, unsigned width) {
  uint32_t *tail = g->rgb + (1u << width);
  g->blue_alpha = tail;
  g->mask = (1u << width) - 1;
  for (unsigned index = 0; index <= g->mask; ++index) {
    unsigned bl = lookup(g->tree + BLUE, index);
    unsigned a = lookup(g->tree + ALPHA, index >> (bl & 255));
    unsigned n = (bl & 255) + (a & 255);
    /* The green byte records the consumed bits or a miss flag. */
    tail[index] = n > width ? 0x8000 : ((a & 0xff00) << 16) | (bl >> 8) | (n << 8);
  }
}

static void make_jump(Group *group, unsigned width) {
  const Code *c = group->tree;
  /* Store RGB in three bytes. The most likely alpha symbol is implicit
   * for completed entries, leaving the low byte for the action and size. */
  unsigned usual = lookup(c + ALPHA, 0);
  group->fixed = (usual & 0xff00) << 16;
  for (unsigned index = 0; index < (1u << width); ++index) {
    unsigned used = 0, value = 0, kind = 0, before_blue = 0;
    for (unsigned j = GREEN; j < ALPHA; ++j) {
      if (j == BLUE) before_blue = used;
      uint32_t part = lookup(c + j, index >> used);
      unsigned n = part & 255, sym = part >> 8;
      if (used + n > width) {
        kind = LONG_PIXEL + 16 * j;
        break;
      }
      used += n;
      if (j == GREEN && sym >= 256) {
        kind = sym >= 280 ? CACHE_HIT : MATCH;
        value = sym - (sym >= 280 ? 280 : 256);
        break;
      }
      static const unsigned offsets[] = {8, 16, 0};
      value |= sym << offsets[j];
    }
    if (kind == 0 && c[ALPHA].depth) {
      unsigned n = usual & 255;
      if (used + n <= width && !((index >> used) & ((1u << n) - 1)))
        used += n;
      else
        kind = LONG_PIXEL + 16 * ALPHA;
    }
    /* When only alpha is undecided, rewind blue as well so either
     * missing channel can be handled by the same suffix lookup. */
    if (kind == LONG_PIXEL + 16 * ALPHA && group->blue_alpha) {
      kind = LONG_PIXEL + 16 * BLUE;
      value &= 0xffff00;
      used = before_blue;
    }
    group->rgb[index] = (value << 8) | kind | used;
  }
}

static inline Entry full_entry(const Group *g, uint32_t slot) {
  unsigned kind = slot & 255;
  if (kind >= LONG_PIXEL) kind = LONG_PIXEL + 4 * (kind & 48) + (kind & 15);
  return (Entry){kind, (slot >> 8) | (kind < 64 ? g->fixed : 0)};
}

/* If red, blue and alpha are fixed, one prefix can represent several
 * pixels. The value holds up to four greens, one in each byte. */
static void make_green(Group *g, unsigned width) {
  const Code *c = g->tree;
  g->fixed = (c[RED].table[0] << 8) | (c[BLUE].table[0] >> 8) | (c[ALPHA].table[0] << 16);
  for (unsigned index = 0; index < (1u << width); ++index) {
    unsigned used = 0, greens = 0, count = 0;
    for (; count < 4; ++count) {
      unsigned code = lookup(c, index >> used);
      if (code >= (256u << 8) || used + (code & 255) > width) break;
      used += code & 255;
      greens |= (code >> 8) << (8 * count);
    }
    g->jump[index] = (Entry){(count << 8) | used, greens};
  }
}

typedef struct {
  Stream *stream;
  unsigned depth;
  int jobs;
} JumpJob;

static void prepare_groups(void *opaque, size_t worker) {
  const JumpJob *task = opaque;
  const Stream *s = task->stream;
  const int jobs = task->jobs;
  const unsigned depth = task->depth, slots = 1u << depth;
  for (int i = (int)worker; i < s->count; i += jobs) {
    Group *g = s->groups + i;
    if (s->mono)
      g->jump = s->storage + i * slots;
    else
      g->rgb = (uint32_t *)s->storage + i * slots;
    g->mask = slots - 1;
    if (s->mono)
      make_green(g, depth);
    else if (depth >= 13 && g->tree[ALPHA].depth) {
      make_blue_alpha(g, depth - 1);
      make_jump(g, depth - 1);
    } else
      make_jump(g, depth);
  }
}

static void prepare(Stream *s, wll_mem *m, int workers, size_t remaining) {
  if ((m && m->skip_optional) || s->width * s->height < 512 * s->count) return;
  s->mono = !s->cache;
  for (int i = 0; i < s->count && s->mono; ++i) {
    const Code *c = s->groups[i].tree;
    s->mono = !c[RED].depth && !c[BLUE].depth && !c[ALPHA].depth;
  }
  int area = s->width * s->height, samples = area / s->count;
  unsigned depth = s->mono                                             ? GREEN_WIDTH
                   : samples < 16384                                   ? 10
                   : samples < 32768                                   ? 11
                   : samples < 65536 && s->count > 5                   ? 12
                   : remaining > (size_t)area * 13 && samples >= 98304 ? WIDEST
                                                                       : 13;
  /* For several groups the density of the image as a whole poorly
   * predicts the length of literals in an individual tile. */
  if (workers > 1 && s->count > 1 && !s->mono) {
    if (samples >= (1 << 20))
      depth = WIDEST;
    else if (samples < (1 << 19) && !s->groups->tree[ALPHA].depth)
      depth = qw_min(13, depth);
  }
  /* A single serial reader can amortize the widest table over a
   * large image even when long copies hide the cost of literals. */
  if (!s->mono && workers == 1 && s->count == 1 && samples >= (1 << 19)) depth = WIDEST;
  /* Shorter prefixes keep table construction cheap when a large
   * image switches groups frequently. Bound the total to 4 MiB so
   * parallel prediction can still run on images with many groups. */
  if (s->count > 64) depth = qw_min(11, depth);
  /* A 512-entry table pays for itself even on small sprite tiles. */
  if (samples < 4096) depth = 9;
  const size_t entry = s->mono ? sizeof(Entry) : sizeof(uint32_t);
  size_t slots = (size_t)s->count << depth;
  while (slots > (4u << 20) / entry) {
    if (depth <= 10) return;
    --depth;
    slots >>= 1;
  }
  s->storage = accelerator(m, slots * entry);
  if (!s->storage) return;
  if (s->count > 1) {
    for (int y = 0; y < grid(s->height, s->scale); ++y) {
      uint32_t *line = s->map + y * s->pitch;
      unsigned end = s->width;
      for (int x = s->pitch - 1; x >= 0; --x) {
        if (x + 1 < s->pitch && line[x] != (line[x + 1] & 65535)) end = (x + 1) << s->scale;
        line[x] |= end << 16;
      }
    }
  }
  int jobs = qw_min(s->count, workers);
  JumpJob task = {s, depth, jobs};
  qw_parallel(jobs, &task, prepare_groups);
  /* A nearly flat palette distribution often uses eight bits for
   * almost all indices. Decode those runs four symbols at a time. */
  if (s->mono && s->count == 1 && s->groups->tree[GREEN].depth >= 8) {
    unsigned singles = 0;
    for (int j = 0; j < 256; ++j) singles += s->groups->jump[j].op == ONE_BYTE;
    s->octets = singles >= 224;
  }
}

static inline __attribute__((always_inline)) Entry finish_pixel(
    const Group *group, Entry prefix, uint64_t word, const Bits *b, size_t at) {
  const Code *c = group->tree;
  unsigned n = prefix.op & 63;
  unsigned v = prefix.value;
  switch ((prefix.op - LONG_PIXEL) >> 6) {
    case GREEN: {
      unsigned g = lookup(c + GREEN, word >> n);
      n += g & 255;
      if (g >> 8 >= 280) return (Entry){n | CACHE_HIT, (g >> 8) - 280};
      if (g >> 8 >= 256) return (Entry){n | MATCH, (g >> 8) - 256};
      v = g & 0xff00;
      __attribute__((fallthrough));
    }
    case RED: {
      unsigned red = lookup(c + RED, word >> n);
      n += red & 255;
      v |= (red & 0xff00) << 8;
      __attribute__((fallthrough));
    }
    case BLUE: {
      if (group->blue_alpha) {
        uint32_t pair = group->blue_alpha[(word >> n) & group->mask];
        if (!(pair & 0x8000))
          return (Entry){n + ((pair >> 8) & 255), v | (pair & 0xff0000ffu)};
      }
      unsigned blue = lookup(c + BLUE, word >> n);
      n += blue & 255;
      v |= blue >> 8;
      __attribute__((fallthrough));
    }
    case ALPHA: {
      if (c[ALPHA].depth == 0) {
        v |= c[ALPHA].table[0] << 16;
      } else {
        unsigned a = lookup(c + ALPHA, n > 42 ? look(b, at + n) : word >> n);
        n += a & 255;
        v |= (a & 0xff00) << 16;
      }
    }
  }
  return (Entry){n, v};
}

static inline void put_greens(uint32_t *p, const Group *g, Entry e) {
  const uint8x16_t expand = {16, 0, 16, 16, 16, 1, 16, 16, 16, 2, 16, 16, 16, 3, 16, 16};
  uint8x16_t packed = vreinterpretq_u8_u32(vdupq_n_u32(e.value));
  uint8x16_t greens = vqtbl1q_u8(packed, expand);
  vst1q_u32(p, vorrq_u32(vdupq_n_u32(g->fixed), vreinterpretq_u32_u8(greens)));
}

#ifndef QUICKWEBP_NO_THREADS
#include "read_slices.h"
#endif

static inline int green_run(const Bits *b, size_t *at, const Group *g, uint32_t *p, int i,
                            int stop, int total, int width, int octets) {
  size_t bit = *at;
  uint64_t word = look(b, bit);
  const Entry *table = g->jump;
  const unsigned mask = g->mask;
  while (i < stop) {
    if (octets && i + 4 <= stop) {
      while (i + 4 <= stop && bit + 32 <= b->end) {
        uint64_t bits = look(b, bit);
        Entry a = table[bits & 255], b1 = table[(bits >> 8) & 255];
        Entry c = table[(bits >> 16) & 255], d = table[(bits >> 24) & 255];
        /* A complete eight-bit code never depends on any later bits. */
        if ((a.op ^ ONE_BYTE) | (b1.op ^ ONE_BYTE) | (c.op ^ ONE_BYTE) | (d.op ^ ONE_BYTE))
          break;
        p[i] = g->fixed | (a.value << 8);
        p[i + 1] = g->fixed | (b1.value << 8);
        p[i + 2] = g->fixed | (c.value << 8);
        p[i + 3] = g->fixed | (d.value << 8);
        i += 4;
        bit += 32;
      }
      if (bit > b->end) return -1;
      if (i == stop) break;
      word = look(b, bit);
    }
    Entry e = table[word & mask];
    uint64_t fresh = look(b, bit);
    if (e.op && i + 4 <= total && i + (int)(e.op >> 8) <= stop) {
      put_greens(p + i, g, e);
      i += (int)(e.op >> 8);
      word = fresh >> (e.op & 255);
      bit += e.op & 255;
    } else {
      unsigned code = lookup(g->tree, fresh);
      bit += code & 255;
      word = fresh >> (code & 255);
      if (code < (256u << 8)) {
        p[i++] = g->fixed | (code & 0xff00);
      } else {
        unsigned n = expand_number((code >> 8) - 256, word, &bit);
        unsigned d = read_distance(b, &bit, g->tree + DISTANCE, width);
        if (d > (unsigned)i || n > (unsigned)(total - i)) return -1;
        repeat_pixels(p + i, (int)d, (int)n);
        i += (int)n;
        word = look(b, bit);
      }
    }
    if (bit > b->end) return -1;
  }
  *at = bit;
  return i;
}

static __attribute__((noinline)) int decode_span(Bits *restrict b, const Stream *restrict s,
                                                 uint32_t *restrict pixels, int begin,
                                                 int goal) {
  const int cached = s->cache != NULL;
  size_t at = b->bit;
  int i = begin, total = s->width * s->height;
  uint64_t word = look(b, at);
  int row = begin / s->width, base = row * s->width;
  while (i < goal) {
    int stop = goal;
    const Group *g = s->groups;
    if (s->count > 1) {
      if (i - base >= s->width) {
        row = i / s->width;
        base = row * s->width;
      }
      int tile = (row >> s->scale) * s->pitch + ((i - base) >> s->scale);
      uint32_t run = s->map[tile];
      g += run & 65535;
      stop = base + (int)(run >> 16);
    }
    if (!cached && s->mono) {
      i = green_run(b, &at, g, pixels, i, stop, total, s->width, s->octets);
      if (i < 0) return -1;
      continue;
    }
    const uint32_t *table = g->rgb;
    const unsigned mask = g->mask;
    do {
      uint32_t slot = table[word & mask];
      uint64_t fresh = look(b, at);
      unsigned kind = slot & 255;
      if (__builtin_expect(kind < MATCH, 1)) {
        uint32_t v = (slot >> 8) | g->fixed;
        if (cached) {
          uint32_t index = slot >> 8;
          unsigned hash = v * 0x1e35a7bdu >> (32 - s->cache_bits);
          uint32_t hit = s->cache[index & ((1u << s->cache_bits) - 1)];
          v = (kind & CACHE_HIT) ? hit : v;
          /* All nonzero cache entries are already in their hash
           * slots. An uninitialized entry instead hashes to zero. */
          index = (kind & CACHE_HIT) ? (hit ? index : 0) : hash;
          s->cache[index] = v;
        }
        pixels[i++] = v;
        word = fresh >> (slot & 63);
        at += slot & 63;
        if (at > b->end) return -1;
        continue;
      }
      Entry e = full_entry(g, slot);
      if (e.op >= LONG_PIXEL) e = finish_pixel(g, e, fresh, b, at);
      unsigned bits = e.op & 63;
      at += bits;
      word = fresh >> bits;
      if (e.op < CACHE_HIT) {
        pixels[i++] = e.value;
        if (cached) remember(s, e.value);
        if (bits > 57 - WIDEST) word = look(b, at);
      } else if (e.op < MATCH) {
        uint32_t v = s->cache[e.value];
        pixels[i++] = v;
        remember(s, v);
      } else {
        unsigned len = expand_number(e.value, word, &at);
        unsigned dist = read_distance(b, &at, g->tree + DISTANCE, s->width);
        if (dist > (unsigned)i || len > (unsigned)(total - i)) return -1;
        repeat_pixels(pixels + i, (int)dist, (int)len);
        i += (int)len;
        if (cached) {
          for (int j = i - qw_min((int)dist, (int)len); j < i; ++j) remember(s, pixels[j]);
        }
        word = look(b, at);
      }
      if (at > b->end) return -1;
    } while (i < stop);
  }
  b->bit = at;
  return i;
}
#endif
