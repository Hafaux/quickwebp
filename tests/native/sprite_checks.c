/* SPDX-License-Identifier: Apache-2.0
 * Exercise the C interface independently from the Python implementation.
 * Scalar math deliberately uses a different indexing convention. */
#include <assert.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pixel.h"
#include "quicksprites.h"

static uint32_t seed = 375193;
static unsigned random_u(void) {
  seed = seed * 1664525u + 1013904223u;
  return seed;
}

static qs_view buffer(int w, int h, size_t extra) {
  const size_t stride = w * 4u + extra;
  const size_t n = (h - 1) * stride + w * 4u;
  uint8_t* mem = malloc(n + 1);
  assert(mem);
  memset(mem, 0xab, n + 1);
  return (qs_view){mem + 1, n, stride, w, h};
}
static void drop(qs_view image) {
  assert(image.data[-1] == 0xab);
  free(image.data - 1);
}

static uint8_t* at(qs_view im, int x, int y) {
  assert(x >= 0 && x < im.width && y >= 0 && y < im.height);
  return im.data + im.stride * y + x * 4;
}
static void populate(qs_view image) {
  for (int y = 0; y < image.height; y++)
    for (int x = 0; x < image.width; x++) {
      uint8_t* p = at(image, x, y);
      const uint32_t sample = random_u();
      memcpy(p, &sample, 4);
      if ((x + y) % 11 == 0) p[3] = 0;
      if ((x + 2 * y) % 13 == 0) p[3] = 255;
    }
}

static void pixel(uint8_t* dst, const uint8_t* src, int over, int opacity) {
  int a = (src[3] * opacity + 127) / 255;
  if (!over) {
    memcpy(dst, src, 3);
    dst[3] = (uint8_t)a;
    return;
  }
  if (a == 0) return;
  int b = dst[3] * (255 - a), total = a * 255 + b;
  for (int k = 0; k < 3; k++) {
    int value = src[k] * a * 255 + dst[k] * b;
    dst[k] = (uint8_t)((2 * value + total) / (2 * total));
  }
  dst[3] = (uint8_t)((total + 127) / 255);
}

static void reference(qs_view target, const qs_command* op, qs_view input) {
  int turn = ((int)op->angle / 90 % 4 + 4) % 4;
  assert(op->sw == op->width && op->sh == op->height);
  for (int row = 0; row < op->sh; row++) {
    for (int col = 0; col < op->sw; col++) {
      int x = (op->flags & QS_FLIP_X) ? op->sw - 1 - col : col;
      int y = (op->flags & QS_FLIP_Y) ? op->sh - 1 - row : row;
      int w = op->sw, h = op->sh;
      for (int k = 0; k < turn; k++) {
        int u = x;
        x = h - 1 - y;
        y = u;
        int n = w;
        w = h;
        h = n;
      }
      const uint8_t* src = at(input, op->sx + col, op->sy + row);
      int n = op->extrude;
      for (int r = y - (y == 0 ? n : 0); r <= y + (y == h - 1 ? n : 0); r++) {
        int dy = r + op->y;
        if (dy < 0 || dy >= target.height) continue;
        for (int p = x - (x == 0 ? n : 0); p <= x + (x == w - 1 ? n : 0); p++) {
          int dx = p + op->x;
          if (dx < 0 || dx >= target.width) continue;
          pixel(at(target, dx, dy), src, op->flags & QS_OVER, op->opacity);
        }
      }
    }
  }
}

static qs_command draw(qs_view src, int x, int y, int angle) {
  return (qs_command){.src = src,
                      .x = x,
                      .y = y,
                      .sw = src.width,
                      .sh = src.height,
                      .width = src.width,
                      .height = src.height,
                      .angle = angle,
                      .opacity = 255};
}
static void same(qs_view a, qs_view b) {
  assert(a.length == b.length);
  if (memcmp(a.data, b.data, a.length)) {
    for (size_t i = 0; i < a.length; i++)
      if (a.data[i] != b.data[i]) {
        fprintf(stderr, "Offset %zu expected %u observed %u\n", i, a.data[i],
                b.data[i]);
        break;
      }
    abort();
  }
}

