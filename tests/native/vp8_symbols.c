/* SPDX-License-Identifier: Apache-2.0 */
/* Unit tests for the VP8 writer's private coefficient representation. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vp8/write_symbols.h"
#include "vp8/write_compact.h"

static Alphabet book;
static Transfers tables[VARIABLE];

/* Compute a single range transition without the vectorized tree walk.
 * Treat all long paths as direct codes, as the stream writer does. */
static uint32_t scalar_step(const Branches *path, unsigned width) {
  unsigned offset = 0, shifted = 0;
  for (unsigned j = 0; j < path->n; ++j) {
    unsigned p = path->op[j] >> 1;
    unsigned split = 1 + ((width - 1) * p / 256);
    if (path->op[j] & 1) {
      offset += split;
      width -= split;
    } else {
      width = split;
    }
    while (width < 128) {
      if (++shifted > 12) return 0;
      width *= 2;
      offset *= 2;
    }
  }
  return (offset << 12) | (shifted << 8) | width;
}

static void transitions(void) {
  Census h = {0};
  uint16_t symbols[VARIABLE];
  for (int trial = 0; trial < 5; ++trial) {
    int n = 0;
    for (int k = 0; k < MODELS; ++k) {
      int first = k % 3 || (k / 3 % 8) == (k < 24);
      for (int j = 0; j < 16; ++j) {
        int id = k * 16 + j;
        unsigned count = trial == 1 ? 8 + (id * 181) % 941 : 8;
        if (trial >= 2 && j == (k + trial) % 16) count = 1000000;
        if (trial == 3 && j % 3 == 2) count = 0;
        if (trial == 4 && j % 3 == 1) count = 1;
        if (!j && !first) count = 0;
        h.count[id] = count;
        if (count) symbols[n++] = (uint16_t)id;
      }
      fit_model(&book, tables, &h, k, trial != 0);
    }
    Interval direct, encoded;
    start_partition(&direct, 32);
    start_partition(&encoded, 32);
    for (int j = 0; j < n; ++j) {
      int id = symbols[j];
      const Branches *path = book.branch + id;
      const Transfers *steps = book.lut[id];
      if (h.count[id] >= 8) assert(steps != &direct_only);
      if (steps != &direct_only)
        for (unsigned r = 128; r < 256; ++r)
          assert(steps->step[r - 128] == scalar_step(path, r));
      slow_symbol(&direct, path);
    }
    stream_codes(&encoded, &book, symbols, n);
    assert(finish_partition(&encoded));
    assert(finish_partition(&direct));
    assert(direct.used == encoded.used);
    assert(!memcmp(direct.bytes, encoded.bytes, direct.used));
    free(direct.bytes);
    free(encoded.bytes);
  }
}

/* Check each representable nonzero level at every position, including
 * magnitude boundaries where the number of suffix words changes. */
static void coefficients(void) {
  static const int band[16] = {0, 1, 2, 3, 6, 4, 5, 6, 6, 6, 6, 6, 6, 6, 6, 7};
  Census actual = {0}, expected = {0};
  for (int value = -2114; value <= 2114; ++value) {
    if (!value) continue;
    for (int last = 0; last < 16; ++last) {
      int16_t block[16] = {0};
      block[last] = (int16_t)value;
      int kind = (last + abs(value)) % 4;
      if (!kind && !last) kind = 1;
      int context = abs(value) % 3;
      uint16_t words[48];
      const uint16_t *end = describe(words, &actual, block, kind, context, 1);
      const uint16_t *next = words;
      for (int i = kind == 0; i < 16; ++i) {
        assert(next < end);
        unsigned id = *next++;
        assert((int)(id / 16) == 24 * kind + 3 * band[i] + context);
        ++expected.count[id];
        unsigned token = id % 16;
        if (i > last) {
          assert(token == 0);
          break;
        }
        if (i < last) {
          assert(token == 1);
          context = 0;
          continue;
        }
        unsigned magnitude, sign;
        if (token < 10) {
          assert(token >= 2);
          magnitude = token / 2;
          sign = token & 1;
        } else if (token < 15) {
          assert(next < end && *next >= VARIABLE && *next < TAIL6);
          unsigned extra = *next++ - VARIABLE;
          magnitude = 5 + extra / 2;
          sign = extra & 1;
          assert(magnitude - 3 >= (2u << (token - 10)));
          assert(magnitude - 3 < (4u << (token - 10)));
        } else {
          assert(end - next >= 2 && next[0] >= TAIL6 && next[0] < LOW6);
          assert(next[1] >= LOW6 && next[1] < TOTAL);
          magnitude = 67 + 64 * (*next++ - TAIL6);
          unsigned extra = *next++ - LOW6;
          magnitude += extra / 2;
          sign = extra & 1;
        }
        assert((int)magnitude == abs(value) && sign == (value < 0));
        context = magnitude == 1 ? 1 : 2;
      }
      assert(next == end);
    }
  }
  assert(!memcmp(actual.count, expected.count, sizeof(actual.count)));
}

