/* SPDX-License-Identifier: Apache-2.0 */
/* Truncated, altered and spliced files for all decoders. The last input byte
 * sits right before an inaccessible page where the system has mmap(), so a
 * missing bounds check crashes even without a sanitizer.
 * invalid.c has the files with known answers.
 *   malformed [ROUNDS [SEED]]
 *   malformed --save DIRECTORY   writes the undamaged files, to start a fuzzer
 *   malformed --corpus FILE...   runs both entry points on each seed file */
#ifndef _WIN32
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1
#include <sys/mman.h>
#include <unistd.h>
#endif
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <webp/quickwebp.h>

#include "../libwebp/images.h"
#include "../fuzz/options.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

typedef struct {
  uint8_t *data;
  size_t size;
} File;

static size_t least(size_t a, size_t b) { return a < b ? a : b; }

static size_t room;
#ifndef _WIN32
static uint8_t *page, *fence;
#endif

static void open_fence(size_t bytes) {
#ifdef _WIN32
  room = bytes;
#else
  const size_t unit = (size_t)sysconf(_SC_PAGESIZE);
  room = (bytes + unit - 1) / unit * unit;
  page = mmap(NULL, room + unit, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  assert(page != MAP_FAILED);
  fence = page + room;
  assert(!mprotect(fence, unit, PROT_NONE));
#endif
}

enum { OPTIONS_HEADER = QUICKWEBP_OPTIONS_HEADER };

static void make_header(uint8_t *header, uint32_t seed) {
  for (int i = 0; i < OPTIONS_HEADER; ++i) {
    seed = seed * 1664525u + 1013904223u;
    header[i] = (uint8_t)(seed >> 24);
  }
}

static uint32_t file_seed(const uint8_t *data, size_t size) {
  uint32_t seed = 2166136261u ^ (uint32_t)size;
  const size_t head = size < 24 ? size : 24;
  for (size_t i = 0; i < head; ++i) seed = (seed ^ data[i]) * 16777619u;
  for (size_t i = size > head ? size - head : 0; i < size; ++i)
    seed = (seed ^ data[i]) * 16777619u;
  return seed;
}

static void run_options(const uint8_t *data, size_t size, const uint8_t *header) {
  assert(size + OPTIONS_HEADER <= room);
#ifdef _WIN32
  uint8_t *input = malloc(size + OPTIONS_HEADER);
  assert(input);
  memcpy(input, header, OPTIONS_HEADER);
  memcpy(input + OPTIONS_HEADER, data, size);
  QuickWebPOptionsFuzz(input, size + OPTIONS_HEADER);
  free(input);
#else
  uint8_t *fenced = fence - size;
  memcpy(fenced, data, size);
  uint8_t *combined = fenced - OPTIONS_HEADER;
  memcpy(combined, header, OPTIONS_HEADER);
  QuickWebPOptionsFuzz(combined, size + OPTIONS_HEADER);
#endif
}

static void run(const uint8_t *data, size_t size) {
  assert(size + OPTIONS_HEADER <= room);
  uint8_t header[OPTIONS_HEADER];
  make_header(header, file_seed(data, size));
#ifdef _WIN32
  uint8_t *copy = malloc(size + OPTIONS_HEADER);
  assert(copy);
  memcpy(copy + OPTIONS_HEADER, data, size);
  LLVMFuzzerTestOneInput(copy + OPTIONS_HEADER, size);
  free(copy);
  run_options(data, size, header);
#else
  uint8_t *fenced = fence - size;
  memcpy(fenced, data, size);
  LLVMFuzzerTestOneInput(fenced, size);
  /* The options entry point sees the same bytes, also against the page. */
  run_options(data, size, header);
#endif
}

static File encode(int kind, int w, int h, int lossless, int quality, int effort) {
  File f = {0};
  uint8_t *rgba = make_image(kind, w, h);
  qw_encoder *e = qw_encoder_new();
  const qw_encode_options o = {lossless, quality, effort};
  assert(rgba && e && !qw_encoder_encode(e, rgba, w, h, 4 * (size_t)w, &o, &f.data, &f.size));
  qw_encoder_free(e);
  free(rgba);
  return f;
}

static void damage(const File *f, const File *other, uint8_t *buffer) {
  size_t size = f->size;
  memcpy(buffer, f->data, size);
  const unsigned kind = test_random() % 8;
  if (kind < 5) {
    /* Headers and code tables are the most interesting part. */
    for (unsigned n = 1 + test_random() % 4; n--;) {
      const size_t reach = test_random() & 1 ? least(size, 96) : size;
      const size_t at = 12 + test_random() % (reach - 12);
      if (test_random() & 1) buffer[at] ^= (uint8_t)(1 << test_random() % 8);
      else buffer[at] = (uint8_t)test_random();
    }
  }
  if (kind == 5) {
    const size_t at = 20 + test_random() % (size - 20);
    const size_t n = other->size > at ? least(other->size, size) - at : 0;
    memcpy(buffer + at, other->data + at, n);
  }
  if (kind >= 4) size = 12 + test_random() % (size - 12);
  if (kind == 7) {
    /* Make the chunk sizes agree with the shorter file. */
    for (int i = 0; i < 4 && size > 20; ++i) {
      buffer[4 + i] = (uint8_t)((size - 8) >> 8 * i);
      if (memcmp(buffer + 12, "VP8X", 4)) buffer[16 + i] = (uint8_t)((size - 20) >> 8 * i);
    }
  }
  run(buffer, size);
}

static void save(const char *directory, const File *files, int count) {
  for (int i = 0; i < count; ++i) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/%d.webp", directory, i);
    FILE *f = fopen(path, "wb");
    assert(f && fwrite(files[i].data, 1, files[i].size, f) == files[i].size && !fclose(f));
  }
}

