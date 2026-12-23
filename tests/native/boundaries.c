/* Valid RGBA images only. Check native stride, alignment, allocator reuse,
 * alpha, worker count, byte-level determinism and complete output writes. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wll.h"
#ifdef WITH_REFERENCE
#include "webp/decode.h"
#endif

static uint32_t seed;
static uint32_t sample(void) {
  seed = seed * 1664525u + 1013904223u;
  return seed;
}
static uint32_t color(int kind, int x, int y, int width) {
  uint32_t q = sample();
  const unsigned pos = (unsigned)(y * width + x);
  if (kind >= 2000) {
    /* A repeated tile with high-contrast boundaries, irregular borders
     * and unique pixels. Identical colors can have zero alpha. */
    const unsigned k = ((x / 4) + (y % 29) * 13) & 63;
    if (pos % 79 == 0) return q;
    return (k * 0x006971bdu & 0x00ffffff) |
           (kind == 2000 || k % 5 ? 0xff000000u : 0);
  }
  if (kind >= 1500) {
    /* One extra color in a distant strip can invalidate an otherwise
     * complete dictionary. The last colors include hidden RGB. */
    if (pos % 8191 == 0) return pos * 1237u & 0xffffffu;
    return (q % (unsigned)(kind - 1500)) * 0xed3ff785u;
  }
  if (kind >= 1000) {
    const unsigned n = (unsigned)(kind - 1000);
    const unsigned v = (q >> 10) % n;
    return v * 0x1786d515u;
  }
  switch (kind) {
    case 0:
      return 0x00117ae0;
    case 1:
      return 0xff000000u;
    case 2:
      return ((q >> 24) * 0x10101u) | 0xff000000u;
    case 3:
      return q & 0xffffff;
    case 4:
      return (q >> 28) * 0x07a3f16bu;
    case 5:
      return (((x % 19) / 5) ^ (y & 3)) * 0x651d85acu;
    case 6:
      return x * 149871251u | 0xff000000u;
    case 7:
      return (pos % 4097) ? 0 : 0xffff00ffu;
    case 8:
      return ((pos / 4973) % 2) ? q : 0x80808080u;
    case 9:
      return (y < 64 || x > 231) ? q | 0xff000000u : q;
    case 10:
      return pos < 1536 ? q : 0;
    case 11:
      return (pos % 65535 < 123) ? q : 0xffff00ffu;
    case 12:
      return (q >> 31) * 0xff5a7b49u;
    case 13:
      return (q >> 29) * 0x70403007u;
    case 14:
      return (q >> 30) ? 0xff000000u : 0xffffffffu;
    case 15:
      return (pos % 256) == 255 ? q : 0xff033ffau;
    case 16:
      return (q >> 24) * 0x01000000u;
    case 17:
      return (y < 97 ? 0x00ff00ffu : q) | 0xff000000u;
    default:
      if (kind >= 20) {
        const unsigned r = y % (kind - 19);
        return (r * 0xad784061u) ^ (x * 0x48f8319bu);
      }
      return q;
  }
}
static void check_bytes(const uint8_t* p, size_t n, uint8_t expected) {
  for (size_t i = 0; i < n; ++i) assert(p[i] == expected);
}
static size_t tested, verified, pixels;
static void check_case(wll_encoder* enc, wll_decoder* dec, int w, int h,
                       int kind) {
  const size_t row = (size_t)w * 4;
  const size_t pitch = row + sample() % 19, stride = row + 1 + sample() % 23;
  const size_t lead = 1 + sample() % 15;
  const size_t dst_size = stride * h, src_size = pitch * h;
  uint8_t *ib = malloc(lead + src_size + 19),
          *ob = malloc(lead + dst_size + 19);
  uint8_t* ib_copy = malloc(lead + src_size + 19);
  assert(ib && ob && ib_copy);
  uint8_t *in = ib + lead, *out = ob + lead;
  memset(ib, 0xed, lead + src_size + 19);
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x) {
      uint32_t v = color(kind, x, y, w);
      memcpy(in + pitch * y + 4 * x, &v, 4);
    }
  memcpy(ib_copy, ib, lead + src_size + 19);
  const int levels[] = {WLL_LEVEL_FAST, WLL_LEVEL_COMPACT, WLL_LEVEL_DEFAULT};
  const int workers[] = {1, 2, 3, 16, 0};
  for (int mode = 0; mode < (w * h <= 4096 ? 3 : 2); ++mode) {
    assert(!wll_encoder_set_level(enc, levels[mode]));
    uint8_t* first = NULL;
    size_t original = 0;
    for (int i = 0; i < 5; ++i) {
      size_t limit = i == 2 ? 0 : i == 3 ? 131072 : WLL_DEFAULT_CACHE_LIMIT;
      assert(!wll_encoder_set_cache_limit(enc, limit));
      assert(!wll_decoder_set_cache_limit(dec, limit));
      assert(!wll_encoder_set_threads(enc, workers[i]));
      assert(!wll_decoder_set_threads(dec, workers[4 - i]));
      uint8_t* webp = NULL;
      size_t n = 0;
      assert(!wll_encoder_encode(enc, in, w, h, pitch, &webp, &n));
      assert(!memcmp(ib_copy, ib, lead + src_size + 19));
      assert(n >= 26 && !(n & 1) && memcmp(webp, "RIFF", 4) == 0);
      if (i == 0) {
        first = webp;
        original = n;
      } else
        assert(n == original && !memcmp(webp, first, n));
      int width, height;
      assert(!wll_get_info(webp, n, &width, &height));
      assert(width == w && height == h);
      memset(ob, 0xdb, lead + dst_size + 19);
      assert(!wll_decoder_decode(dec, webp, n, out, w, h, stride));
      check_bytes(ob, lead, 0xdb);
      check_bytes(out + dst_size, 19, 0xdb);
      for (int y = 0; y < h; ++y) {
        assert(!memcmp(out + stride * y, in + pitch * y, row));
        check_bytes(out + stride * y + row, stride - row, 0xdb);
      }
#ifdef WITH_REFERENCE
      if (i == 0) {
        memset(out, 0xdb, dst_size);
        assert(WebPDecodeRGBAInto(webp, n, out, dst_size, (int)stride));
        for (int y = 0; y < h; ++y)
          assert(!memcmp(out + stride * y, in + pitch * y, row));
      }
#endif
      if (i) wll_free(webp);
      ++verified;
    }
    wll_free(first);
  }
  ++tested;
  pixels += (size_t)w * h;
  free(ib_copy);
  free(ob);
  free(ib);
}
static uint8_t* read_bytes(const char* path, size_t* length) {
  FILE* f = fopen(path, "rb");
  assert(f);
  assert(!fseek(f, 0, SEEK_END));
  const long n = ftell(f);
  assert(n > 0);
  rewind(f);
  uint8_t* data = malloc((size_t)n);
  assert(data && fread(data, 1, (size_t)n, f) == (size_t)n);
  assert(!fclose(f));
  *length = (size_t)n;
  return data;
}