static void blocks(void) {
  for (int small = 0; small <= 1; ++small) {
    Prediction mode = {.y = small ? 4 : 0, .seg = 3};
    uint16_t words[MAX_CODES];
    Levels levels = {0};
    for (int skip = 0; skip <= 1; ++skip) {
      Census h = {0};
      Presence up, left;
      memset(&up, 1, sizeof(up));
      memset(&left, 1, sizeof(left));
      uint16_t *end = record_block_or_empty(words, &h, &up, &left, &mode, &levels, skip);
      assert(end - words == (skip ? 0 : 25 - small));
      assert(mode.skip == skip && h.skipped == (unsigned)skip && h.segment[3] == 1);
      for (const uint16_t *p = words; p < end; ++p) assert(!(*p & 15));
      for (int i = 0; i < 4; ++i)
        assert(!up.y[i] && !left.y[i] && !up.uv[i] && !left.uv[i]);
      assert(up.second == small && left.second == small);
    }
    /* Every coefficient uses all three available words. */
    Census h = {0};
    Presence up = {0}, left = {0};
    levels.nonempty = (1u << (25 - small)) - 1;
    for (int k = 0; k < 25; ++k)
      for (int i = !small && k < 16; i < 16; ++i) levels.v[k][i] = i & 1 ? 2114 : -2114;
    assert(record_block(words, &h, &up, &left, &mode, &levels) == words + MAX_CODES);
    assert(!mode.skip && !h.skipped);
  }
}

/* Check the reciprocal multiply against division, including the boundary
 * between charging a single level and charging larger magnitudes. */
static void check_levels(const Scale *s, const Trim *trim, int maximum) {
  for (int half = 0; half < 2; ++half) {
    int16_t one[8], few[8], many[8], size[8];
    vst1q_s16(size, s->step[half]);
    vst1q_s16(one, trim->one[half]);
    vst1q_s16(few, trim->few[half]);
    vst1q_s16(many, trim->many[half]);
    for (int z = 0; z <= maximum; ++z) {
      int16_t input[8], result[8];
      for (int j = 0; j < 8; ++j) input[j] = (int16_t)((j ^ z) & 1 ? z : -z);
      vst1q_s16(result, trim8(vld1q_s16(input), s, trim, half));
      for (int j = 0; j < 8; ++j) {
        int n = z / size[j];
        int limit = !n ? one[j] : n < 4 ? few[j] : many[j];
        if ((n + 1) * size[j] - z <= limit) ++n;
        assert(result[j] == (input[j] < 0 ? -n : n));
      }
    }
  }
}

static void quantization(void) {
  for (int q = 0; q <= 127; ++q) {
    qw_settings settings = {.q = {q}, .uvdc = -2};
    Scales s = prepare_scales(&settings, 0);
    Search search;
    prepare_search(&search, &s, q < 20 ? 90 : 75, mode_rate);
    check_levels(&s.y, &search.flat.y, 2040);
    check_levels(&s.y, &search.texture.y, 2040);
    check_levels(&s.y2, &search.texture.y2, 16320);
    check_levels(&s.uv, &search.color, 2040);
  }
}

static void occupancy(void) {
  static const int order[16] = {0, 1, 4, 8, 5, 2, 3, 6, 9, 12, 13, 10, 7, 11, 14, 15};
  for (int pattern = 0; pattern < 65536; ++pattern) {
    int16_t block[16];
    for (int i = 0; i < 16; ++i)
      block[order[i]] = pattern & (1 << i) ? (i & 1 ? -5 : 1) : 0;
    uint64_t mask = occupied(vld1q_s16(block), vld1q_s16(block + 8));
    for (int i = 15; i >= 0; --i) {
      if (!(pattern & (1 << i))) continue;
      assert(occupied_end(mask) == i + 1);
      mask = i ? mask & (UINT64_MAX >> ((16 - i) * BITS_PER_COEFF)) : 0;
    }
    assert(!mask && !occupied_end(mask));
  }
}

int main(void) {
  init_writer();
  occupancy();
  quantization();
  transitions();
  coefficients();
  blocks();
  puts("Verified VP8 quantization, coefficient tables, token boundaries and skip handling.");
  return 0;
}
