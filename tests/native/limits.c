/* Exercise VP8's partition bounds on small, deterministic pictures.
 * Lower the two representable limits locally so the same writers and
 * the real retry loop take each path without allocating giant images. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/webp/decode.h"
#include "src/webp/format_constants.h"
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
    // Compare the register-only transform and both halves of the paired
    // transform to libwebp. Change the second candidate and quantizer.
    const int alt = (best + 1 + i % 9) % NUM_BMODES;
    uint8_t block[4 * BPS] = {0};
    for (int j = 0; j < 4; ++j) memcpy(block + j * BPS, src + j * 4, 4);
    int16_t ra[16], rb[16], got[16];
    VP8FTransform(block, ref + VP8I4ModeOffsets[best], ra);
    VP8FTransform(block, ref + VP8I4ModeOffsets[alt], rb);
    const uint8x16_t pixels = vld1q_u8(src);
    ftransform4_reg(pixels, pred[best], got);
    assert(!memcmp(ra, got, sizeof(ra)));
    VP8Matrix matrix = {0};
    for (int j = 0; j < 16; ++j) {
      matrix.q[j] = 4 + i % (j ? 281 : 154);
      matrix.iq[j] = (1 << QFIX) / matrix.q[j];
    }
    const int lambda = 1 + (i & 255);
    const int64_t sa = score_dct_neon(vld1q_s16(ra), vld1q_s16(ra + 8),
                                      &matrix, lambda, costs[best]);
    const int64_t sb = score_dct_neon(vld1q_s16(rb), vld1q_s16(rb + 8),
                                      &matrix, lambda, costs[alt]);
    const int pick = ftransform4_pick_pair(pixels, pred[best], pred[alt],
                                           &matrix, lambda, costs[best],
                                           costs[alt], got);
    assert(pick == (sb < sa));
    assert(!memcmp(pick ? rb : ra, got, sizeof(got)));
  }
  puts("Verified 1,310,720 intra4 candidates and 131,072 mode decisions.");
}
#endif

// Compare the shortcuts against libwebp's complete mode search, transform,
// quantizer and inverse. Cover every quantizer, both block types, every pair
// of neighboring intra4 modes and a single changed sample at each Y/U/V offset.
static void check_predictions(void) {
  for (int up = 0; up < NUM_BMODES; ++up)
    for (int left = 0; left < NUM_BMODES; ++left) {
      const uint16_t* costs = VP8FixedCostsI4[up][left];
      int best = 0;
      for (int m = 1; m < NUM_BMODES; ++m)
        if (costs[m] < costs[best]) best = m;
      assert(optmode[up][left] == best);
    }
  static VP8Encoder enc;
  enc.preds_w = 8;
  enc.mb_w = 3;
  _Alignas(32) uint8_t src[YUV_SIZE_ENC], out[3][YUV_SIZE_ENC],
      pred[PRED_SIZE_ENC], boundary[128];
  uint8_t modes[2][48];
  VP8ModeScore ref, got;
  VP8MBInfo mb = {0};
  DError derr[2] = {0};
  uint32_t nz[2] = {0};
  VP8EncIterator it = {.x = 1,
                       .y = 1,
                       .nz = nz + 1,
                       .yuv_in = src,
                       .yuv_p = pred,
                       .enc = &enc,
                       .mb = &mb,
                       .y_left = boundary + 16,
                       .u_left = boundary + 48,
                       .v_left = boundary + 64,
                       .y_top = boundary + 80,
                       .uv_top = boundary + 112,
                       .top_derr = derr};
  VP8SegmentInfo* const d = &enc.dqm[0];
  // Check all sixteen-block masks, including a barely visible sample.
  for (unsigned mask = 0; mask <= UINT16_MAX; ++mask) {
    uint8_t a[16 * 17] = {0};
    for (int i = 0; i < 16; ++i)
      if (!(mask & (1u << i))) a[4 * (i / 4) * 17 + 4 * (i % 4)] = 1;
    int varied;
    assert(clear_blocks(a, 17, &varied) == mask && !varied);
  }
  // The all-clear shortcut must leave exactly the DC prediction on both
  // edges, even when top and left are missing or have different colors.
  it.yuv_out = out[0];
  it.preds = modes[0] + 9;
  for (int i = 0; i < 1024; ++i) {
    it.x = i & 1;
    it.y = (i >> 1) & 1;
    for (size_t j = 0; j < sizeof(boundary); ++j)
      boundary[j] = (uint8_t)(i * 13 + j * 51);
    VP8MakeLuma16Preds(&it);
    VP8MakeChroma8Preds(&it);
    clear_mb(&it, &got);
    assert(mb.skip && mb.type && !mb.uv_mode && !got.nz);
    for (int j = 0; j < 16; ++j) {
      assert(out[0][j * BPS + 15] == pred[I16DC16]);
      assert(out[0][15 * BPS + j] == pred[I16DC16]);
      assert(out[0][U_OFF_ENC + 7 * BPS + j] == pred[C8DC8 + j]);
      if (j < 8) {
        assert(out[0][U_OFF_ENC + j * BPS + 7] == pred[C8DC8]);
        assert(out[0][U_OFF_ENC + j * BPS + 15] == pred[C8DC8 + 8]);
      }
    }
  }
  unsigned count = 0;
  for (int q = 0; q < 128; ++q) {
    d->y1.q[0] = kDcTable[q];
    d->y1.q[1] = kAcTable[q];
    d->y2.q[0] = 2 * kDcTable[q];
    d->y2.q[1] = kAcTable2[q];
    d->uv.q[0] = kDcTable[qw_min(q, 117)];
    d->uv.q[1] = kAcTable[q];
    ExpandMatrix(&d->y1, 0);
    ExpandMatrix(&d->y2, 1);
    ExpandMatrix(&d->uv, 2);
    for (int type = 0; type < 2; ++type) {
      for (int k = 0; k < 100 + 384 + 3; ++k) {
        const int c = (q * 2 + type + 73 * k) & 255;
        memset(src, c, sizeof(src));
        memset(boundary, c, sizeof(boundary));
        memset(modes, 0, sizeof(modes));
        if (k < 100) {
          for (int y = 0; y < 4; y++) {
            modes[0][1 + y] = k / 10;
            modes[0][8 + 8 * y] = k % 10;
          }
          memcpy(modes[1], modes[0], sizeof(modes[1]));
        } else if (k < 484) {
          int i = k - 100;
          int offset = (i & 15) + ((i >> 4) & 15) * BPS +
                       (i >= 256 ? U_OFF_ENC : Y_OFF_ENC);
          src[offset] ^= 1 << (q & 7);
        }
        // Nonzero incoming diffusion defeats a perfect UV prediction.
        derr[1][0][0] = k == 484 ? 73 : 0;
        it.left_derr[1][1] = k == 485 ? -64 : 0;
        it.top_derr = k == 486 ? NULL : derr;
        mb.type = type;
        mb.uv_mode = k & 1;
        it.yuv_out = out[0];
        it.yuv_out2 = out[1];
        it.preds = modes[0] + 9;
        VP8MakeLuma16Preds(&it);
        VP8MakeChroma8Preds(&it);
        RefineUsingDistortion(&it, 0, 0, &ref);
        const uint8_t* expected_out = it.yuv_out;
        memset(pred, 123, sizeof(pred));
        memset(out[2], ~c, sizeof(out[2]));
        it.preds = modes[1] + 9;
        it.yuv_out = out[2];
        mb.type = type;
        fast_mb(&it, &got, 0);
        assert(ref.nz == got.nz && mb.skip == (ref.nz == 0));
        assert(!memcmp(modes[0], modes[1], sizeof(modes[0])));
        if (got.nz & (1u << 24))
          assert(!memcmp(ref.y_dc_levels, got.y_dc_levels,
                         sizeof(got.y_dc_levels)));
        for (int i = 0; i < 16; ++i) {
          if (got.nz & (1u << i))
            assert(!memcmp(ref.y_ac_levels[i], got.y_ac_levels[i],
                           sizeof(got.y_ac_levels[i])));
          if (i < 8 && (got.nz & (1u << (16 + i))))
            assert(!memcmp(ref.uv_levels[i], got.uv_levels[i],
                           sizeof(got.uv_levels[i])));
          // Only the two edges leave the block in VP8IteratorSaveBoundary.
          assert(out[2][i * BPS + 15] == expected_out[i * BPS + 15]);
          assert(out[2][15 * BPS + i] == expected_out[15 * BPS + i]);
          if (i < 8) {
            assert(out[2][i * BPS + U_OFF_ENC + 7] ==
                   expected_out[i * BPS + U_OFF_ENC + 7]);
            assert(out[2][i * BPS + V_OFF_ENC + 7] ==
                   expected_out[i * BPS + V_OFF_ENC + 7]);
          }
        }
        assert(!memcmp(out[2] + 7 * BPS + U_OFF_ENC,
                       expected_out + 7 * BPS + U_OFF_ENC, 16));
        ++count;
      }
    }
  }
  printf(
      "Verified %u flat and near-flat macroblocks against full "
      "reconstruction.\n",
      count);
}

static WebPMemoryWriter target(Plan plan, int single, size_t* bytes, int dense,
                               int replay) {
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
  assert(qw_to_yuva(&pic, input, 4 * W, 1, dense));
  // Reserve exactly eight rows for eight workers. No room is left to
  // retain completed tokens, forcing the stripe replay for this image.
  const int budget = replay ? 8 * ((W + 15) / 16) : BLOCK_BUDGET;
  assert(frame(&c, &pic, replay ? 8 : 1, NULL, plan, single, bytes, dense,
               budget));
  WebPPictureFree(&pic);
  return wr;
}
static void compare(WebPMemoryWriter* wanted, int match, int dense) {
  for (int t = 1; t <= 16; t *= 4) {
    size_t n = 0;
    uint8_t* out = NULL;
    assert(qw_vp8_encode_mode(NULL, t, input, W, H, 4 * W, 100, dense, &out,
                              &n) == WLL_OK);
    assert(n == wanted->size && !memcmp(out, wanted->mem, n));
    assert(WebPDecodeRGBAInto(out, n, decoded, sizeof(decoded), 4 * W));
    for (size_t j = 3; j < sizeof(input); j += 4)
      assert(decoded[j] == input[j]);
    if (match) assert(!memcmp(decoded, expected, sizeof(decoded)));
    wll_free(out);
  }
}
// Feed the same symbols to both writers in different row lengths. Cover an
// empty row, short and long tails around 1024 symbols, a stripe boundary and
// an unpaired final row. Neither arithmetic coder may affect its neighbor.
static void check_paired(const Row* row, const void* const* tab) {
  const size_t n = row->used;
  assert(n > 2048);
  uint16_t* p = row->sym;
  Row rows[5] = {{.sym = p, .used = 0},
                 {.sym = p, .used = 1025},
                 {.sym = p, .used = 1023},
                 {.sym = p + 1025, .used = n - 1025},
                 {.sym = p + 1023, .used = n - 1023}};
  VP8BitWriter one = {0}, both[2] = {{0}};
  QBits serial = {.r = 255}, pair[2] = {{.r = 255}, {.r = 255}};
  assert(qout(&one, &serial, row, 0, 1, 1, tab, 0, 1));
  assert(qout(both, pair, rows, 0, 2, 2, tab, 1, 0));
  assert(qout(both, pair, rows, 2, 5, 2, tab, 1, 1));
  for (int k = 0; k < 2; k++) {
    assert(one.pos == both[k].pos && !memcmp(one.buf, both[k].buf, one.pos));
    VP8BitWriterWipeOut(both + k);
  }
  VP8BitWriterWipeOut(&one);
}

// Compare the entire coefficient stream, including large signed levels
// and fixed suffixes, with libwebp's writer one decision at a time.
static void check_levels(void) {
  enum { BLOCKS = 2 * MAX_LEVEL + 1 };
  static uint16_t symbols[BLOCKS * 16 * 3];
  static VP8Encoder enc;
  const void* tab[QEND];
  for (int type = 0; type < NUM_TYPES; ++type) {
    SymPart part = {0};
    VP8BitWriter ref, got = {0};
    assert(VP8BitWriterInit(&ref, 0));
    const int first = type == TYPE_I16_AC;
    uint16_t* end = symbols;
    memcpy(enc.proba.coeffs, VP8CoeffsProba0, sizeof(enc.proba.coeffs));
    for (int n = -MAX_LEVEL; n <= MAX_LEVEL; ++n) {
      int16_t block[16] = {0};
      const int ctx = (n + MAX_LEVEL) % NUM_CTX;
      const int last = !n ? -1 : (abs(n) % 3 == 0 ? first : 15);
      if (n) {
        block[first] = n;
        if (last == 15) {
          block[last] = -n;
          if (n & 1)
            for (int i = first + 1; i < last; ++i) block[i] = n;
        }
      }
      VP8Residual res = {.first = first,
                         .last = last,
                         .coeffs = block,
                         .prob = enc.proba.coeffs[type]};
      PutCoeffs(&ref, ctx, &res);
      end = emit_block(end, part.cnt, type, ctx, block, first, n != 0);
    }
    Row row = {.sym = symbols, .used = (size_t)(end - symbols)};
    QBits state = {.r = 255};
    void* tables = qmerge(&enc, &part, 1, tab, NULL, 1, 0);
    assert(tables && qout(&got, &state, &row, 0, 1, 1, tab, 0, 0));
    finish(&state, &got);
    VP8BitWriterFinish(&got);
    VP8BitWriterFinish(&ref);
    assert(!got.error && !ref.error && got.pos == ref.pos);
    assert(!memcmp(got.buf, ref.buf, got.pos));
    VP8BitWriterWipeOut(&got);
    VP8BitWriterWipeOut(&ref);
    check_paired(&row, tab);
    wll_mem_free(NULL, tables);
  }
  printf("Verified all %d signed levels across %d coefficient types.\n", BLOCKS,
         NUM_TYPES);
}

int main(void) {
  check_levels();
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
  for (int dense = 0; dense <= 1; ++dense) {
    size_t normal_size, none_size, large_size, dc_size, one_size;
    WebPMemoryWriter normal = target(NORMAL, 0, &normal_size, dense, 0),
                     none = target(NO_UPDATES, 0, &none_size, dense, 0),
                     large = target(INTRA16, 0, &large_size, dense, 0),
                     dc = target(DC_ONLY, 0, &dc_size, dense, 0),
                     one = target(NORMAL, 1, &one_size, dense, 0);
    if (!dense) {
#ifdef QW_FAST_I4
      check_intra4();
#endif
      check_predictions();
    }
    size_t replay_size;
    WebPMemoryWriter replay = target(NORMAL, 0, &replay_size, dense, 1);
    assert(replay_size == normal_size && replay.size == normal.size);
    assert(!memcmp(replay.mem, normal.mem, normal.size));
    WebPMemoryWriterClear(&replay);
    assert(one_size < HEADER_MAX);
    assert(normal_size > none_size && none_size > large_size &&
           large_size > dc_size);
    assert(WebPDecodeRGBAInto(normal.mem, normal.size, expected,
                              sizeof(expected), 4 * W));
    compare(&normal, 1, dense);
    header_limit = normal_size;
    compare(&none, 1, dense);
    header_limit = large_size + 1;
    compare(&large, 0, dense);
    header_limit = dc_size + 1;
    compare(&dc, 0, dense);
    header_limit = dc_size;
    size_t len = 123;
    uint8_t* out = input;
    assert(qw_vp8_encode_mode(NULL, 8, input, W, H, 4 * W, 100, dense, &out,
                              &len) == WLL_ERR_LIMIT);
    assert(!len && !out);
    header_limit = HEADER_MAX;
    token_limit = 128;
    compare(&one, 1, dense);
    WebPMemoryWriterClear(&normal);
    WebPMemoryWriterClear(&none);
    WebPMemoryWriterClear(&large);
    WebPMemoryWriterClear(&dc);
    WebPMemoryWriterClear(&one);
    token_limit = TOKEN_MAX;
  }
  puts(
      "Verified stripe replay, header and token retries, transparency and "
      "deterministic output for both lossy modes.");
  return 0;
}