/* Reuse the same decoder across changes of size, color cache, prediction
 * mode, output stride and worker count. This includes streams that
 * neither of our own encoder modes would produce. */
static void reference_streams(wll_decoder* dec, const char* manifest) {
  FILE* list = fopen(manifest, "r");
  assert(list);
  int w, h;
  size_t count = 0;
  char image[512], stream[512];
  while (fscanf(list, "%d %d %511s %511s", &w, &h, image, stream) == 4) {
    size_t bytes, size;
    const uint8_t* rgba = read_bytes(image, &bytes);
    const uint8_t* data = read_bytes(stream, &size);
    const size_t row = (size_t)w * 4;
    assert(bytes == row * h);
    const int workers[] = {1, 2, 0};
    for (int i = 0; i < 3; i++) {
      const size_t stride = row + (i == 2 ? 0 : 7 + i);
      const size_t alloc = stride * h + 31;
      uint8_t* buf = malloc(alloc);
      assert(buf);
      memset(buf, 0x71, alloc);
      uint8_t* out = buf + 13;
      assert(!wll_decoder_set_threads(dec, workers[i]));
      assert(!wll_decoder_decode(dec, data, size, out, w, h, stride));
      check_bytes(buf, 13, 0x71);
      for (int y = 0; y < h; y++) {
        assert(!memcmp(out + stride * y, rgba + row * y, row));
        check_bytes(out + stride * y + row, stride - row, 0x71);
      }
      check_bytes(out + stride * h, 18, 0x71);
      free(buf);
    }
    free((void*)data);
    free((void*)rgba);
    ++count;
  }
  assert(feof(list));
  fclose(list);
  /* Match the external and locally generated fixtures in reference_paths.py.
   * Include independently encoded transforms, predictors and prefix groups. */
  assert(count == 64 * 7 + 2 + 3 + 268 + 21);
  printf("Verified %zu reference streams and %zu output layouts.\n", count,
         count * 3);
}

