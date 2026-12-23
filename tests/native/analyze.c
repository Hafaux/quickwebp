/* SPDX-License-Identifier: Apache-2.0 */

/* Check the VP8 analysis against a plain scalar version of its rules and
 * against answers recorded from libwebp 1.6.0 through its public API:
 *
 *   clang -std=c11 -O2 -D_DARWIN_C_SOURCE -I. -Isrc -Iinclude/quickwebp \
 *     tests/native/analyze.c src/vp8/analyze.c src/core/workspace.c -o check-analyze
 *
 * Add -DQW_REFERENCE and a separately installed libwebp (-lwebp) to compare
 * live. That build takes a number of random images and a first seed. Called
 * with "record", it prints the table below with fresh answers. */
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vp8/analyze.h"
#include "vp8/analyze_chroma.h"
#include "vp8/tables.h"

#define CHECK(ok, ...)                                    \
  do {                                                    \
    if (!(ok)) {                                          \
      fprintf(stderr, "%s:%d: ", __FILE__, __LINE__);     \
      fprintf(stderr, __VA_ARGS__);                       \
      fputc('\n', stderr);                                \
      exit(1);                                            \
    }                                                     \
  } while (0)

typedef struct {
  int width, height, quality;
  uint8_t *y, *u, *v;
} image;

static uint32_t state;
static int draw(int n) {
  state = state * 1664525u + 1013904223u;
  return (int)((uint64_t)(state >> 8) * (uint32_t)n >> 24);
}

static int limit(int v, int low, int high) {
  return v < low ? low : v > high ? high : v;
}

/* Integer patterns, so every platform draws the same picture. */
static void paint(uint8_t *p, int w, int h, int kind) {
  const int base = draw(256), a = draw(9) - 4, b = draw(9) - 4;
  const int size = 1 << (1 + draw(4)), noise = 1 << draw(7);
  int levels[64];
  for (int i = 0; i < 64; ++i) levels[i] = draw(256);
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x) {
      const int cell = levels[(x / size * 5 + y / size * 11) & 63];
      int v = base;
      if (kind == 1) v = draw(256);
      if (kind == 2) v += draw(2 * noise + 1) - noise;
      if (kind == 3) v += (a * x + b * y) / 4;
      if (kind == 4) v = cell;
      if (kind == 5) v = 255 * draw(2);
      if (kind == 6) v += (draw(65) - 32) * (cell >> 5) / 4;
      if (kind == 7) v = 238 + (cell >> 4) + draw(4);
      if (kind == 9) v += (draw(65) - 32) * x * (y + h) / (w * h * 2);
      /* Tiles textured where their neighbours cannot see it, but for one. */
      if (kind == 10)
        v = x % 8 < 6 && y % 8 < 6 && (x / 8 != w / 16 || y / 8 != h / 16)
                ? levels[y % 8 * 8 + x % 8]
                : 128;
      p[(size_t)y * w + x] = (uint8_t)limit(v, 0, 255);
    }
  /* A flat plane with a few marks, which leaves some groups empty. */
  if (kind == 8)
    for (int i = draw(5); i > 0; --i)
      p[(size_t)draw(h) * w + draw(w)] = (uint8_t)draw(256);
}

static image make(int width, int height, int quality, int ky, int ku, int kv,
                  uint32_t seed) {
  const int cw = (width + 1) / 2, ch = (height + 1) / 2;
  /* Separate exact allocations let the address sanitizer see every edge. */
  image im = {width, height, quality, malloc((size_t)width * height),
              malloc((size_t)cw * ch), malloc((size_t)cw * ch)};
  CHECK(im.y && im.u && im.v, "out of memory");
  state = (seed + 1) * 2654435761u;
  paint(im.y, width, height, ky);
  paint(im.u, cw, ch, ku);
  paint(im.v, cw, ch, kv);
  return im;
}

static void drop(image *im) {
  free(im->y);
  free(im->u);
  free(im->v);
}

static int blocks_in(const image *im) {
  return (im->width + 15) / 16 * ((im->height + 15) / 16);
}

/* Scalar rules */

static int sample(const uint8_t *p, int w, int h, int x, int y) {
  if (y < 0) return 127;
  if (x < 0) return 129;
  return p[(size_t)(y < h ? y : h - 1) * w + (x < w ? x : w - 1)];
}

