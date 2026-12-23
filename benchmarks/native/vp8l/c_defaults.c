/* Time the public lossless C API against one installed library at a time.
 * Compile without -DNDEBUG. The program checks each warmup round trip. */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "quickwebp.h"

#ifdef NDEBUG
#error Build the benchmark with assertions.
#endif

enum { SINGLE, REUSE, FAST_ONE, FAST_AUTO, COMPACT, COUNT };

static uint64_t now_ns(void) {
  struct timespec ts;
  assert(clock_gettime(CLOCK_MONOTONIC, &ts) == 0);
  return (uint64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

int main(int argc, char** argv) {
  if (argc < 5 || (argc - 2) % 3 != 0) return 2;
  const int rounds = atoi(argv[1]);
  assert(rounds > 0 && rounds <= 1000);
  qw_encoder* ctx[COUNT] = {NULL};
  for (int j = REUSE; j < COUNT; ++j) {
    ctx[j] = qw_encoder_new();
    assert(ctx[j]);
    if (j == REUSE) continue;
    assert(qw_encoder_set_threads(ctx[j], j == FAST_ONE ? 1 : 0) == QW_OK);
  }
  for (int i = 0; i < (argc - 2) / 3; ++i) {
    const int w = atoi(argv[2 + 3 * i]), h = atoi(argv[3 + 3 * i]);
    assert(w > 0 && h > 0 && w <= 16384 && h <= 16384);
    const size_t bytes = (size_t)w * h * 4;
    uint8_t* src = malloc(bytes);
    FILE* file = fopen(argv[4 + 3 * i], "rb");
    assert(src && file && fread(src, 1, bytes, file) == bytes);
    assert(getc(file) == EOF && !ferror(file));
    fclose(file);
    size_t lengths[COUNT] = {0};
    for (int r = -1; r < rounds; ++r) {
      for (int k = 0; k < COUNT; ++k) {
        const int j = (k + i + r + COUNT) % COUNT;
        uint8_t* out = NULL;
        size_t length = 0;
        const qw_encode_options options = {1, 75, j == COMPACT};
        const uint64_t start = now_ns();
        qw_status status = j == SINGLE
            ? qw_encode_rgba(src, w, h, 4 * w, &options, &out, &length)
            : qw_encoder_encode(ctx[j], src, w, h, 4 * w, &options, &out, &length);
        assert(status == QW_OK && out && length);
        if (r < 0) {
          int width, height;
          uint8_t* pixels = NULL;
          assert(qw_decode_rgba(out, length, &pixels, &width, &height) == QW_OK);
          assert(width == w && height == h && !memcmp(src, pixels, bytes));
          qw_free(pixels);
          lengths[j] = length;
        }
        qw_free(out);
        const uint64_t elapsed = now_ns() - start;
        assert(lengths[j] == length);
        if (r >= 0)
          printf("%d %d %d %zu %" PRIu64 "\n", i, r, j, length, elapsed);
      }
    }
    assert(lengths[SINGLE] == lengths[REUSE]);
    assert(lengths[FAST_ONE] == lengths[FAST_AUTO]);
    free(src);
  }
  for (int j = REUSE; j < COUNT; ++j) qw_encoder_free(ctx[j]);
  return 0;
}