static int enlargements(qs_context* serial, qs_context* pool) {
  const int widths[] = {15,  16,  17,  31,   32,   63,   64,   65,   191,
                        192, 193, 385, 2047, 2048, 2049, 2077, 4097, 16384};
  int calls = 0;
  for (size_t i = 0; i < sizeof(widths) / sizeof(*widths); i++) {
    int w = widths[i], h = i == 10 ? 2051 : i == 16 ? 257 : 23;
    int sw = qs_min(w, 16 + (int)i * 5), sh = h > 100 ? 41 : 26;
    qs_view src = buffer(sw + 5, sh + 3, 7), ref = buffer(w, h, 3),
            out = buffer(w, h, 3);
    populate(src);
    for (int q = 0; q < 8; q++) {
      const int crop = (q & 1) ? 0 : q + 1;
      qs_command op = draw(src, -crop, 0, (q & 4) ? 180 : 0);
      op.sw = sw;
      op.sh = sh;
      op.sx = 1;
      op.sy = 2;
      op.width = qs_min(QS_SIDE, w + crop);
      op.height = h;
      op.flags = ((q & 1) ? QS_FLIP_X : 0) | ((q & 2) ? QS_FLIP_Y : 0);
      if (op.width < w + crop) op.x = 0;
      double ax = ((q & 1) != 0) ^ ((q & 4) != 0) ? -1 : 1;
      double ay = ((q & 2) != 0) ^ ((q & 4) != 0) ? -1 : 1;
      for (int y = 0; y < h; y++) {
        int sy = (int)((y + .5 - h * .5) * (ay * sh / h) + sh * .5);
        for (int x = 0; x < w; x++) {
          int sx =
              (int)((x - op.x + .5 - op.width * .5) * (ax * sw / op.width) +
                    sw * .5);
          memcpy(at(ref, x, y), at(src, op.sx + sx, op.sy + sy), 4);
        }
      }
      qs_plan* plan = NULL;
      assert(qs_compile(serial, w, h, &op, 1, &plan) == QS_OK);
      assert(qs_cache_samples(plan, 1) == 0);
      for (int pass = 0; pass < 4; pass++) {
        if (pass == 2) {
          const size_t budget = (size_t)(w + h) * 4;
          size_t bytes = qs_cache_samples(plan, budget);
          assert(bytes == 0 || bytes == budget);
#ifdef QS_MATRIX_TILES
          if (sw >= 16) assert(bytes == budget);
#endif
        }
        memset(out.data, 0xab, out.length);
        assert(qs_render(pass & 1 ? pool : serial, plan, &out, QS_KEEP, 0) ==
               QS_OK);
        same(ref, out);
        calls++;
      }
      qs_free(plan);
    }
    drop(out);
    drop(ref);
    drop(src);
  }
  return calls;
}

