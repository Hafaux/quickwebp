/* SPDX-License-Identifier: Apache-2.0 */
/* Small files built bit by bit, each breaking one rule of RFC 6386 or RFC 9649,
 * and the answers of the context decoder and the libwebp interface. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <webp/decode.h>
#include <webp/encode.h>
#include <webp/quickwebp.h>

#include "../libwebp/images.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

enum { NEITHER = 0, CONTEXT = 1, INTERFACE = 2, BOTH = 3 };

static int failures;

/* `expected` lists who decodes the file. */
static void check(const char *name, const uint8_t *data, size_t size, int expected) {
  /* A tight allocation, for the sanitizers. */
  uint8_t *copy = malloc(size), *rgba = NULL;
  int w = 0, h = 0, answer = 0;
  assert(copy);
  memcpy(copy, data, size);
  qw_decoder *d = qw_decoder_new();
  if (!qw_decoder_decode_alloc(d, copy, size, &rgba, &w, &h)) answer |= CONTEXT;
  qw_free(rgba);
  qw_decoder_free(d);
  rgba = WebPDecodeRGBA(copy, size, &w, &h);
  if (rgba) answer |= INTERFACE;
  WebPFree(rgba);
  LLVMFuzzerTestOneInput(copy, size);
  free(copy);
  if (answer != expected) {
    ++failures;
    printf("%s: decoded by %d, expected %d\n", name, answer, expected);
  }
}

/* ---- Containers ---- */

typedef struct {
  uint8_t bytes[4096];
  size_t size;
} File;

static void store(uint8_t *p, uint32_t v, int bytes) {
  for (int i = 0; i < bytes; ++i) p[i] = (uint8_t)(v >> 8 * i);
}

static void begin(File *f) {
  memcpy(f->bytes, "RIFF\0\0\0\0WEBP", 12);
  f->size = 12;
}

/* Returns the offset of the chunk. */
static size_t chunk(File *f, const char *tag, const void *data, size_t n) {
  const size_t at = f->size;
  assert(at + n + 9 <= sizeof(f->bytes));
  memcpy(f->bytes + at, tag, 4);
  store(f->bytes + at + 4, (uint32_t)n, 4);
  memcpy(f->bytes + at + 8, data, n);
  f->size += 8 + n;
  if (n & 1) f->bytes[f->size++] = 0;
  store(f->bytes + 4, (uint32_t)f->size - 8, 4);
  return at;
}

static void extended(File *f, int flags, int w, int h) {
  uint8_t p[10] = {(uint8_t)flags};
  store(p + 4, (uint32_t)w - 1, 3);
  store(p + 7, (uint32_t)h - 1, 3);
  chunk(f, "VP8X", p, sizeof(p));
}

static void patched(const char *name, const File *f, size_t at, uint32_t value, int bytes,
                    int expected) {
  File g = *f;
  store(g.bytes + at, value, bytes);
  check(name, g.bytes, g.size, expected);
}

typedef struct {
  uint8_t *file;
  const uint8_t *data, *alpha;
  size_t size, alpha_size;
} Image;

static Image image(int kind, int lossless, int w, int h) {
  Image m = {0};
  size_t total = 0;
  uint8_t *rgba = make_image(kind, w, h);
  qw_encoder *e = qw_encoder_new();
  const qw_encode_options o = {lossless, 75, 1};
  assert(rgba && e && !qw_encoder_encode(e, rgba, w, h, 4 * (size_t)w, &o, &m.file, &total));
  for (size_t i = 12; i < total;) {
    const uint8_t *p = m.file + i;
    const size_t n = p[4] | p[5] << 8 | p[6] << 16;
    if (!memcmp(p, "ALPH", 4)) m.alpha = p + 8, m.alpha_size = n;
    if (!memcmp(p, "VP8 ", 4) || !memcmp(p, "VP8L", 4)) m.data = p + 8, m.size = n;
    i += 8 + n + (n & 1);
  }
  assert(m.data);
  qw_encoder_free(e);
  free(rgba);
  return m;
}