/* Coefficient magnitudes in steps of eight. */
static void transform(int d[4][4], int out[4][4]) {
  int t[4][4];
  for (int i = 0; i < 4; ++i) {
    const int s = d[i][0] + d[i][3], m = d[i][1] + d[i][2];
    const int p = d[i][0] - d[i][3], q = d[i][1] - d[i][2];
    t[i][0] = (s + m) * 8;
    t[i][1] = (p * 5352 + q * 2217 + 1812) >> 9;
    t[i][2] = (s - m) * 8;
    t[i][3] = (p * 2217 - q * 5352 + 937) >> 9;
  }
  for (int i = 0; i < 4; ++i) {
    const int s = t[0][i] + t[3][i], m = t[1][i] + t[2][i];
    const int p = t[0][i] - t[3][i], q = t[1][i] - t[2][i];
    const int c[4] = {(s + m + 7) >> 4,
                      ((p * 5352 + q * 2217 + 12000) >> 16) + (p != 0),
                      (s - m + 7) >> 4, (p * 2217 - q * 5352 + 51000) >> 16};
    for (int j = 0; j < 4; ++j) out[j][i] = abs(c[j]) >> 3;
  }
}

/* The vector transform handles two blocks. Enough residuals are tried to put
 * some of them on both sides of every rounding step. */
static void check_transform(void) {
  state = 11;
  for (int n = 0; n < 2000000; ++n) {
    int d[2][4][4], want[2][4][4];
    int16_t rows[4][8];
    const int reach = 1 << (1 + n % 8), centre = draw(2 * reach) - reach;
    for (int i = 0; i < 32; ++i) {
      const int v = n < 16 ? (n >> (i & 1) & 1 ? 255 : -255)
                           : limit(centre + draw(2 * reach) - reach, -255, 255);
      d[i / 16][i / 4 % 4][i % 4] = v;
      rows[i / 4 % 4][i / 16 * 4 + i % 4] = (int16_t)v;
    }
    int16x8_t r[4];
    uint8_t got[4][2][4];
    for (int i = 0; i < 4; ++i) r[i] = vld1q_s16(rows[i]);
    const uint8x16x2_t m = qw_magnitudes(r);
    vst1q_u8(got[0][0], m.val[0]);
    vst1q_u8(got[2][0], m.val[1]);
    for (int b = 0; b < 2; ++b) {
      transform(d[b], want[b]);
      for (int i = 0; i < 16; ++i)
        CHECK(got[i / 4][b][i % 4] == want[b][i / 4][i % 4],
              "coefficient %d of residual %d", i, n);
    }
  }
}

/* Check all possible populations of the last bin, including ties with
 * the most common exact value and the all-zero residual. */
static void check_spread(void) {
  for (int tail = 0; tail <= 128; ++tail) {
    for (int levels = 1; levels <= 31; ++levels) {
      uint8_t values[128];
      uint8x16_t c[8];
      int count[32] = {0}, most = 0, last = 0;
      for (int i = 0; i < 128; ++i) {
        values[i] = (uint8_t)(i < tail ? 31 + (i * 47) % 225 : i % levels);
        const int bin = limit(values[i], 0, 31);
        if (++count[bin] > most) most = count[bin];
        if (bin > last) last = bin;
      }
      for (int i = 0; i < 8; ++i) c[i] = vld1q_u8(values + 16 * i);
      CHECK(qw_spread(c) == 510 * last / most, "spread for %d bins, %d high",
            levels, tail);
    }
  }
}

/* A single different byte in the tile or its predictor borders must
 * prevent the shortcut, even when both predictor edges agree. */
static void check_matches(void) {
  for (int i = -1; i < 81; ++i) {
    uint8_t samples[81];
    memset(samples, 129, sizeof samples);
    if (i >= 0) samples[i] = 128;
    qw_tile tile;
    for (int j = 0; j < 8; ++j) tile.row[j] = vld1_u8(samples + 8 * j);
    CHECK(qw_matches(&tile, vld1_u8(samples + 64), vld1_u8(samples + 72),
                     samples[80]) == (i < 0),
          "flat chroma check at byte %d", i);
  }
}

