/* Range-coded symbols must round-trip on both the direct and table paths.
 * An independent bit-by-bit reader checks the stream, including carry chains. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdio.h>
#include "vp8/write_symbols.h"

static uint32_t seed;
static uint32_t choose(void) {
  seed = 1664525u * seed + 1013904223u;
  return seed;
}

static void check(unsigned count) {
  enum { K = 53 };
  Transfers map[K];
  Branches words[K] = {0};
  for (int i = 0; i < K; ++i) {
    const unsigned len = 1 + (choose() >> 29);
    for (unsigned j = 0; j < len; ++j) {
      unsigned p = i < 2 ? i * 255u : (choose() >> 24);
      unsigned bit = i < 2 ? (unsigned)i : choose() >> 31;
      add_branch(words + i, p, bit);
    }
    fill_transfers(map + i, words + i);
  }
  Interval first, next;
  start_partition(&first, 1);
  start_partition(&next, 7);
  const uint32_t saved = seed;
  for (unsigned i = 0; i < count; ++i) {
    unsigned id = choose() % K;
    slow_symbol(&first, words + id);
    emit_symbol(&next, map + id, words + id);
    assert(next.range == first.range);
  }
  assert(finish_partition(&first) && finish_partition(&next));
  assert(first.used == next.used && !memcmp(first.bytes, next.bytes, next.used));
  unsigned r = 255, code = first.bytes[0];
  size_t cursor = 8;
  seed = saved;
  for (unsigned i = 0; i < count; ++i) {
    const Branches *b = &words[choose() % K];
    for (unsigned j = 0; j < b->n; ++j) {
      unsigned cut = 1 + (r - 1) * (b->op[j] / 2) / 256;
      int bit = code >= cut;
      assert(bit == (b->op[j] & 1));
      if (bit) {
        code -= cut;
        r -= cut;
      } else {
        r = cut;
      }
      while (r < 128) {
        r *= 2;
        assert(cursor < first.used * 8);
        code = code * 2 + ((first.bytes[cursor / 8] >> (7 - cursor % 8)) & 1);
        ++cursor;
      }
    }
  }
  free(first.bytes);
  free(next.bytes);
}

/* Replay mismatched row lengths from tiny output buffers. Both partitions
 * retain their individual range and carry state between calls. */
static void check_interleaved(void) {
  enum { LONG_PATH = VARIABLE - 2, RARE_PATH = VARIABLE - 1 };
  Alphabet book = {0};
  Census stats = {0};
  Transfers *bank = calloc(VARIABLE, sizeof(*bank));
  assert(bank);
  for (int k = 1; k < 15; ++k) {
    for (int i = 0; i < 16; ++i)
      stats.count[16 * k + i] = i == 11 ? 1 : 2 + choose() % 300;
    fit_model(&book, bank, &stats, k, 1);
  }
  for (int id = VARIABLE; id < TOTAL; ++id)
    book.lut[id] = tail_steps + (id - VARIABLE);

  /* Four gains of twelve bits can exceed the remaining accumulator.
   * The rare path exceeds the size of one composed transition. */
  add_branch(book.branch + LONG_PATH, 0, 0);
  add_branch(book.branch + LONG_PATH, 8, 0);
  for (int i = 0; i < 8; ++i) add_branch(book.branch + RARE_PATH, 255, 1);
  for (int id = LONG_PATH; id <= RARE_PATH; ++id) {
    fill_transfers(bank + id, book.branch + id);
    book.lut[id] = bank + id;
  }

  Interval direct[2], paired[2];
  for (int i = 0; i < 2; ++i) {
    start_partition(direct + i, 1);
    start_partition(paired + i, 1 + 6 * i);
  }
  for (unsigned row = 0; row < 1000; ++row) {
    uint16_t src[2][256];
    const unsigned len[2] = {row % 257, (row * 47 + 3) % 257};
    for (int i = 0; i < 2; ++i) {
      for (unsigned j = 0; j < len[i]; ++j) {
        unsigned id = 16 + (choose() >> 8) % (14 * 16);
        if (row % 17 == 0)
          id = LONG_PATH + i;
        else if (j % 7 == 0)
          id = VARIABLE + choose() % (TOTAL - VARIABLE);
        src[i][j] = (uint16_t)id;
        slow_symbol(direct + i,
                    id < VARIABLE ? book.branch + id : suffix + (id - VARIABLE));
      }
    }
    stream_pair(paired, paired + 1, &book, src[0], len[0], src[1], len[1]);
    for (int i = 0; i < 2; ++i) assert(paired[i].range == direct[i].range);
  }
  for (int i = 0; i < 2; ++i) {
    assert(finish_partition(direct + i) && finish_partition(paired + i));
    assert(direct[i].used == paired[i].used);
    assert(!memcmp(direct[i].bytes, paired[i].bytes, direct[i].used));
    free(direct[i].bytes);
    free(paired[i].bytes);
  }
  free(bank);
}

int main(void) {
  init_writer();
  for (unsigned i = 0; i < 64; ++i) check(i);
  check(1000000);
  check_interleaved();
  puts("Verified direct, composed, and interleaved VP8 partitions.");
  return 0;
}