static void containers(void) {
  enum { W = 16, H = 16 };
  const Image exact = image(SHAPES, 1, W, H), lossy = image(SHAPES, 0, W, H);
  const Image soft = image(SOFT_ALPHA, 0, W, H);
  File f, g;
  assert(soft.alpha);

  begin(&f);
  size_t at = chunk(&f, "VP8L", exact.data, exact.size);
  check("lossless", f.bytes, f.size, BOTH);
  check("bare VP8L stream", exact.data, exact.size, BOTH);
  check("VP8L chunk alone", f.bytes + 12, f.size - 12, BOTH);
  patched("form type", &f, 8, 0, 4, NEITHER);
  patched("RIFF size past the end", &f, 4, (uint32_t)f.size - 6, 4, NEITHER);
  patched("RIFF size of zero", &f, 4, 0, 4, NEITHER);
  patched("chunk past the RIFF size", &f, at + 4, (uint32_t)exact.size + 8, 4, NEITHER);
  patched("chunk of the largest size", &f, at + 4, UINT32_MAX, 4, NEITHER);
  patched("VP8L signature", &f, at + 8, 0x2e, 1, NEITHER);
  patched("VP8L version", &f, at + 12, f.bytes[at + 12] | 0x20, 1, NEITHER);
  for (size_t n = 0; n < 25; ++n) check("short file", f.bytes, n, NEITHER);

  begin(&f);
  at = chunk(&f, "VP8 ", lossy.data, lossy.size) + 8;
  check("lossy", f.bytes, f.size, BOTH);
  check("bare VP8 stream", lossy.data, lossy.size, BOTH);
  patched("interframe", &f, at, f.bytes[at] | 1, 1, NEITHER);
  patched("hidden frame", &f, at, f.bytes[at] & ~16, 1, NEITHER);
  patched("unknown profile", &f, at, f.bytes[at] | 8, 1, NEITHER);
  patched("start code", &f, at + 3, 0, 1, NEITHER);
  patched("no width", &f, at + 6, 0, 2, NEITHER);
  patched("no height", &f, at + 8, 0, 2, NEITHER);
  patched("first partition past the end", &f, at,
          (f.bytes[at] & 31u) | (uint32_t)lossy.size << 5, 3, NEITHER);

  begin(&f);
  extended(&f, 0, W, H);
  chunk(&f, "VP8L", exact.data, exact.size);
  check("extended", f.bytes, f.size, BOTH);
  patched("animation", &f, 20, 2, 1, NEITHER);
  patched("short VP8X", &f, 16, 8, 4, NEITHER);
  patched("canvas width", &f, 24, W, 3, NEITHER);
  patched("canvas height", &f, 27, H, 3, NEITHER);
  patched("canvas area", &f, 24, UINT32_MAX, 4, NEITHER);
  patched("chunk past the RIFF size after VP8X", &f, 34, (uint32_t)exact.size + 8, 4, NEITHER);
  check("extended without RIFF", f.bytes + 12, f.size - 12, CONTEXT);
  begin(&g);
  extended(&g, 0, W, H);
  check("no image", g.bytes, g.size, NEITHER);
  chunk(&g, "EXIF", "odd", 3);
  chunk(&g, "VP8L", exact.data, exact.size);
  check("unknown chunk of odd size", g.bytes, g.size, BOTH);
  patched("unknown chunk of the largest size", &g, 34, UINT32_MAX, 4, NEITHER);

  begin(&f);
  extended(&f, 16, W, H);
  at = chunk(&f, "ALPH", soft.alpha, soft.alpha_size) + 8;
  chunk(&f, "VP8 ", soft.data, soft.size);
  check("lossy with alpha", f.bytes, f.size, BOTH);
  patched("alpha compression", &f, at, f.bytes[at] | 2, 1, NEITHER);
  begin(&f);
  extended(&f, 16, W, H);
  chunk(&f, "ALPH", soft.alpha, soft.alpha_size);
  chunk(&f, "VP8L", exact.data, exact.size);
  check("ALPH before VP8L", f.bytes, f.size, INTERFACE);

  qw_free(exact.file);
  qw_free(lossy.file);
  qw_free(soft.file);
}

/* The size fields agree, but the image data ends too early. */
static void shortened(void) {
  static const int sizes[][2] = {{5, 3}, {33, 31}, {64, 64}};
  for (int kind = 0; kind < IMAGE_KINDS; ++kind)
    for (int i = 0; i < 3; ++i) {
      const Image m = image(kind, 1, sizes[i][0], sizes[i][1]);
      for (size_t cut = 1; cut < m.size && cut <= 40; ++cut) {
        const uint8_t *data = m.data;
        uint8_t *copy = malloc(m.size - cut), *rgba = NULL;
        int w, h;
        memcpy(copy, data, m.size - cut);
        qw_decoder *d = qw_decoder_new();
        /* The last byte may hold nothing but padding. */
        const qw_status status = qw_decoder_decode_alloc(d, copy, m.size - cut, &rgba, &w, &h);
        uint8_t *other = WebPDecodeRGBA(copy, m.size - cut, &w, &h);
        if (cut > 1 && (!status || other)) {
          ++failures;
          printf("kind %d size %d without %zu bytes: decoded by %d\n", kind, i, cut,
                 !status * CONTEXT + !!other * INTERFACE);
        }
        qw_free(rgba);
        WebPFree(other);
        qw_decoder_free(d);
        free(copy);
      }
      qw_free(m.file);
    }
}