static File read_file(const char *path) {
  File f = {0};
  FILE *in = fopen(path, "rb");
  assert(in && !fseek(in, 0, SEEK_END));
  const long n = ftell(in);
  assert(n >= 0);
  rewind(in);
  f.size = (size_t)n;
  f.data = malloc(f.size ? f.size : 1);
  assert(f.data && fread(f.data, 1, f.size, in) == f.size && !fclose(in));
  return f;
}

static void corpus(int argc, char **argv) {
  const int count = argc - 2;
  File *files = calloc((size_t)count, sizeof(*files));
  uint8_t *header = malloc(OPTIONS_HEADER);
  assert(files && header);
  size_t most = 0;
  for (int i = 0; i < count; ++i) {
    files[i] = read_file(argv[i + 2]);
    most = files[i].size > most ? files[i].size : most;
  }
  open_fence(most + OPTIONS_HEADER);
  for (int i = 0; i < count; ++i) {
    run(files[i].data, files[i].size);
    /* Several option combinations per seed, all the way to the guard page. */
    const uint32_t seed = file_seed(files[i].data, files[i].size);
    for (unsigned k = 1; k < 48; ++k) {
      make_header(header, seed + k * 0x9e3779b9u);
      run_options(files[i].data, files[i].size, header);
    }
    free(files[i].data);
  }
  free(header);
  free(files);
  printf("%d seed files\n", count);
}

int main(int argc, char **argv) {
  const char *directory = argc > 2 && !strcmp(argv[1], "--save") ? argv[2] : NULL;
  const int rounds = argc > 1 ? atoi(argv[1]) : 4000;
  if (argc > 2 && !strcmp(argv[1], "--corpus")) {
    corpus(argc, argv);
    return 0;
  }
  static const int sizes[][2] = {{1, 1}, {17, 9}, {64, 64}, {130, 75}, {400, 300}, {640, 520}};
  enum { SIZES = sizeof(sizes) / sizeof(*sizes) };
  File files[IMAGE_KINDS * SIZES * 5];
  int count = 0;
  size_t most = 0;
  for (int kind = 0; kind < IMAGE_KINDS; ++kind)
    for (int i = 0; i < SIZES; ++i)
      /* The largest reach the parallel paths. Two kinds of them are enough. */
      for (int mode = 0; mode < 5 && (i + 1 < SIZES || kind == PHOTO || kind == SOFT_ALPHA); ++mode) {
        files[count] = mode < 2 ? encode(kind, sizes[i][0], sizes[i][1], 0, mode ? 90 : 40, mode)
                                : encode(kind, sizes[i][0], sizes[i][1], 1, 75, mode - 2);
        most = files[count].size > most ? files[count].size : most;
        ++count;
      }
  if (directory) {
    save(directory, files, count);
    for (int i = 0; i < count; ++i) qw_free(files[i].data);
    return 0;
  }
  if (argc > 2) test_state = (uint32_t)strtoul(argv[2], NULL, 0);
  open_fence(most + OPTIONS_HEADER);
  for (int i = 0; i < count; ++i) run(files[i].data, files[i].size);
  /* All short prefixes, which end inside each header field. */
  for (int i = 0; i < count; ++i)
    for (size_t n = 0; n < files[i].size && n < 64; ++n) run(files[i].data, n);
  uint8_t *buffer = malloc(most);
  assert(buffer);
  for (int i = 0; i < rounds; ++i)
    damage(&files[test_random() % count], &files[test_random() % count], buffer);
  free(buffer);
  for (int i = 0; i < count; ++i) qw_free(files[i].data);
  printf("%d files, %d damaged variants\n", count, rounds);
  return 0;
}