static int spread(const image *im, int bx, int by, int gradient) {
  const int w = (im->width + 1) / 2, h = (im->height + 1) / 2;
  int count[32] = {0}, last = 0, most = 0;
  for (int c = 0; c < 2; ++c) {
    const uint8_t *p = c ? im->v : im->u;
    const int x0 = 8 * bx, y0 = 8 * by;
    int sum = 0, n = 0, mean = 128;
    for (int i = 0; i < 8; ++i) {
      if (by) sum += sample(p, w, h, x0 + i, y0 - 1), ++n;
      if (bx) sum += sample(p, w, h, x0 - 1, y0 + i), ++n;
    }
    if (n) mean = (sum + n / 2) / n;
    const int corner = by ? sample(p, w, h, x0 - 1, y0 - 1) : 127;
    for (int k = 0; k < 4; ++k) {
      int d[4][4], out[4][4];
      for (int i = 0; i < 16; ++i) {
        const int x = x0 + 4 * (k & 1) + (i & 3);
        const int y = y0 + 4 * (k >> 1) + i / 4;
        const int guess = gradient ? limit(sample(p, w, h, x, y0 - 1) +
                                               sample(p, w, h, x0 - 1, y) -
                                               corner,
                                           0, 255)
                                   : mean;
        d[i / 4][i & 3] = sample(p, w, h, x, y) - guess;
      }
      transform(d, out);
      for (int i = 0; i < 16; ++i) ++count[limit(out[i / 4][i % 4], 0, 31)];
    }
  }
  for (int i = 0; i < 32; ++i) {
    if (count[i]) last = i;
    if (count[i] > most) most = count[i];
  }
  return 510 * last / most;
}

static int small_luma(const image *im, int bx, int by) {
  uint32_t squares = 0, total = 0;
  for (int k = 0; k < 16; ++k) {
    uint32_t sum = 0;
    for (int i = 0; i < 16; ++i)
      sum += sample(im->y, im->width, im->height, 16 * bx + k % 4 * 4 + i % 4,
                    16 * by + k / 4 * 4 + i / 4);
    squares += sum * sum;
    total += sum;
  }
  return (8 + 9 * im->quality / 100) * squares >= total * total;
}

/* Everything a decoder can see of the choices. */
typedef struct {
  int split, q[4], filter[4], offsets[5];
  qw_choice *blocks;
} view;

static view look(const image *im, int workers) {
  qw_settings s;
  view out = {.blocks = malloc(sizeof(qw_choice) * blocks_in(im))};
  CHECK(out.blocks, "out of memory");
  qw_workspace mem;
  qw_workspace_init(&mem, 1 << 20);
  memset(&s, 0x55, sizeof s);
  memset(out.blocks, 0x55, sizeof(qw_choice) * blocks_in(im));
  CHECK(qw_analyze(&mem, workers, im->y, im->u, im->v, im->width, im->height,
                   im->quality, &s, out.blocks) == QW_OK,
        "analysis failed");
  qw_workspace_clear(&mem);
  CHECK(s.groups >= 1 && s.groups <= 4, "%d groups", s.groups);
  CHECK(!s.simple && !s.sharpness && !s.i4_delta, "unexpected filter settings");
  out.split = s.groups > 1;
  for (int i = 0; i < (out.split ? 4 : 1); ++i) {
    out.q[i] = s.q[i];
    out.filter[i] = s.filter[i];
    CHECK(s.q[i] >= 0 && s.q[i] <= 127 && s.filter[i] >= 0 && s.filter[i] <= 63,
          "settings out of range");
  }
  const int offsets[5] = {s.ydc, s.y2dc, s.y2ac, s.uvdc, s.uvac};
  memcpy(out.offsets, offsets, sizeof offsets);
  for (int i = 0; i < blocks_in(im); ++i)
    CHECK(out.blocks[i].seg < s.groups, "block %d has no group", i);
  return out;
}

static uint32_t digest(const view *v, int blocks) {
  uint32_t h = 2166136261u;
#define MIX(x) h = (h ^ (uint8_t)(x)) * 16777619u
  MIX(v->split);
  for (int i = 0; i < 4; ++i) {
    MIX(v->q[i]);
    MIX(v->filter[i]);
  }
  for (int i = 0; i < 5; ++i) MIX(v->offsets[i]);
  for (int i = 0; i < blocks; ++i) {
    MIX(v->blocks[i].seg);
    MIX(v->blocks[i].small);
    MIX(v->blocks[i].uv);
  }
#undef MIX
  return h;
}