int main(int argc, char** argv) {
  wll_encoder* enc = wll_encoder_new();
  wll_decoder* dec = wll_decoder_new();
  assert(enc && dec);
  assert(wll_encoder_set_threads(enc, 17) == WLL_ERR_INVALID_ARG);
  assert(wll_decoder_set_threads(dec, -1) == WLL_ERR_INVALID_ARG);
  const int widths[] = {1,    2,    3,    4,    5,    7,     8,    9,
                        15,   16,   17,   31,   32,   33,    63,   64,
                        65,   127,  128,  129,  255,  256,   257,  511,
                        512,  513,  769,  1024, 4093, 4094,  4095, 4096,
                        4097, 4098, 8191, 8192, 8193, 16383, 16384};
  const unsigned nwidths = sizeof(widths) / sizeof(*widths);
  for (int variant = 0; variant < 3; variant++) {
    seed = 1234567u + 7919u * variant;
    for (unsigned i = 0; i < nwidths; ++i) {
      int w = widths[i];
      check_case(enc, dec, w,
                 variant == 0   ? 1
                 : variant == 1 ? 7
                                : 17,
                 (i + variant * 7) % 19);
    }
    for (int i = 0; i < 19; ++i) {
      const int areas[] = {32768, 65536, 131072};
      const int ws[] = {63, 64, 65, 127, 129, 257, 513, 1009};
      int w = ws[(i + variant) % 8];
      check_case(enc, dec, w, areas[variant] / w + ((i % 3) - 1), i);
    }
  }
  for (int i = 0; i < 19; ++i) check_case(enc, dec, 513, 779, i);
  for (int i = 0; i < 6; ++i) check_case(enc, dec, 1, 16384, i * 3);
  const int periods[] = {1, 2, 3, 4, 5, 7, 8, 11, 32, 127, 511, 512, 513};
  for (unsigned i = 0; i < sizeof(periods) / sizeof(*periods); ++i) {
    check_case(enc, dec, i & 1 ? 129 : 53, periods[i] * 8 + 81,
               periods[i] + 19);
  }
  const int colors[] = {16,  17,  18,  31,  32,  63,  64,  127,
                        128, 193, 239, 251, 254, 255, 256, 257};
  for (unsigned i = 0; i < sizeof(colors) / sizeof(*colors); i++) {
    check_case(enc, dec, 241 + i * 2, 257 - i, 1000 + colors[i]);
    check_case(enc, dec, 509 + i, 277, 1500 + colors[i]);
  }
  for (int n = 0; n < 2; ++n) {
    check_case(enc, dec, 63, 2059, 2000 + n);
    check_case(enc, dec, 511, 263, 2000 + n);
    check_case(enc, dec, 1131, 481, 2000 + n);
    check_case(enc, dec, 1 + n, 16384, 1256);
    check_case(enc, dec, 16384, 7 + n, 1017);
  }
  if (argc == 2) reference_streams(dec, argv[1]);
  wll_encoder_free(enc);
  wll_decoder_free(dec);
  printf("Verified %zu images, %zu pixels and %zu native round trips.\n",
         tested, pixels, verified);
  return 0;
}