static int raster(qs_context* serial, qs_context* pool) {
  qs_view src = buffer(131, 117, 7), dst = buffer(347, 281, 9),
          want = buffer(347, 281, 9);
  populate(src);
  populate(dst);
  memcpy(want.data, dst.data, dst.length);
  int calls = 0;
  for (int f = 0; f < 16; f++)
    for (int angle = -360; angle <= 450; angle += 90) {
      for (int i = 0; i < 5; i++) {
        qs_command op = draw(src, (int)(random_u() % 390) - 85,
                             (int)(random_u() % 320) - 75, angle);
        op.flags = f;
        const int opacity[] = {0, 1, 123, 254, 255};
        op.opacity = opacity[i];
        op.sx = (int)(random_u() % 17);
        op.sy = (int)(random_u() % 19);
        op.width = op.sw = 1 + (int)(random_u() % (src.width - op.sx));
        op.height = op.sh = 1 + (int)(random_u() % (src.height - op.sy));
        reference(want, &op, src);
        assert(qs_blit(pool, &op, &dst) == QS_OK);
        same(want, dst);
        calls++;
      }
    }
  qs_view tiled = buffer(947, 845, 3), out = buffer(947, 845, 3);
  qs_command layers[48];
  for (int i = 0; i < 48; i++) {
    qs_command op = draw(src, i % 8 * 123 - 19, i / 8 * 129, 90 * (i % 4));
    op.width = 107 + (int)(random_u() % 50);
    op.height = 104 + (int)(random_u() % 61);
    op.flags = (int)(random_u() % 16);
    if (i % 3) op.angle = i * 15.25;
    if (i % 7) op.opacity = (int)(random_u() % 256);
    layers[i] = op;
  }
  qs_plan* plan = NULL;
  assert(qs_compile(serial, out.width, out.height, layers, 48, &plan) == QS_OK);
  assert(qs_render(serial, plan, &tiled, 1, 0x2367ffff) == QS_OK);
  assert(qs_cache_samples(plan, 1) == 0);
  const size_t bytes = qs_cache_samples(plan, 32u << 20);
  assert(bytes > 0 && bytes <= 32u << 20);
  assert(qs_cache_samples(plan, 32u << 20) == bytes);
  for (int i = 0; i < 3; i++) {
    assert(qs_render(pool, plan, &out, 1, 0x2367ffff) == QS_OK);
    same(tiled, out);
  }
  qs_free(plan);
  qs_command edge = draw(src, INT_MIN, INT_MAX, 90);
  assert(qs_blit(pool, &edge, &dst) == QS_OK);
  same(want, dst);
  edge.angle = INFINITY;
  assert(qs_blit(pool, &edge, &dst) == QS_INVALID);
  edge = draw(dst, 0, 0, 0);
  assert(qs_blit(pool, &edge, &dst) == QS_ALIAS);
  qs_view empty = dst;
  empty.length--;
  assert(qs_fill(&empty, 0) == QS_INVALID);
  assert(qs_fill(&dst, 0) == QS_OK);
  qs_rect rect;
  assert(qs_bounds(&dst, 0, &rect) == QS_OK && rect.w == 0 && rect.h == 0);
  at(dst, 268, 267)[3] = 128;
  at(dst, 37, 5)[3] = 129;
  assert(qs_bounds(&dst, 127, &rect) == QS_OK && rect.w == 232 &&
         rect.h == 263 && rect.x == 37 && rect.y == 5);
  assert(qs_bounds(&dst, 128, &rect) == QS_OK && rect.w == 1 && rect.h == 1);
  drop(tiled);
  drop(out);
  drop(src);
  drop(dst);
  drop(want);
  return calls;
}