/* Per-block rules and the properties that tie blocks to groups. */
static void check_rules(const image *im, const view *v) {
  const int columns = (im->width + 15) / 16;
  uint64_t sum = 0;
  int most[4] = {0, 0, 0, 0};
  for (int i = 0; i < blocks_in(im); ++i) {
    const int x = i % columns, y = i / columns;
    const int dc = spread(im, x, y, 0), tm = spread(im, x, y, 1);
    const int top = dc > tm ? dc : tm;
    CHECK(v->blocks[i].uv == (tm < dc), "chroma mode of block %d", i);
    CHECK(v->blocks[i].small == small_luma(im, x, y), "luma type of block %d",
          i);
    sum += top;
    if (top > most[v->blocks[i].seg]) most[v->blocks[i].seg] = top;
  }
  const int mean = (int)(sum / blocks_in(im));
  CHECK(!v->offsets[0] && !v->offsets[1] && !v->offsets[2] &&
            v->offsets[3] == -2 &&
            v->offsets[4] == limit((mean - 64) / 7 / 2, -4, 6),
        "quantizer offsets");
  for (int i = 0; i < 4; ++i)
    CHECK(v->filter[i] <= 5 * 60 * limit(qw_qac[v->q[i]] >> 2, 0, 63) / 256,
          "filter level of group %d", i);
}

static const struct {
  int width, height, quality, y, u, v;
  uint32_t seed, answer;
} cases[] = {
    {4, 21, 32, 8, 8, 0, 0, 0x42d71222},
    {5, 7, 83, 5, 0, 4, 1, 0x6c53ec1f},
    {5, 17, 29, 1, 6, 8, 2, 0xba626335},
    {6, 4, 76, 7, 4, 3, 3, 0x6d909ba5},
    {7, 14, 22, 4, 1, 7, 4, 0x25b03233},
    {7, 24, 87, 1, 8, 0, 5, 0xec500fcb},
    {8, 11, 15, 6, 5, 6, 6, 0x82270c3b},
    {8, 21, 62, 3, 2, 1, 7, 0x05bed582},
    {107, 83, 8, 0, 8, 5, 8, 0xfb8bb4cb},
    {115, 212, 100, 7, 6, 0, 9, 0xebcd1c29},
    {122, 41, 42, 2, 8, 0, 10, 0x03caf915},
    {130, 169, 47, 8, 1, 0, 11, 0x2abb6432},
    {137, 298, 94, 4, 7, 4, 12, 0x0846fdab},
    {144, 127, 40, 1, 4, 8, 13, 0xdcc41bf8},
    {152, 255, 87, 7, 2, 3, 14, 0x3e6fc69e},
    {159, 84, 97, 3, 8, 0, 15, 0x112fbeeb},
    {167, 213, 80, 0, 6, 2, 16, 0xca8cc122},
    {174, 41, 26, 6, 3, 6, 17, 0xf36253d7},
    {182, 170, 72, 3, 0, 1, 18, 0xf5c24750},
    {189, 299, 100, 7, 7, 5, 19, 0xa1af648c},
    {197, 127, 51, 5, 8, 0, 20, 0xc17c82e1},
    {204, 256, 11, 2, 2, 4, 21, 0xb0274906},
    {212, 85, 58, 7, 8, 8, 22, 0xcd550c83},
    {219, 213, 4, 4, 5, 3, 23, 0x2302a0f8},
    {227, 42, 51, 1, 3, 7, 24, 0xa9e04e07},
    {234, 171, 6, 6, 8, 0, 25, 0xa9fb203a},
    {242, 299, 44, 3, 6, 6, 26, 0x59948e8f},
    {249, 128, 90, 0, 4, 1, 27, 0xcab66ad5},
    {257, 257, 36, 5, 1, 5, 28, 0xd4151b06},
    {264, 85, 100, 7, 8, 1, 29, 0x476550b1},
    {272, 214, 61, 8, 8, 0, 30, 0x102491c4},
    {279, 43, 76, 4, 2, 0, 31, 0x8cba0024},
    {287, 171, 22, 1, 0, 4, 32, 0x775f9823},
    {294, 300, 69, 7, 6, 8, 33, 0x418f8554},
    {2, 129, 15, 4, 4, 3, 34, 0xa6f7d766},
    {9, 257, 16, 0, 8, 0, 35, 0xdf4d3552},
    {16, 86, 7, 6, 7, 2, 36, 0xde8341b5},
    {24, 215, 54, 3, 5, 6, 37, 0x97419cb9},
    {31, 43, 0, 8, 2, 1, 38, 0x953aa464},
    {39, 172, 100, 7, 0, 5, 39, 0x0428d691},
    {205, 252, 33, 4, 6, 6, 47, 0x742cd10c},
    {394, 471, 2, 6, 9, 9, 100129, 0x41a8226c},
    {897, 503, 56, 2, 9, 6, 200410, 0x2c76fed7},
    {868, 560, 72, 3, 9, 9, 261, 0x55b2295f},
    {432, 406, 100, 7, 8, 0, 302, 0x7b0bb58b},
    {400, 420, 30, 7, 10, 10, 300, 0xa17d2566},
    {416, 413, 60, 6, 10, 10, 301, 0xfbe7222d},
    {511, 640, 91, 4, 10, 10, 302, 0xf96d2d2c},
    {160, 160, 75, 6, 10, 10, 303, 0x1adbb88e},
};