/* Fewer rows than the stream codes, so that copies cross the end of the image. The
 * fuzz target compares both lossless decoders, whether they accept it or not. */
static void fewer_rows(void) {
  enum { W = 256, H = 192 };
  for (int kind = 0; kind < IMAGE_KINDS; ++kind) {
    const Image m = image(kind, 1, W, H);
    uint8_t *copy = malloc(m.size);
    memcpy(copy, m.data, m.size);
    const uint32_t bits = copy[1] | copy[2] << 8 | copy[3] << 16 | (uint32_t)copy[4] << 24;
    for (uint32_t h = 1; h < H; ++h) {
      store(copy + 1, (bits & ~(16383u << 14)) | (h - 1) << 14, 4);
      LLVMFuzzerTestOneInput(copy, m.size);
    }
    free(copy);
    qw_free(m.file);
  }
}

/* ---- VP8L streams ---- */

typedef struct {
  uint8_t bytes[1024];
  size_t bits;
} Writer;

static void put(Writer *w, unsigned value, int count) {
  assert(w->bits + (size_t)count <= 8 * sizeof(w->bytes));
  for (int i = 0; i < count; ++i, ++w->bits)
    if (value >> i & 1) w->bytes[w->bits / 8] |= (uint8_t)(1 << w->bits % 8);
}

/* A 16x16 image. */
static void header(Writer *w) {
  put(w, 0x2f, 8);
  put(w, 15, 14);
  put(w, 15, 14);
  put(w, 0, 4);
}

static void one_symbol(Writer *w, unsigned symbol) {
  put(w, 5, 3); /* simple, one symbol of eight bits */
  put(w, symbol, 8);
}

/* Codes with one symbol each, so that every pixel is `argb` and takes no bits. */
static void color(Writer *w, uint32_t argb) {
  one_symbol(w, argb >> 8 & 255);
  one_symbol(w, argb >> 16 & 255);
  one_symbol(w, argb & 255);
  one_symbol(w, argb >> 24);
  one_symbol(w, 0);
}

static void transform(Writer *w, int type) {
  put(w, 1, 1);
  put(w, (unsigned)type, 2);
  if (type == 2) return;
  if (type == 3) put(w, 3, 8); /* four colors */
  else put(w, 0, 3);
  put(w, 0, 1); /* no color cache */
  color(w, 0);
}

static void finish(const char *name, const Writer *w, int expected) {
  File f;
  begin(&f);
  /* Spare zero bits, so only the tested rule can fail. */
  chunk(&f, "VP8L", w->bytes, w->bits / 8 + 65);
  check(name, f.bytes, f.size, expected);
}

/* Lists every sequence of four transforms, and then a fifth one. */
static void transforms(void) {
  for (int order = 0; order < 256; ++order) {
    const int t[4] = {order & 3, order >> 2 & 3, order >> 4 & 3, order >> 6};
    const int seen = 1 << t[0] | 1 << t[1] | 1 << t[2] | 1 << t[3];
    for (int extra = -1; extra < 4; ++extra) {
      Writer w = {{0}, 0};
      header(&w);
      for (int i = 0; i < 4; ++i) transform(&w, t[i]);
      if (extra >= 0) transform(&w, extra);
      put(&w, 0, 3); /* no more transforms, no cache, one group */
      color(&w, 0);
      finish("transforms", &w, seen == 15 && extra < 0 ? BOTH : NEITHER);
    }
  }
}

/* A color transform that carries out of the low bytes of a pixel. */
static void color_carry(void) {
  Writer w = {{0}, 0};
  header(&w);
  put(&w, 1, 1);
  put(&w, 1, 2);
  put(&w, 0, 4); /* 4x4 tiles, no color cache */
  color(&w, 0x00008000); /* green to blue: -128 */
  put(&w, 0, 3);
  color(&w, 0x7fffffff);
  finish("color carry", &w, BOTH);
  int width, height;
  uint8_t *rgba = WebPDecodeRGBA(w.bytes, w.bits / 8 + 65, &width, &height);
  static const uint8_t expected[4] = {255, 255, 3, 127};
  assert(rgba && !memcmp(rgba, expected, 4));
  WebPFree(rgba);
}

/* RFC 9649 leaves modes 14 and up open. All decoders follow libwebp. */
static void modes(void) {
  for (int mode = 0; mode < 32; ++mode) {
    Writer w = {{0}, 0};
    header(&w);
    put(&w, 1, 1);
    put(&w, 0, 2);
    put(&w, 0, 4); /* 4x4 tiles, no color cache */
    color(&w, (uint32_t)mode << 8);
    put(&w, 0, 3);
    color(&w, 0x01020304);
    finish("prediction mode", &w, BOTH);
  }
}