#ifndef QS_RAW_TEST
static void compressed(qs_context* serial, qs_context* pool) {
  qs_view src = buffer(101, 107, 1), dst = buffer(920, 920, 1),
          want = buffer(920, 920, 1);
  populate(src);
  qs_view web = {.width = src.width, .height = src.height};
  assert(wll_encode_rgba(src.data, src.width, src.height, src.stride, &web.data,
                         &web.length) == WLL_OK);
  qs_context* raw = qs_create(1, NULL);
  assert(raw);
  for (int mode = 0; mode < 4; mode++) {
    qs_command ops[64];
    for (int y = 0; y < want.height; y++)
      memset(at(want, 0, y), 0, (size_t)want.width * 4);
    for (int i = 0; i < 64; i++) {
      int overlap = mode == 2, border = mode < 2 ? mode + 1 : 0;
      int step = overlap ? 75 : 115;
      int encoded = (mode != 3 || i % 3 != 0);
      qs_command op = draw(encoded ? web : src, i % 8 * step + 3,
                           i / 8 * step + 3, 90 * (i % 4));
      op.flags = encoded ? QS_WEBP : 0;
      op.extrude = border;
      if (i % 7 == 3) op.flags |= QS_FLIP_X;
      if (!border && i % 4 != 1) {
        op.flags |= QS_OVER;
        op.opacity = 157;
      }
      if (mode == 3 && i % 4 == 0) {
        op.sx = 1;
        op.sy = 2;
        op.sw = op.width = 81;
        op.sh = op.height = 87;
      }
      reference(want, &op, src);
      ops[i] = op;
    }
    qs_plan* plan = NULL;
    assert(qs_compile(raw, 920, 920, ops, 64, &plan) == QS_NEED_CODEC && !plan);
    assert(qs_compile(serial, 920, 920, ops, 64, &plan) == QS_OK);
    assert(qs_render(raw, plan, &dst, 1, 0) == QS_NEED_CODEC);
    for (int r = 0; r < 4; r++) {
      assert(qs_render(r == 0 ? serial : pool, plan, &dst, 1, 0) == QS_OK);
      same(want, dst);
    }
    qs_free(plan);
  }
  for (int mode = 0; mode < 8; mode++) {
    qs_view images[32];
    qs_frame frames[32];
    const int trim = mode & 1;
    for (int i = 0; i < 32; i++) {
      images[i] = (trim || i % 3 == 0) ? src : web;
      if (!images[i].stride && i % 3 == 1)
        images[i].width = images[i].height = 0;
    }
    qs_options opts = {.max_width = 2048,
                       .max_height = 2048,
                       .allow_rotate = 1,
                       .padding = 1,
                       .extrude = 2,
                       .trim = trim,
                       .tight = (mode >> 1) & 1,
                       .power_of_two = (mode >> 2) & 1};
    int w, h;
    qs_plan* sheet = NULL;
    assert(qs_compile_atlas(pool, &opts, images, 32, frames, &w, &h, &sheet) ==
           QS_OK);
    qs_view actual = buffer(w, h, 3), truth = buffer(w, h, 3);
    for (int y = 0; y < h; y++) memset(at(truth, 0, y), 0, (size_t)w * 4);
    for (int i = 0; i < 32; i++) {
      qs_frame f = frames[i];
      assert(f.original_w == src.width && f.original_h == src.height);
      qs_command op = draw(src, f.x, f.y, f.rotated ? 90 : 0);
      op.sw = op.width = f.sw;
      op.sh = op.height = f.sh;
      op.sx = f.sx;
      op.sy = f.sy;
      op.extrude = 2;
      reference(truth, &op, src);
    }
    memset(images, 0, sizeof(images));
    assert(qs_render(pool, sheet, &actual, 1, 0) == QS_OK);
    same(truth, actual);
    qs_free(sheet);
    drop(truth);
    drop(actual);
  }
  qs_destroy(raw);
  wll_free(web.data);
  drop(src);
  drop(want);
  drop(dst);
}

#endif

static void check_packed_blend(void) {
  for (unsigned opacity = 0; opacity < 256; opacity++) {
    for (unsigned d = 0; d < 256; d++) {
      for (unsigned s = 0; s < 256; s += 4) {
        uint8_t want[16], got[16], source[16];
        for (unsigned k = 0; k < 4; k++) {
          uint8_t* src = source + 4 * k;
          uint8_t* dst = want + 4 * k;
          src[0] = (uint8_t)(s + k);
          src[1] = (uint8_t)d;
          src[2] = (uint8_t)(255 - s - k);
          src[3] = (uint8_t)opacity;
          dst[0] = (uint8_t)d;
          dst[1] = (uint8_t)(s + k);
          dst[2] = (uint8_t)(255 - d);
          dst[3] = 255;
          memcpy(got + 4 * k, dst, 4);
          pixel(dst, src, 1, 255);
        }
        qs_store4(got, qs_load4(source), 1, 255);
        assert(!memcmp(want, got, 16));
      }
    }
  }
}

static int pack_checks(void) {
  int successful = 0;
  for (int rep = 0; rep < 512; rep++) {
    int count = 1 + (int)(random_u() % 192);
    qs_item items[192], backup[192];
    for (int i = 0; i < count; i++) {
      items[i] = (qs_item){.width = (int)(random_u() % 77) + 1,
                           .height = (int)(random_u() % 58) + 1};
      if (rep % 4 == 1) items[i].width = items[i].height = 13;
    }
    memcpy(backup, items, count * sizeof(*items));
    int w, h, border = rep % 5, rotate = (rep % 3) != 0, pot = rep % 2;
    int status = (rep < 256 ? qs_pack : qs_pack_fast)(
        items, count, 1536, 1111, rotate, border, pot, &w, &h);
    assert(status == QS_OK && w <= 1536 && h <= 1111);
    if (pot) assert(!(w & (w - 1)) && !(h & (h - 1)));
    uint8_t* used = calloc((size_t)w * h, 1);
    assert(used);
    for (int i = 0; i < count; i++) {
      qs_item p = items[i];
      assert(p.width == backup[i].width && p.height == backup[i].height);
      assert(!p.rotated || rotate);
      int x1 = p.x + (p.rotated ? p.height : p.width) + border;
      int y1 = p.y + (p.rotated ? p.width : p.height) + border;
      assert(p.x >= border && p.y >= border && x1 <= w && y1 <= h);
      for (int y = p.y - border; y < y1; y++)
        for (int x = p.x - border; x < x1; x++) {
          assert(!used[y * w + x]);
          used[y * w + x] = 1;
        }
    }
    free(used);
    successful++;
  }
  return successful;
}