#ifdef QW_REFERENCE
#include <webp/encode.h>

typedef struct {
  const uint8_t *p, *end;
  uint32_t range, value;
  int bits;
} reader;

static int flag(reader *r, int probability) {
  const uint32_t split = 1 + (((r->range - 1) * probability) >> 8);
  const int bit = r->value >= split << 8;
  r->range = bit ? r->range - split : split;
  if (bit) r->value -= split << 8;
  while (r->range < 128) {
    r->range <<= 1;
    r->value <<= 1;
    if (++r->bits == 8) {
      r->bits = 0;
      if (r->p < r->end) r->value |= *r->p++;
    }
  }
  return bit;
}

static int literal(reader *r, int bits) {
  int v = 0;
  while (bits--) v = 2 * v + flag(r, 128);
  return v;
}

static int optional(reader *r, int bits) {
  if (!literal(r, 1)) return 0;
  const int v = literal(r, bits);
  return literal(r, 1) ? -v : v;
}

/* RFC 6386 section 19.2 up to the quantizer offsets. */
static void read_header(const uint8_t *data, size_t size, view *out) {
  size_t at = 12;
  while (at + 8 < size && memcmp(data + at, "VP8 ", 4))
    at += 8 + (((size_t)data[at + 4] | data[at + 5] << 8 | data[at + 6] << 16) +
               1) / 2 * 2;
  CHECK(at + 20 < size, "no VP8 frame");
  data += at + 18;
  reader r = {data + 2, data + size - at - 18, 255,
              (uint32_t)data[0] << 8 | data[1], 0};
  int level;
  literal(&r, 2);
  out->split = literal(&r, 1);
  if (out->split) {
    const int map = literal(&r, 1);
    CHECK(literal(&r, 1) && literal(&r, 1), "expected absolute group settings");
    for (int i = 0; i < 4; ++i) out->q[i] = optional(&r, 7);
    for (int i = 0; i < 4; ++i) out->filter[i] = optional(&r, 6);
    for (int i = 0; map && i < 3; ++i)
      if (literal(&r, 1)) literal(&r, 8);
  }
  CHECK(!literal(&r, 1), "simple filter");
  level = literal(&r, 6);
  CHECK(!literal(&r, 3) && !literal(&r, 1), "sharpness or filter offsets");
  literal(&r, 2);
  const int q = literal(&r, 7);
  if (!out->split) {
    out->q[0] = q;
    out->filter[0] = level;
  }
  for (int i = 0; i < 5; ++i) out->offsets[i] = optional(&r, 4);
}

static view ask(const image *im) {
  static const int maps[3] = {2, 1, 5}; /* segment, luma type, chroma mode */
  const int n = blocks_in(im);
  view out = {.blocks = malloc(sizeof(qw_choice) * n)};
  uint8_t *map = malloc(n);
  CHECK(out.blocks && map, "out of memory");
  for (int k = 0; k < 3; ++k) {
    WebPConfig config;
    WebPPicture picture;
    WebPMemoryWriter writer;
    CHECK(WebPConfigInit(&config) && WebPPictureInit(&picture), "version");
    config.quality = (float)im->quality;
    config.method = 0;
    WebPMemoryWriterInit(&writer);
    picture.width = im->width;
    picture.height = im->height;
    picture.y = im->y;
    picture.u = im->u;
    picture.v = im->v;
    picture.y_stride = im->width;
    picture.uv_stride = (im->width + 1) / 2;
    picture.writer = WebPMemoryWrite;
    picture.custom_ptr = &writer;
    picture.extra_info_type = maps[k];
    picture.extra_info = map;
    CHECK(WebPEncode(&config, &picture), "reference error %d",
          picture.error_code);
    if (!k) read_header(writer.mem, writer.size, &out);
    for (int i = 0; i < n; ++i) {
      if (k == 0) out.blocks[i].seg = map[i];
      if (k == 1) out.blocks[i].small = !map[i];
      if (k == 2) out.blocks[i].uv = map[i];
    }
    WebPMemoryWriterClear(&writer);
    WebPPictureFree(&picture);
  }
  free(map);
  return out;
}

