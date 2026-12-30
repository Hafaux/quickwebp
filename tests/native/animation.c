/* SPDX-License-Identifier: Apache-2.0 */
#include <webp/quickwebp.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { W = 119, H = 77, N = 12, ROW = 4 * W + 7 };
static const qw_encode_options exact = {1, 75, 0};
static void update(uint8_t *pixels, int i) {
  if (i == 0) {
    unsigned v = 124;
    for (int j = 0; j < ROW * H; j++) {
      v = v * 1664525u + 1013904223;
      pixels[j] = v >> 24;
    }
  } else if (i == 9) {
    pixels[0] ^= 1;
    pixels[3] = 255;
    pixels[ROW * (H - 1) + 4 * W - 4] ^= 7;
    pixels[ROW * (H - 1) + 4 * W - 1] = 255;
  } else if (i != 5) {
    uint8_t *p = pixels + ROW * (2 * i + 1) + 4 * (7 * i + 1);
    p[0] ^= 13;
    p[3] = 0;
  }
}
static void limits(const uint8_t *data, size_t size) {
  qw_anim_limits l = QW_ANIM_LIMITS_INIT;
  qw_animation *a = NULL;
  l.frames = N - 1;
  assert(qw_animation_open(data, size, &l, &a) == QW_ERR_LIMIT && !a);
  l.frames = N;
  l.total_pixels = W * H * N - 1;
  assert(qw_animation_open(data, size, &l, &a) == QW_ERR_LIMIT && !a);
  l.total_pixels++;
  l.input_bytes = size - 1;
  assert(qw_animation_open(data, size, &l, &a) == QW_ERR_LIMIT && !a);
  l.input_bytes++;
  l.workspace_bytes = 4 * W * H;
  assert(qw_animation_open(data, size, &l, &a) == QW_ERR_LIMIT && !a);
  l.workspace_bytes = QW_DEFAULT_MAX_WORKSPACE_BYTES;
  l.pixels = W * H - 1;
  assert(qw_animation_open(data, size, &l, &a) == QW_ERR_LIMIT && !a);
  l.pixels++;
  assert(!qw_animation_open(data, size, &l, &a));
  qw_animation_free(a);
}
static void sparse(void) {
  uint8_t pixels[ROW * H], *data, *all;
  size_t size, full;
  qw_anim_encoder *e, *baseline;
  assert(!qw_anim_encoder_new(W, H, 65535, 0xdeadbeef, NULL, &e));
  assert(!qw_anim_encoder_new(W, H, 0, 0, NULL, &baseline));
  assert(!qw_anim_encoder_set_key_interval(baseline, 1));
  assert(!qw_anim_encoder_set_chunk(e, "EXIF", (const uint8_t *)"abc", 3));
  assert(qw_anim_encoder_set_chunk(e, "ANMF", pixels, 1) == QW_ERR_INVALID_ARG);
  assert(qw_anim_encoder_add(e, pixels, 4 * W - 1, 0, &exact) == QW_ERR_INVALID_ARG);
  for (int i = 0; i < N; i++) {
    update(pixels, i);
    assert(!qw_anim_encoder_add(e, pixels, ROW, 11 * i, &exact));
    assert(!qw_anim_encoder_add(baseline, pixels, ROW, 11 * i, &exact));
  }
  assert(!qw_anim_encoder_assemble(e, &data, &size));
  assert(!qw_anim_encoder_assemble(baseline, &all, &full));
  printf("Sparse %zu, full %zu bytes\n", size, full);
  assert(size * 8 < full);
  qw_free(all);
  qw_anim_encoder_free(e);
  qw_anim_encoder_free(baseline);
  qw_animation *a;
  assert(!qw_animation_open(data, size, NULL, &a));
  const qw_anim_info *info = qw_animation_info(a);
  assert(info->width == W && info->height == H && info->loop_count == 65535 &&
         info->bgcolor == 0xdeadbeef && info->animated);
  assert(info->frame_count == N && info->duration_ms == 11 * N * (N - 1) / 2);
  size_t len;
  assert(!memcmp(qw_animation_chunk(a, "EXIF", &len), "abc", 3) && len == 3);
  assert(!qw_animation_frame(a, N));
  const uint8_t *rgba;
  for (int pass = 0; pass < 2; pass++) {
    uint64_t time = 0;
    for (int i = 0; i < N; i++) {
      update(pixels, i);
      const qw_anim_frame *f = qw_animation_frame(a, i);
      assert(f && f->duration_ms == 11 * i && f->lossless);
      if (i == 9)
        assert(!f->replace && f->width == W && f->height == H && f->size < 256);
      else if (i)
        assert(f->width <= 2 && f->height <= 2);
      assert(!qw_animation_next(a, &rgba, &time) && time == (unsigned)(11 * i * (i + 1) / 2));
      for (int y = 0; y < H; y++) assert(!memcmp(rgba + y * 4 * W, pixels + y * ROW, W * 4));
      uint8_t *image;
      int w, h;
      assert(!qw_animation_extract(a, i, &image, &len));
      assert(!qw_get_info(image, len, &w, &h) && w == f->width && h == f->height);
      qw_free(image);
    }
    assert(qw_animation_next(a, &rgba, NULL) == QW_ERR_INVALID_ARG);
    qw_animation_reset(a);
  }
  qw_animation_free(a);
  limits(data, size);
  assert(qw_animation_open(data, 0, NULL, &a) == QW_ERR_INVALID_DATA && !a);
  for (size_t n = 0; n < size; n += 31) assert(qw_animation_open(data, n, NULL, &a) && !a);
  const int offsets[] = {4, 16, 20, 34, 48, 52, 58, 66 + 6};
  for (size_t i = 0; i < sizeof(offsets) / sizeof(offsets[0]); i++) {
    data[offsets[i]] ^= 255;
    assert(qw_animation_open(data, size, NULL, &a) && !a);
    data[offsets[i]] ^= 255;
  }
  qw_free(data);
}
static void expanding_bounds(void) {
  uint8_t pixels[ROW * H], *data;
  size_t size;
  qw_anim_encoder *e;
  assert(!qw_anim_encoder_new(W, H, 0, 0, NULL, &e));
  update(pixels, 0);
  assert(!qw_anim_encoder_add(e, pixels, ROW, 1, &exact));
  /* The first and last differing rows establish neither horizontal edge.
   * Exercise odd origins, unaligned rows and changes under zero alpha. */
  pixels[ROW * 5 + 4 * 61] ^= 1;
  pixels[ROW * 18 + 4 * 11 + 1] ^= 2;
  pixels[ROW * 41 + 4 * 100 + 2] ^= 4;
  pixels[ROW * 67 + 4 * 24 + 3] ^= 8;
  pixels[ROW * 18 + 4 * 11 + 3] = 0;
  assert(!qw_anim_encoder_add(e, pixels, ROW, 2, &exact));
  pixels[ROW * 18 + 4 * 11 + 2] ^= 1;
  for (int y = 0; y < H; y++) pixels[ROW * y + 4 * W] ^= 1;
  assert(!qw_anim_encoder_add(e, pixels, ROW, 3, &exact));
  assert(!qw_anim_encoder_assemble(e, &data, &size));
  qw_anim_encoder_free(e);

  qw_animation *a;
  assert(!qw_animation_open(data, size, NULL, &a));
  const qw_anim_frame *f = qw_animation_frame(a, 1);
  assert(f && f->x == 10 && f->y == 4 && f->width == 91 && f->height == 64);
  f = qw_animation_frame(a, 2);
  assert(f && f->x == 10 && f->y == 18 && f->width == 2 && f->height == 1);
  const uint8_t *rgba;
  for (int i = 0; i < 3; i++) assert(!qw_animation_next(a, &rgba, NULL));
  for (int y = 0; y < H; y++) assert(!memcmp(rgba + y * 4 * W, pixels + y * ROW, W * 4));
  qw_animation_free(a);
  qw_free(data);
}
static void overlay(uint8_t *pixels, int i) {
  if (!i) {
    update(pixels, 0);
    return;
  }
  pixels[0] ^= 11;
  pixels[3] = 255;
  pixels[ROW * (H - 1) + 4 * (W - 1)] ^= 7;
  pixels[ROW * (H - 1) + 4 * W - 1] = 255;
  if (i == 3) {
    pixels[ROW * 19 + 4 * 39 + 2] ^= 17;
    pixels[ROW * 19 + 4 * 39 + 3] = 0;
  }
}
static void consecutive_patches(void) {
  uint8_t pixels[ROW * H], *data;
  size_t size;
  qw_anim_limits limits = QW_ANIM_LIMITS_INIT;
  const qw_encode_options options = {1, 75, 1};
  /* Measure once, then use an exact budget and one byte less. */
  for (int pass = 0; pass < 3; pass++) {
    qw_anim_encoder *e;
    assert(!qw_anim_encoder_new(W, H, 0, 0, &limits, &e));
    assert(!qw_anim_encoder_set_key_interval(e, 5));
    for (int i = 0; i < 8; i++) {
      overlay(pixels, i);
      if (i == 2) {
        const qw_encode_options invalid = {1, 101, 1};
        assert(qw_anim_encoder_add(e, pixels, ROW, 1, &invalid) == QW_ERR_INVALID_ARG);
      }
      qw_status s = qw_anim_encoder_add(e, pixels, ROW, 1, &options);
      assert(s == (pass == 2 && i == 7 ? QW_ERR_LIMIT : QW_OK));
    }
    if (pass == 2) {
      qw_anim_encoder_free(e);
      break;
    }
    assert(!qw_anim_encoder_assemble(e, &data, &size));
    qw_anim_encoder_free(e);
    if (pass) assert(size == limits.input_bytes);
    limits.input_bytes = pass ? size - 1 : size;
    qw_animation *a;
    assert(!qw_animation_open(data, size, NULL, &a));
    for (int i = 0; i < 8; i++) {
      overlay(pixels, i);
      const qw_anim_frame *f = qw_animation_frame(a, i);
      assert(f && f->replace == (!i || i == 3 || i == 5));
      const uint8_t *rgba;
      assert(!qw_animation_next(a, &rgba, NULL));
      for (int y = 0; y < H; y++) assert(!memcmp(rgba + y * 4 * W, pixels + y * ROW, W * 4));
    }
    qw_animation_free(a);
    qw_free(data);
  }
}
static void rectangles(void) {
  qw_encoder *codec = qw_encoder_new();
  qw_anim_encoder *e;
  assert(!qw_anim_encoder_new(6, 4, 0, 0xff123456, NULL, &e));
  uint8_t pixels[16] = {200, 0, 50, 128, 3, 7, 9, 0, 11, 22, 33, 255, 255, 0, 0, 4};
  uint8_t *image, *data;
  size_t n, size;
  assert(!qw_encoder_encode(codec, pixels, 2, 2, 8, &exact, &image, &n));
  assert(qw_anim_encoder_push(e, image, n, 1, 0, 12, 0, 1) == QW_ERR_INVALID_ARG);
  assert(qw_anim_encoder_push(e, image, n, 6, 0, 12, 0, 1) == QW_ERR_DIMENSIONS);
  assert(!qw_anim_encoder_push(e, image, n, 2, 2, 0xffffff, 0, 1));
  assert(!qw_anim_encoder_push(e, image, n, 2, 2, 1, 1, 0));
  qw_free(image);
  assert(!qw_encoder_encode(codec, pixels, 2, 2, 8, NULL, &image, &n));
  assert(!qw_anim_encoder_push(e, image, n, 0, 0, 0, 0, 1));
  qw_free(image);
  qw_encoder_free(codec);
  assert(!qw_anim_encoder_assemble(e, &data, &size));
  qw_anim_encoder_free(e);
  qw_animation *a;
  assert(!qw_animation_open(data, size, NULL, &a));
  assert(qw_animation_frame(a, 2)->has_alpha && !qw_animation_frame(a, 2)->lossless);
  const uint8_t *rgba;
  uint64_t time;
  assert(!qw_animation_next(a, &rgba, &time) && !memcmp(rgba + 56, pixels, 8) && !rgba[3]);
  assert(!qw_animation_next(a, &rgba, &time) && rgba[59] == 192 && time == 0x1000000);
  assert(!qw_animation_next(a, &rgba, &time) && rgba[3] == 128 && !rgba[59]);
  qw_animation_free(a);
  qw_free(data);
}
int main(void) {
  sparse();
  expanding_bounds();
  consecutive_patches();
  rectangles();
  return 0;
}