static int frame_sampling(qs_context* serial, qs_context* pool) {
  int calls = 0;
  for (int turn = 0; turn < 2; turn++) {
    for (int small = 0; small < 3; small++) {
      const int w = small == 1 ? 1 : 45, h = small == 2 ? 1 : 36;
      const int ow = w + 7, oh = h + 11;
      qs_view original = buffer(ow, oh, 1),
              stored = buffer(turn ? h : w, turn ? w : h, 17);
      qs_view truth = buffer(92, 105, 5), out = buffer(92, 105, 5);
      populate(stored);
      for (int y = 0; y < oh; y++)
        memset(at(original, 0, y), 0, (size_t)ow * 4);
      for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
          memcpy(at(original, x + 2, y + 7),
                 at(stored, turn ? h - 1 - y : x, turn ? x : y), 4);
        }
      const double angles[] = {-74.375, 45, 0, 90, 180, 270, 480.0625};
      for (int k = 0; k < 56; k++) {
        qs_command op = draw(original, -3, 8, 0);
        op.angle = angles[k % 7];
        op.width = 66;
        op.height = 81;
        op.flags = (k / 7) % 8 * 2;
        if (k % 3) {
          op.flags |= QS_OVER;
          op.opacity = k % 3 == 1 ? 255 : 189;
        }
        memset(truth.data, 0xda, truth.length);
        assert(qs_blit(serial, &op, &truth) == QS_OK);
        op.src = stored;
        op.sx = 2;
        op.sy = 7;
        op.flags |= QS_FRAME | (turn ? QS_STORED_90 : 0);
        qs_plan* plan = NULL;
        assert(qs_compile(serial, out.width, out.height, &op, 1, &plan) ==
               QS_OK);
        for (int p = 0; p < 2; p++) {
          if (p) assert(qs_cache_samples(plan, 1u << 20) > 0);
          memset(out.data, 0xda, out.length);
          assert(qs_render(p ? pool : serial, plan, &out, QS_KEEP, 0) == QS_OK);
          same(truth, out);
          calls++;
        }
        qs_free(plan);
      }
      qs_command op = draw(stored, 0, 0, 0);
      op.flags = QS_STORED_90;
      assert(qs_blit(pool, &op, &out) == QS_INVALID);
      op.flags = QS_FRAME;
      op.sx = 1;
      assert(qs_blit(pool, &op, &out) == QS_INVALID);
      drop(out);
      drop(truth);
      drop(stored);
      drop(original);
    }
  }
  return calls;
}

static int packed_reversals(qs_context* serial, qs_context* pool) {
  const int widths[] = {15, 16,  17,  31,  32,  63,   64,
                        65, 191, 192, 193, 385, 1441, 2305};
  int calls = 0;
  for (size_t i = 0; i < sizeof(widths) / sizeof(*widths); i++) {
    const int w = widths[i], h = w > 1000 ? w : 17;
    qs_view src = buffer(w, h, 0), ref = buffer(w, h, 0);
    uint8_t* mem = malloc(src.length + 80);
    assert(mem);
    populate(src);
    qs_command op = draw(src, 0, 0, 180);
    for (size_t j = 0; j < src.length; j += 4)
      memcpy(ref.data + j, src.data + src.length - j - 4, 4);
    for (int f = 0; f < (w > 1000 ? 2 : 17); f++) {
      const int prefix = f ? 4 * f : 1;
      qs_view got = {mem + prefix, src.length, src.stride, w, h};
      for (int pass = 0; pass < 2; pass++) {
        memset(mem, 0xa3, src.length + 80);
        assert(qs_blit(pass ? pool : serial, &op, &got) == QS_OK);
        same(ref, got);
        for (int p = 0; p < prefix; p++) assert(mem[p] == 0xa3);
        for (int p = prefix; p < 80; p++) assert(mem[p + got.length] == 0xa3);
        calls++;
      }
    }
    free(mem);
    drop(ref);
    drop(src);
  }
  return calls;
}