static int same(const image *im) {
  view a = look(im, 1 + draw(8)), b = ask(im);
  const int equal =
      !memcmp(&a, &b, offsetof(view, blocks)) &&
      !memcmp(a.blocks, b.blocks, sizeof(qw_choice) * blocks_in(im));
  free(a.blocks);
  free(b.blocks);
  return equal;
}

static void live(int argc, char **argv) {
  if (argc > 1 && !strcmp(argv[1], "record")) {
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
      image im = make(cases[i].width, cases[i].height, cases[i].quality,
                      cases[i].y, cases[i].u, cases[i].v, cases[i].seed);
      view answer = ask(&im);
      printf("    {%d, %d, %d, %d, %d, %d, %u, 0x%08x},\n", im.width, im.height,
             im.quality, cases[i].y, cases[i].u, cases[i].v, cases[i].seed,
             digest(&answer, blocks_in(&im)));
      free(answer.blocks);
      drop(&im);
    }
    exit(0);
  }
  const int count = argc > 1 ? atoi(argv[1]) : 2000;
  uint32_t seed = argc > 2 ? (uint32_t)strtoul(argv[2], 0, 10) : 1;
  for (int i = 0; i < count; ++i, ++seed) {
    state = (seed + 9) * 2654435769u;
    static const int reaches[4] = {40, 300, 300, 900};
    const int reach = reaches[draw(4)];
    const int w = 1 + draw(reach), h = 1 + draw(reach);
    const int y = draw(11), u = draw(11), v = draw(11);
    const int q = draw(10) ? draw(101) : 100;
    image im = make(w, h, q, y, u, v, seed);
    CHECK(same(&im), "{%d, %d, %d, %d, %d, %d, %u, 0} differs", w, h, q, y, u,
          v, seed);
    drop(&im);
  }
  printf("analyze: %d random images equal the reference\n", count);
}
#endif

int main(int argc, char **argv) {
#ifdef QW_REFERENCE
  live(argc, argv);
#endif
  (void)argc;
  (void)argv;
  const int n = (int)(sizeof cases / sizeof cases[0]);
  check_transform();
  check_spread();
  check_matches();
  for (int i = 0; i < n; ++i) {
    image im = make(cases[i].width, cases[i].height, cases[i].quality,
                    cases[i].y, cases[i].u, cases[i].v, cases[i].seed);
    view one = look(&im, 1);
    check_rules(&im, &one);
    const uint32_t got = digest(&one, blocks_in(&im));
    CHECK(got == cases[i].answer, "case %d gives 0x%08x, not 0x%08x", i, got,
          cases[i].answer);
    free(one.blocks);
    drop(&im);
  }
  /* Large enough for every worker, with a cut-off last column and row. */
  image big = make(1909, 1093, 75, 6, 6, 6, 5);
  view one = look(&big, 1);
  check_rules(&big, &one);
  for (int workers = 2; workers <= 24; workers += workers < 8 ? 1 : 8) {
    view many = look(&big, workers);
    CHECK(!memcmp(&one, &many, offsetof(view, blocks)) &&
              !memcmp(one.blocks, many.blocks,
                      sizeof(qw_choice) * blocks_in(&big)),
          "%d workers change the result", workers);
    free(many.blocks);
  }
  qw_settings s;
#define REFUSE(...) \
  CHECK(qw_analyze(NULL, 1, __VA_ARGS__) == QW_ERR_INVALID_ARG, "accepted")
  REFUSE(NULL, big.u, big.v, 16, 16, 75, &s, one.blocks);
  REFUSE(big.y, big.u, big.v, 0, 16, 75, &s, one.blocks);
  REFUSE(big.y, big.u, big.v, 16, QW_LOSSY_MAX_DIMENSION + 1, 75, &s,
         one.blocks);
  REFUSE(big.y, big.u, big.v, 16, 16, -1, &s, one.blocks);
  REFUSE(big.y, big.u, big.v, 16, 16, 101, &s, one.blocks);
  REFUSE(big.y, big.u, big.v, 16, 16, 75, NULL, one.blocks);
#undef REFUSE
  free(one.blocks);
  drop(&big);
  printf("analyze: %d recorded answers, block rules and worker counts agree\n",
         n);
  return 0;
}
