/* SPDX-License-Identifier: Apache-2.0 */
/* A single prefix group with no color cache is a stream of variable
 * length instructions. Try decoding disjoint bit ranges concurrently.
 * The only authoritative starting point is the initial bit position.
 * Each range must continue at exactly the bit offset established by the
 * preceding range, or it is discarded. */
#ifndef QUICKWEBP_READ_SLICES_H
#define QUICKWEBP_READ_SLICES_H
#include "read_jump.h"

static inline Entry green_symbol(const Group *g, uint64_t word) {
  unsigned code = lookup(g->tree, word);
  if (code >= (256u << 8)) return (Entry){MATCH | (code & 255), (code >> 8) - 256};
  return (Entry){code & 255, g->fixed | (code & 0xff00)};
}

typedef struct {
  size_t first, end;
  uint32_t *pixels;
  int count, events;
} Slice;

/* Parse a little of the preceding range to find a candidate boundary.
 * This never reads or writes image memory. */
static size_t align_slice(const Bits *b, const Stream *s, size_t target) {
  const Group *g = s->groups;
  size_t at = target - b->bit < 2048 ? b->bit : target - 2048;
  while (at < target) {
    uint64_t word = look(b, at);
    Entry e = s->mono ? green_symbol(g, word) : full_entry(g, g->rgb[word & g->mask]);
    if (e.op >= LONG_PIXEL) e = finish_pixel(g, e, word, b, at);
    unsigned bits = e.op & 63;
    at += bits;
    if (e.op >= MATCH) {
      expand_number(e.value, word >> bits, &at);
      read_distance(b, &at, g->tree + DISTANCE, s->width);
    }
  }
  return at;
}

/* Each worker owns a bounded buffer. Decoded pixels grow forward and
 * copies awaiting a preceding range grow backward, three words apiece.
 * A local copy can run immediately if all its sources are ready. */
static inline __attribute__((always_inline)) void read_slice(const Bits *b, const Stream *s,
                                                             Slice *part, int cap,
                                                             size_t target, size_t until,
                                                             int mono) {
  const Group *g = s->groups;
  const Entry *table = mono ? g->jump : NULL;
  const unsigned mask = g->mask;
  size_t at = align_slice(b, s, target);
  part->first = at;
  part->count = -1;
  uint64_t word = look(b, at);
  int i = 0, pending = cap, ready = 0;
  uint32_t *out = part->pixels;
  while (at < until) {
    if (i >= pending) return;
    Entry e;
    uint64_t fresh = look(b, at);
    if (mono) {
      e = table[word & mask];
      if (e.op && i + 4 <= pending && at + GREEN_WIDTH < until) {
        put_greens(out + i, g, e);
        i += (int)(e.op >> 8);
        word = fresh >> (e.op & 255);
        at += e.op & 255;
        continue;
      }
      e = green_symbol(g, fresh);
    } else {
      uint32_t slot = g->rgb[word & mask];
      if (__builtin_expect((slot & 255) < CACHE_HIT, 1)) {
        out[i++] = (slot >> 8) | g->fixed;
        word = fresh >> (slot & 63);
        at += slot & 63;
        continue;
      }
      e = full_entry(g, slot);
    }
    if (e.op >= LONG_PIXEL) e = finish_pixel(g, e, fresh, b, at);
    unsigned bits = e.op & 63;
    word = fresh >> bits;
    at += bits;
    if (e.op < MATCH) {
      out[i++] = e.value;
      if (bits > 57 - WIDEST) word = look(b, at);
    } else {
      int n = (int)expand_number(e.value, word, &at);
      int d = (int)read_distance(b, &at, g->tree + DISTANCE, s->width);
      if (n > pending - i) return;
      if (d <= i - ready) {
        repeat_pixels(out + i, d, n);
      } else {
        if (n + 3 > pending - i) return;
        out[--pending] = i;
        out[--pending] = d;
        out[--pending] = n;
        ready = i + n;
      }
      i += n;
      word = look(b, at);
    }
  }
  part->events = pending;
  part->end = at;
  part->count = i;
}

typedef struct {
  const Bits *bits;
  const Stream *stream;
  Slice *parts;
  uint32_t *storage, *output;
  size_t span;
  int cap, jobs;
} SliceJob;

static void read_range(void *opaque, size_t j) {
  const SliceJob *task = opaque;
  const Bits *b = task->bits;
  Slice *part = task->parts + j;
  /* The first range starts at a known instruction boundary. Use the
   * actual image buffer, so a highly compressible leading region can
   * expand without hitting the capacity of a speculative range. */
  int cap = j ? task->cap : task->stream->width * task->stream->height;
  part->pixels = j ? task->storage + (j - 1) * task->cap : task->output;
  size_t from = b->bit + task->span * j / task->jobs;
  size_t end = b->bit + task->span * (j + 1) / task->jobs;
  /* Specialize once per range. Monochrome groups use the multi-
   * literal table. RGB groups consume one packed action at a time. */
  if (task->stream->mono)
    read_slice(b, task->stream, part, cap, from, end, 1);
  else
    read_slice(b, task->stream, part, cap, from, end, 0);
}

static int split_stream(Bits *b, const Stream *s, uint32_t *pixels, qw_workspace *m, int workers) {
  const int total = s->width * s->height;
  if (s->count != 1 || s->octets || s->cache || !s->groups->tree[GREEN].depth ||
      workers < 2 || total < 49152 || b->end - b->bit < 131072)
    return 0;
  /* Leave the last few bytes to the ordinary pixel-count bounded loop.
   * Each instruction takes no more than 60 bits. */
  const size_t span = b->end - b->bit - 128;
  const int jobs = qw_min(workers, qw_max(2, total / 16384));
  /* Allow uneven ranges, with less slack for large images so the
   * residuals and scratch can share the decoder's reusable blocks. */
  const int mean = total / jobs;
  const int cap = (total > (1 << 24) ? 5 * mean / 2 : 3 * mean) + 128;
  size_t bytes = (size_t)(jobs - 1) * cap * sizeof(uint32_t);
  if (bytes > ((size_t)256 << 20)) return 0;
  uint32_t *storage = accelerator(m, bytes);
  if (!storage) return 0;
  Slice parts[QW_MAX_WORKERS];
  SliceJob task = {b, s, parts, storage, pixels, span, cap, jobs};
  qw_parallel(jobs, &task, read_range);
  size_t next = b->bit;
  int start = 0;
  for (int j = 0; j < jobs; ++j) {
    const Slice *p = parts + j;
    if (p->count < 0 || p->first != next || p->count > total - start) break;
    if (!j) {
      /* A deferred copy here would reference before the first pixel.
       * Leave the definitive error check to the ordinary decoder. */
      if (p->events != total) break;
      start = p->count;
      next = p->end;
      continue;
    }
    int pos = 0;
    for (int cursor = cap; cursor > p->events;) {
      int here = (int)p->pixels[--cursor];
      int dist = (int)p->pixels[--cursor];
      int length = (int)p->pixels[--cursor];
      if (dist > start + here) goto finish;
      memcpy(pixels + start + pos, p->pixels + pos, (size_t)(here - pos) * 4);
      repeat_pixels(pixels + start + here, dist, length);
      pos = here + length;
    }
    memcpy(pixels + start + pos, p->pixels + pos, (size_t)(p->count - pos) * 4);
    start += p->count;
    next = p->end;
  }
finish:
  qw_drop(m, storage);
  b->bit = next;
  return start;
}
#endif