static int turns_and_copies(qs_context* serial, qs_context* pool) {
  /* Exercise vector boundaries on both axes with arbitrary byte offsets,
   * padded rows and clipped subrectangles. Each reference walks the source
   * pixels and places them individually. */
  static const int sides[] = {1,   3,   7,   8,   15,  16,  17,  23,  31,
                              32,  33,  48,  63,  64,  65,  95,  96,  97,
                              125, 127, 128, 129, 192, 255, 256, 257, 511};
  const int count = (int)(sizeof(sides) / sizeof(*sides));
  int cases = 0;
  for (int i = 0; i < count; i++) {
    int w = sides[i], h = sides[(i * 7 + 3) % count];
    qs_view src = buffer(w + 3, h + 7, (size_t)(i % 9));
    populate(src);
    for (int q = 0; q < 4; q++) {
      int tw = (q & 1 ? h : w) + 5, th = (q & 1 ? w : h) + 4;
      qs_view got = buffer(tw, th, (size_t)(i % 11));
      qs_view want = buffer(tw, th, (size_t)(i % 11));
      for (int f = 0; f < 4; f++) {
        qs_command op = draw(src, f & 1 ? -2 : 3, f & 2 ? -3 : 1, 90 * q);
        op.sx = 1;
        op.sy = 3;
        op.width = op.sw = w;
        op.height = op.sh = h;
        op.flags = f << 1;
        reference(want, &op, src);
        for (int p = 0; p < 2; p++) {
          assert(qs_blit(p ? pool : serial, &op, &got) == QS_OK);
          same(want, got);
          cases++;
          /* Disallow an accidental no-op in the next call. */
          memset(got.data, 0xab, got.length);
        }
        memset(want.data, 0xab, want.length);
      }
      drop(got);
      drop(want);
    }
    drop(src);
  }
  return cases;
}

/* Probe a selection of corners and interior coordinates without allocating
 * the large images. The inverse mapping below is independent of qs_walk. */
static void walks(void) {
  uint32_t previous = seed;
  for (int n = 0; n < 150000; n++) {
    int w = 1 + (int)(random_u() % 516), h = 1 + (int)(random_u() % 510);
    int sx = (int)(random_u() % 24), sy = (int)(random_u() % 24), q = n & 3;
    int pitch = 4 * (sx + w) + (int)(random_u() % 74);
    const int fx = (n & 4) != 0, fy = (n & 8) != 0, encoded = (n & 16) != 0;
    int width = 1 + (int)(random_u() % 816),
        height = 1 + (int)(random_u() % 815);
    int tw = (q & 1) ? h : w, th = (q & 1) ? w : h;
    int x = (int)(random_u() % (width + tw - 1)) - tw + 1;
    int y = (int)(random_u() % (height + th - 1)) - th + 1;
    if (encoded) pitch = 4 * (sx + w);
    qs_view view = {.width = sx + w,
                    .height = sy + h,
                    .stride = encoded ? 0 : (size_t)pitch};
    qs_job j = {.op = draw(view, x, y, q * 90)};
    j.op.sw = j.op.width = w;
    j.op.sh = j.op.height = h;
    j.op.sx = sx;
    j.op.sy = sy;
    j.op.flags =
        (fx ? QS_FLIP_X : 0) | (fy ? QS_FLIP_Y : 0) | (encoded ? QS_WEBP : 0);
    j.x0 = qs_max(x, 0);
    j.y0 = qs_max(y, 0);
    j.x1 = qs_min(x + tw, width);
    j.y1 = qs_min(y + th, height);
    assert(qs_geometry(&j) == QS_OK && j.w == tw && j.h == th);
    qs_walk(&j);
    const int xs[] = {j.x0, j.x1 - 1, j.x0 + (int)(random_u() % (j.x1 - j.x0))};
    const int ys[] = {j.y0, j.y1 - 1, j.y0 + (int)(random_u() % (j.y1 - j.y0))};
    for (int u = 0; u < 3; u++)
      for (int v = 0; v < 3; v++) {
        int a = xs[u] - x, b = ys[v] - y;
        const int xx[] = {a, b, w - 1 - a, w - 1 - b};
        const int yy[] = {b, h - 1 - a, h - 1 - b, a};
        int px = sx + (fx ? w - 1 - xx[q] : xx[q]);
        int py = sy + (fy ? h - 1 - yy[q] : yy[q]);
        ptrdiff_t pos =
            j.origin + (xs[u] - j.x0) * j.step_x + (ys[v] - j.y0) * j.step_y;
        assert(px >= sx && px < sx + w && py >= sy && py < sy + h);
        assert(pos == 4 * px + pitch * py);
      }
  }
  seed = previous;
  puts("Passed 1350000 source positions");
}

