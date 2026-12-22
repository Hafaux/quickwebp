/* Exercise VP8's partition bounds on small, deterministic pictures.
 * Lower the two representable limits locally so the same writers and
 * the real retry loop take each path without allocating giant images. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "src/webp/format_constants.h"
#include "src/webp/decode.h"
enum {
  HEADER_MAX = VP8_MAX_PARTITION0_SIZE,
  TOKEN_MAX = VP8_MAX_PARTITION_SIZE
};
static size_t header_limit = HEADER_MAX, token_limit = TOKEN_MAX;
#undef VP8_MAX_PARTITION0_SIZE
#undef VP8_MAX_PARTITION_SIZE
#define VP8_MAX_PARTITION0_SIZE header_limit
#define VP8_MAX_PARTITION_SIZE token_limit
#include "lossy/encode.c"

enum { W = 1027, H = 1001 };
static uint8_t input[W * H * 4], decoded[W * H * 4], expected[W * H * 4];

#ifdef QW_FAST_I4
// Compare all ten candidates before quantization, including ties. The
// first 8192 rounds exhaust the binary patterns of the 13 input samples.
static void check_intra4(void) {
  uint32_t seed = 1337;
  _Alignas(32) uint8_t ref[PRED_SIZE_ENC];
  for (int i = 0; i < 131072; ++i) {
    uint8_t boundary[16], src[16], dst[16];
    uint16_t costs[NUM_BMODES];
    uint8x16_t pred[NUM_BMODES];
    for (int j = 0; j < 16; ++j) {
      seed = 1664525u * seed + 1013904223u;
      boundary[j] = i < 8192 ? (i >> j & 1) * 255 : seed >> 24;
      src[j] = i % 8 ? seed >> 16 : 0;
      if (j < NUM_BMODES) costs[j] = i % 4 ? seed & 8191 : 0;
    }
    VP8EncPredLuma4(ref, boundary + 5);
    predict4(boundary + 5, pred);
    int best = 0;
    unsigned least = ~0u;
    for (int m = 0; m < NUM_BMODES; ++m) {
      unsigned score = 11 * costs[m];
      vst1q_u8(dst, pred[m]);
      for (int j = 0; j < 16; ++j) {
        int v = ref[VP8I4ModeOffsets[m] + (j / 4) * BPS + j % 4];
        assert(v == dst[j]);
        int d = v - src[j];
        score += d * d * RD_DISTO_MULT;
      }
      if (score < least) {
        best = m;
        least = score;
      }
    }
    assert(best == choose4(vld1q_u8(src), pred, costs));
  }
  puts("Verified 1,310,720 intra4 candidates and 131,072 mode decisions.");
}
#endif

static WebPMemoryWriter target(Plan plan, int single, size_t* bytes) {
  WebPConfig c;
  WebPPicture pic;
  WebPMemoryWriter wr;
  assert(WebPConfigInit(&c) && WebPPictureInit(&pic));
  c.method = 0;
  c.quality = 100;
  if (plan == DC_ONLY) c.segments = 1;
  pic.width = W;
  pic.height = H;
  pic.writer = qwrite;
  pic.custom_ptr = &wr;
  WebPMemoryWriterInit(&wr);
  assert(qw_to_yuva(&pic, input, 4 * W, 1));
  assert(frame(&c, &pic, 1, NULL, plan, single, bytes));
  WebPPictureFree(&pic);
  return wr;
}
static void compare(WebPMemoryWriter* wanted, int match) {
  for (int t = 1; t <= 16; t *= 4) {
    size_t n = 0;
    uint8_t* out = NULL;
    assert(qw_vp8_encode(NULL, t, input, W, H, 4 * W, 100, &out, &n) == WLL_OK);
    assert(n == wanted->size && !memcmp(out, wanted->mem, n));
    assert(WebPDecodeRGBAInto(out, n, decoded, sizeof(decoded), 4 * W));
    for (size_t j = 3; j < sizeof(input); j += 4)
      assert(decoded[j] == input[j]);
    if (match) assert(!memcmp(decoded, expected, sizeof(decoded)));
    wll_free(out);
  }
}
int main(void) {
  uint32_t seed = 1913;
  for (int y = 0; y < H; y++)
    for (int x = 0; x < W; x++) {
      int i = 4 * (y * W + x);
      seed = 1664525u * seed + 1013904223u;
      uint32_t p =
          ((x / 32 + y / 32) % 6 < 2) ? ((x + y * 5) * 0x10203u) : seed;
      if ((x / 32 + y / 32) % 6 == 0) p = 0x304050;
      memcpy(input + i, &p, 4);
      input[i + 3] = x / 17 * 3 + y;
    }
  size_t normal_size, none_size, large_size, dc_size, one_size;
  WebPMemoryWriter normal = target(NORMAL, 0, &normal_size),
                   none = target(NO_UPDATES, 0, &none_size),
                   large = target(INTRA16, 0, &large_size),
                   dc = target(DC_ONLY, 0, &dc_size),
                   one = target(NORMAL, 1, &one_size);
#ifdef QW_FAST_I4
  check_intra4();
#endif
  assert(one_size < HEADER_MAX);
  assert(normal_size > none_size && none_size > large_size &&
         large_size > dc_size);
  assert(WebPDecodeRGBAInto(normal.mem, normal.size, expected, sizeof(expected),
                            4 * W));
  compare(&normal, 1);
  header_limit = normal_size;
  compare(&none, 1);
  header_limit = large_size + 1;
  compare(&large, 0);
  header_limit = dc_size + 1;
  compare(&dc, 0);
  header_limit = dc_size;
  size_t len = 123;
  uint8_t* out = input;
  assert(qw_vp8_encode(NULL, 8, input, W, H, 4 * W, 100, &out, &len) ==
         WLL_ERR_LIMIT);
  assert(!len && !out);
  header_limit = HEADER_MAX;
  token_limit = 128;
  compare(&one, 1);
  WebPMemoryWriterClear(&normal);
  WebPMemoryWriterClear(&none);
  WebPMemoryWriterClear(&large);
  WebPMemoryWriterClear(&dc);
  WebPMemoryWriterClear(&one);
  puts(
      "Verified header and token partition retries, transparency and "
      "deterministic worker counts.");
  return 0;
}