static void caches(void) {
  for (int bits = 0; bits < 16; ++bits) {
    Writer w = {{0}, 0};
    header(&w);
    put(&w, 0, 1);
    put(&w, 1, 1);
    put(&w, (unsigned)bits, 4);
    put(&w, 0, 1);
    color(&w, 0xff102030);
    finish("color cache", &w, bits >= 1 && bits <= 11 ? BOTH : NEITHER);
  }
}

/* Starts a normal code. `lengths` are those of the code length code, in the order
 * 17, 18, 0, 1, 2, 3, ... of the format. */
static void normal(Writer *w, const char *lengths) {
  const int n = (int)strlen(lengths);
  put(w, 0, 1);
  put(w, (unsigned)n - 4, 4);
  for (int i = 0; i < n; ++i) put(w, (unsigned)lengths[i] - '0', 3);
}

static void codes(void) {
  /* The green code is the one tested. In "0101", the symbols 18 and 1 take one
   * bit: 0 is length 1 and 1 is a run of 11 to 138 zeros. */
  static const struct {
    const char *name, *lengths, *bits;
    int limit, expected;
  } cases[] = {
      {"two symbols", "0101", "0" "0" "11111111" "10110111" "10000000", 0, BOTH},
      {"one symbol", "0101", "0" "11111111" "11110111" "10000000", 0, BOTH},
      {"no symbols", "0101", "11111111" "10001111" "10000000", 0, NEITHER},
      {"three codes of length 1", "0101", "0" "0" "0" "11111111" "11010111" "10000000", 0, NEITHER},
      {"zeros past the alphabet", "0101", "0" "0" "11111111" "11111111" "11111111", 0, NEITHER},
      {"few lengths", "0101", "0" "0", 2, BOTH},
      {"more lengths than symbols", "0101", "0" "0" "11111111" "10110111" "10000000", 300, NEITHER},
      {"incomplete code length code", "0202", "00" "00", 2, NEITHER},
      {"oversubscribed code length code", "1111", "0" "0", 2, NEITHER},
      {"empty code length code", "0000", "0" "0", 2, NEITHER},
      {"one symbol of length two", "00101", "1" "0", 2, BOTH},
      {"code length code with one length of three", "0003", "", 2, BOTH},
      {"incomplete code", "00101", "0" "1" "1", 3, NEITHER},
  };
  for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
    Writer w = {{0}, 0};
    header(&w);
    put(&w, 0, 3);
    normal(&w, cases[i].lengths);
    if (cases[i].limit) {
      put(&w, 1, 1);
      put(&w, 4, 3); /* ten bits */
      put(&w, (unsigned)cases[i].limit - 2, 10);
    } else {
      put(&w, 0, 1);
    }
    for (const char *p = cases[i].bits; *p; ++p) put(&w, *p == '1', 1);
    for (int k = 0; k < 4; ++k) one_symbol(&w, 0);
    finish(cases[i].name, &w, cases[i].expected);
  }
  Writer w = {{0}, 0};
  header(&w);
  put(&w, 0, 3);
  for (int k = 0; k < 4; ++k) one_symbol(&w, 0);
  one_symbol(&w, 40);
  finish("distance symbol past the alphabet", &w, NEITHER);
}

/* A copy before the first pixel, for images and for an alpha plane. */
static void copies(void) {
  const Image lossy = image(SHAPES, 0, 16, 16);
  for (int k = 0; k < 4; ++k) {
    /* Distance code 1 is the pixel above, and code 2 the one to the left. */
    const int alpha = k & 1, left = k >> 1;
    Writer w = {{0}, 0};
    if (alpha) put(&w, 1, 8);
    else header(&w);
    put(&w, 0, 3);
    /* Lengths 0 and 1 for the first 257 symbols: 138, 118 zeros and a one. */
    normal(&w, "0101");
    put(&w, 0, 1);
    put(&w, 1, 1);
    put(&w, 127, 7);
    put(&w, 1, 1);
    put(&w, 107, 7);
    put(&w, 0, 1);
    put(&w, 1, 1);
    put(&w, 12, 7); /* and 23 more zeros */
    for (int i = 0; i < 3; ++i) one_symbol(&w, 0);
    one_symbol(&w, (unsigned)left);
    if (!alpha) {
      finish("copy at the start", &w, NEITHER);
      continue;
    }
    File f;
    begin(&f);
    extended(&f, 16, 16, 16);
    chunk(&f, "ALPH", w.bytes, w.bits / 8 + 65);
    chunk(&f, "VP8 ", lossy.data, lossy.size);
    check("copy at the start of alpha", f.bytes, f.size, NEITHER);
  }
  qw_free(lossy.file);
}

int main(void) {
  containers();
  shortened();
  fewer_rows();
  transforms();
  color_carry();
  modes();
  caches();
  codes();
  copies();
  if (failures) printf("%d failures\n", failures);
  return failures != 0;
}
