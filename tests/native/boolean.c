/* Check the grouped VP8 boolean writer against an unbounded (for these
 * seven-decision paths) scalar accumulator. This includes pending carries,
 * leading FF bytes and every starting range. */
#include "lossy/boolean.h"

#include <assert.h>
#include <inttypes.h>
#include <stdio.h>

static uint32_t random_state = 871233;
static unsigned sample(void) {
  random_state = random_state * 1664525u + 1013904223u;
  return random_state >> 16;
}

static uint64_t checked;
static uint8_t bytes[64];
static __uint128_t prefix(size_t n) {
  __uint128_t v = 0;
  for (size_t i = 0; i < n; i++) v = (v << 8) | bytes[i];
  return v;
}

static void check(const QWord* word, const PathBits* path, unsigned w,
                  unsigned bits) {
  bytes[0] = 23;
  bytes[1] = bytes[2] = 255;
  uint64_t mask = (UINT64_C(1) << (bits + 8)) - 1;
  uint64_t low =
      (sample() & 1) ? mask : (((uint64_t)sample() << 30) + sample()) & mask;
  QBits q = {low, w - 128, bits, bytes, bytes + 3, sizeof(bytes)};
  __uint128_t value = (prefix(3) << (bits + 8)) + low;
  unsigned n = bits;
  for (int i = 0; i < path->pos; i++) {
    unsigned p = path->code[i] >> 1;
    unsigned split = 1 + ((w - 1) * p) / 256;
    if (path->code[i] & 1) {
      w -= split;
      value += split;
    } else
      w = split;
    while (w < 128) {
      w *= 2;
      value *= 2;
      ++n;
    }
  }
  apply_token(&q, word->step);
  size_t used = (size_t)(q.ptr - q.base);
  assert(q.r + 128 == w && q.n <= 32);
  assert((used - 3) * 8 + q.n == n);
  assert((prefix(used) << (q.n + 8)) + q.v == value);
  // The token writer emits whole words. Check every significant bit,
  // pending carry and trailing zero against the scalar accumulator.
  uint8_t stream[sizeof(bytes)];
  memset(stream, 0x55, sizeof(stream));
  memcpy(stream, bytes, used);
  QBits tail = q;
  tail.ptr = stream + used;
  tail.base = stream;
  VP8BitWriter tokens = {0};
  finish_tokens(&tail, &tokens);
  const unsigned total = 3 * 8 + n + 8;
  const unsigned padded = (total + 31) & ~31u;
  assert(padded <= 128 && tokens.pos * 8 == padded);
  assert(tokens.buf == stream && tokens.nb_bits == -8 && !tokens.run);
  __uint128_t actual = 0;
  for (size_t i = 0; i < tokens.pos; ++i) actual = actual * 256 + stream[i];
  assert(actual == value << (padded - total));
  assert(stream[used + 8] == 0x55);
  VP8BitWriter bw = {0};
  q.r += 128;
  finish(&q, &bw);
  used = bw.pos + bw.run;
  assert((unsigned)bw.range + 1 == w);
  assert((used - 3) * 8 + bw.nb_bits + 8 == n);
  assert((prefix(used) << (bw.nb_bits + 16)) + bw.value == value);
  checked++;
}

static void extremes(void) {
  for (int code = 0; code < 128; code++) {
    PathBits path = {{0}, 0};
    for (int i = 0; i < 7; i++) {
      int bit = (code >> i) & 1;
      qadd(&path, 255 * bit, bit);
    }
    QWord word;
    qmake(&word, path.code, path.pos);
    for (unsigned w = 128; w < 256; w++) {
      assert(((word.step[w - 128] >> 7) & 63) == 49);
      for (unsigned bits = 0; bits <= 32; bits++) check(&word, &path, w, bits);
    }
  }
}

static void decisions(void) {
  for (int code = 0; code < 512; code++) {
    PathBits path = {{code}, 1};
    QWord word;
    qmake(&word, path.code, path.pos);
    for (unsigned r = 0; r < 128; r++) {
      unsigned t = single[code][r], s = (t >> 7) & 7;
      assert(word.step[r] == (t & 1023u) + ((uint64_t)(t >> 10) << (s + 13)));
      check(&word, &path, r + 128, sample() % 33);
    }
  }
}

static void contexts(void) {
  QWord32 words[16], *pointers[16];
  for (int i = 0; i < 16; i++) pointers[i] = words + i;
  for (int k = 0; k < 8; k++)
    for (int id = 0; id < 96; id++) {
      uint8_t p[11];
      for (int j = 0; j < 11; j++)
        p[j] = (k == 0) ? 0 : (k == 1) ? 255 : (k == 2) ? 128 : sample() & 255;
      unsigned have = has_eob(id) ? 65535 : 65534;
      if (k > 4) have &= sample();
      const unsigned overflow = qtree32(pointers, id, have, p);
      for (int m = 0; m < 16; m++)
        if (have & (1u << m)) {
          PathBits path = qpath(p, id, m);
          assert(path.pos >= 1 && path.pos <= 7);
          QWord full;
          qmake(&full, path.code, path.pos);
          unsigned max_shift = 0;
          for (unsigned i = 0; i < 128; i++) {
            check(&full, &path, i + 128, sample() % 33);
            const uint64_t t = full.step[i];
            unsigned shift = (t >> 7) & 63;
            if (shift > max_shift) max_shift = shift;
            if (!(overflow & (1u << m))) {
              const uint32_t step = words[m].step[i];
              assert((step & 4095u) == (t & 8191u));
              assert((step >> 12) == (t >> 13));
            }
          }
          assert(((overflow >> m) & 1u) == (max_shift > 12));
        }
    }
}

int main(void) {
  QBits q = {0};
  assert(reserve(&q, 1));
  assert(reserve(&q, 64));
  free(q.base);
  decisions();
  contexts();
  extremes();
  printf("Verified %" PRIu64
         " VP8 boolean transitions including 49-bit shifts.\n",
         checked);
  return 0;
}