static int grouped_copies(qs_context* serial, qs_context* pool) {
  /* No two adjacent draws share an orientation. The canvas is deliberately
   * shorter than the input list, with some order-dependent overlapping jobs.
   * Check both in-order and shuffled y ranges, also clipping odd boundaries. */
  enum { N = 144 };
  qs_command ops[N];
  qs_view src = buffer(121, 113, 5), dst = buffer(713, 567, 7),
          want = buffer(713, 567, 7);
  populate(src);
  int cases = 0;
  for (int mode = 0; mode < 6; mode++) {
    for (int i = 0; i < N; i++) {
      const int t = i & 3;
      int x = i % 12 * 55 - 2, y = i / 12 * 46 - 3;
      if (mode & 1) y = ((i * 43) % 12) * 46 - 3;
      int w = mode < 2 ? 48 : 24 + (int)(random_u() % 79);
      int h = mode < 2 ? 48 : 27 + (int)(random_u() % 80);
      qs_command op = draw(src, x, y, t * 90);
      op.flags = ((i / 4) & 3) << 1;
      op.sx = 1;
      op.sy = 5;
      op.width = op.sw = w;
      op.height = op.sh = h;
      if (mode == 4 && i == 54) op.opacity = 193;
      if (mode == 5 && i == 81) op.flags |= QS_OVER;
      ops[i] = op;
    }
    qs_plan* plan = NULL;
    assert(qs_compile(serial, dst.width, dst.height, ops, N, &plan) == QS_OK);
    for (int k = 0; k < 2; k++) {
      populate(src);
      populate(want);
      memcpy(dst.data, want.data, want.length);
      for (int i = 0; i < N; i++) reference(want, ops + i, src);
      assert(qs_render(k ? pool : serial, plan, &dst, QS_KEEP, 0) == QS_OK);
      same(dst, want);
      cases++;
    }
    qs_free(plan);
  }
  drop(src);
  drop(dst);
  drop(want);
  return cases;
}

#include "resample_checks.h"

int main(void) {
  walks();
  check_packed_blend();
#ifdef QS_RAW_TEST
  const qs_webp_api* codec = NULL;
#else
  const qs_webp_api api = QS_WEBP_API;
  const qs_webp_api* codec = &api;
#endif
  qs_context* serial = qs_create(1, codec);
  qs_context* pool = qs_create(12, codec);
  assert(serial && pool);
  int commands = raster(serial, pool);
  commands += enlargements(serial, pool);
  commands += turns_and_copies(serial, pool);
  commands += packed_reversals(serial, pool);
  commands += frame_sampling(serial, pool);
  commands += grouped_copies(serial, pool);
  commands += resampling(serial, pool);
#ifndef QS_RAW_TEST
  compressed(serial, pool);
  puts("Passed 16 lossless batches");
#endif
  int layouts = pack_checks();
  qs_destroy(serial);
  qs_destroy(pool);
  printf(
      "Passed %d scalar comparisons, 3 transformed redraws "
      "and %d atlas layouts\n",
      commands, layouts);
  return 0;
}
