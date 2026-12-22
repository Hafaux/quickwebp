/* Check the SIMD coefficient tables against a scalar VP8 range coder.
 * Track a path's exact 64-bit lower bound independently of its stored cuts. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "src/dec/tree_dec.c"
#define QI static inline
#include "lossy/transitions.h"

typedef struct {
  uint64_t base;
  unsigned range, shift;
} Interval;

static Interval step(Interval t, unsigned p, int bit) {
  unsigned mid = 1 + (t.range - 1) * p / 256;
  if (bit) {
    t.base += (uint64_t)mid << (56 - t.shift);
    t.range -= mid;
  } else {
    t.range = mid;
  }
  assert(t.range);
  while (t.range < 128) {
    t.range *= 2;
    ++t.shift;
  }
  return t;
}

static void check(const Transition* t, const uint8_t* p, int after_zero,
                  unsigned r) {
  Interval first = {0, r, 0};
  if (!after_zero) {
    Interval end = step(first, p[0], 0);
    first = step(first, p[0], 1);
    assert(end.shift == t->s_end);
    assert(first.base == (uint64_t)t->end << 56);
  } else {
    assert(!t->end);
  }
  Interval zero = step(first, p[1], 0);
  Interval nz = step(first, p[1], 1);
  assert(zero.range == t->r_zero + 128u && zero.shift == t->s_zero);
  assert(nz.base == (uint64_t)t->cut_zero << 32);
  Interval one = step(nz, p[2], 0);
  Interval big = step(nz, p[2], 1);
  assert(one.range == t->r_one && one.shift + 1 == t->s_one);
  assert(step(one, 128, 1).base == (uint64_t)t->sign_one << 32);
  assert(big.base == (uint64_t)t->cut_one << 32);
  Interval small = step(big, p[3], 0);
  Interval five = step(big, p[3], 1);
  Interval two = step(small, p[4], 0);
  Interval three = step(small, p[4], 1);
  if (two.shift > 24 || three.shift > 24 || five.shift > 24) {
    assert(t->s_five == 255);
  } else {
    assert(two.range == t->r_two && two.shift == t->s_two);
    assert(three.range == t->r_three && three.shift == t->s_three);
    assert(five.range == t->r_five && five.shift == t->s_five);
    assert(three.base == (uint64_t)t->cut_two << 32);
    assert(five.base == (uint64_t)t->cut_four << 32);
  }
}

int main(void) {
  static Lookup table;
  VP8Decoder d = {0};
  uint32_t seed = 7523;
  unsigned checked = 0, runs = 0;
  for (int j = 0; j < 128; ++j) {
    memcpy(d.proba.bands, CoeffsProba0, sizeof(d.proba.bands));
    uint8_t* data = (uint8_t*)d.proba.bands;
    for (size_t i = 0; i < sizeof(d.proba.bands); i++) {
      seed = seed * 1664525u + 1013904223u;
      if (j == 0 || (j % 4 == 3 && i % 11 < 5)) continue;
      if (j < 4)
        data[i] = j == 1 ? 0 : 255;
      else if (j % 4 || !(seed & 31))
        data[i] = seed >> 24;
    }
    build_table(&d, &table);
    for (int type = 0; type < 4; ++type) {
      int first = type == 0;
      for (int n = first; n < 16; ++n) {
        const VP8BandProbas* probs = &d.proba.bands[type][kBands[n]];
        for (int c = 0; c < 3; ++c) {
          for (int i = 0; i < 128; ++i) {
            check(table.pos[type][n]->go + c * 128 + i, probs->probas[c],
                  !c && n != first, 128 + i);
            ++checked;
            if (n != first || type == 1) continue;
            Interval x = {0, 128u + i, 0};
            for (int k = 0; k < 4; ++k)
              x = step(x, probs->probas[k ? 0 : c][0], 0);
            assert(table.empty[type][c][i] == x.range + 256 * x.shift);
            ++runs;
          }
        }
      }
    }
  }
  printf("Verified %u coefficient transitions and %u empty block runs.\n",
         checked, runs);
  return 0;
}
