/* SPDX-License-Identifier: Apache-2.0 */
/* Check a prediction threshold and force partition retries without giant images. */
#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum { HEADER_MAX = 1u << 19, TOKEN_MAX = 1u << 24 };
static size_t header_limit = HEADER_MAX, token_limit = TOKEN_MAX;
#define QW_MODE_LIMIT header_limit
#define QW_COEFF_LIMIT token_limit
#include "vp8/write.c"

enum { W = 513, H = 497, N = W * H * 4 };
static uint8_t input[N], decoded[N], original[N];

/* Opaque fixtures must never touch a mask or depend on the VP8L codec. */
uint8_t *qw_opacity_pack(uint8_t *a, int width, int height, int workers,
                         int dense, uint32_t *bytes) {
  (void)a;
  (void)width;
  (void)height;
  (void)workers;
  (void)dense;
  (void)bytes;
  abort();
}

static unsigned header(const uint8_t *image) {
  unsigned tag = image[0] | (image[1] << 8) | (image[2] << 16);
  return tag >> 5;
}

static unsigned exercise(int dense, int jobs, int compare) {
  uint8_t *data = NULL;
  size_t size = 0;
  qw_workspace mem;
  qw_workspace_init(&mem, QW_DEFAULT_CACHE_LIMIT);
  qw_status st = qw_vp8_write(&mem, jobs, dense, input, W, H, 4 * W, 98,
                                NULL, &data, &size);
  if (!header_limit) {
    assert(st == QW_ERR_PARTITION && !data && !size);
    qw_workspace_clear(&mem);
    return 0;
  }
  assert(st == QW_OK && data && size);
  qw_frame frame;
  assert(qw_parse(data, size, &frame) == QW_OK);
  assert(!frame.lossless && !frame.alpha && frame.width == W && frame.height == H);
  unsigned p0 = header(frame.image);
  assert(p0 && p0 < header_limit);
  assert(qw_vp8_read(&mem, jobs, &frame, decoded, 4 * W, NULL) == QW_OK);
  for (int i = 3; i < N; i += 4) assert(decoded[i] == 255);
  if (compare) assert(!memcmp(decoded, original, N));
  else memcpy(original, decoded, N);
  qw_workspace_clear(&mem);
  free(data);
  return p0;
}

static void retries(int dense) {
  header_limit = HEADER_MAX;
  token_limit = TOKEN_MAX;
  unsigned first = exercise(dense, 1, 0);
  /* One coefficient partition uses the chunk's remaining length. */
  token_limit = 1;
  exercise(dense, 6, 1);
  token_limit = TOKEN_MAX;
  /* The first retry forces large predictions, the second is uniform DC.
   * Each uses its own reconstructed pixels and must agree across workers. */
  header_limit = first;
  unsigned second = exercise(dense, 1, 0);
  assert(exercise(dense, 6, 1) == second);
  header_limit = second;
  unsigned third = exercise(dense, 6, 0);
  assert(exercise(dense, 1, 1) == third);
  header_limit = 0;
  exercise(dense, 6, 0);
  printf("VP8 %s header retries %u > %u > %u bytes\n",
         dense ? "compact" : "fast", first, second, third);
}

static void worst_header(void) {
  /* All 1,048,576 positions in a maximum frame. Make every possible
   * probability update, then encode all predictors using the last plan. */
  static const Prediction row[1024] = {{0}};
  static Alphabet book;
  qw_settings settings = {.groups = 1, .uvdc = -2};
  book.skip = -1;
  for (int i = 0; i < MODELS; ++i)
    for (int j = 0; j < 11; ++j)
      book.p[i][j] = 255 - qw_coeff_default[i / 24][i / 3 % 8][i % 3][j];
  Interval modes;
  start_partition(&modes, 4);
  emit_settings(&modes, &settings, &book, 8);
  for (int y = 0; y < 1024; ++y)
    emit_modes(&modes, &settings, &book, row, 1024, 1);
  assert(finish_partition(&modes) && modes.used < HEADER_MAX);
  free(modes.bytes);
  /* Check the physical field widths even with retries bypassed. */
  modes.used = HEADER_MAX;
  Interval parts[2] = {{0}};
  uint8_t *out = NULL;
  size_t size = 0;
  assert(wrap_webp(NULL, 1, 1, &modes, parts, 1, NULL, 0, &out, &size)
         == QW_ERR_PARTITION);
  modes.used = 1;
  parts[0].used = TOKEN_MAX;
  assert(wrap_webp(NULL, 1, 1, &modes, parts, 2, NULL, 0, &out, &size)
         == QW_ERR_PARTITION);
  assert(!out && !size);
}

/* Alternating edges start the two directional modes at equal error.
 * Each edited sample then moves four squared units toward horizontal.
 * Choosing the wrong direction also changes future reconstructed edges. */
static void check_direction_boundary(void) {
  uint8_t src[256], prediction[256], top[16], left[16];
  for (int i = 0; i < 16; ++i) {
    top[i] = i & 1 ? 127 : 129;
    left[i] = i & 1 ? 129 : 127;
  }
  for (int edits = 4; edits <= 6; ++edits) {
    for (int y = 0; y < 16; ++y)
      for (int x = 0; x < 16; ++x)
        src[y * 16 + x] = (uint8_t)(top[x] + left[y] - 128);
    for (int i = 0; i < edits; ++i) --src[2 * i];
    int mode = choose_luma(src, 16, top, left, 108, 1, 1, prediction, 0,
                           NULL, NULL);
    assert(mode == (edits < 5 ? 2 : 3));
    for (int i = 0; i < 256; ++i)
      assert(prediction[i] == (edits < 5 ? top[i % 16] : left[i / 16]));
  }
}

int main(void) {
  check_direction_boundary();
  init_writer();
  uint32_t r = 1;
  for (int i = 0; i < N; ++i) {
    r = r * 1664525u + 1013904223u;
    input[i] = (i & 3) == 3 ? 255 : (i / (4 * W) < 112 ? 128 : (r >> 24));
  }
  worst_header();
  retries(0);
  retries(1);
  return 0;
}
