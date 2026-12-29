/* SPDX-License-Identifier: Apache-2.0 */
/* Independent checks for the exact VP8 encoder arithmetic. */
#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "vp8/write_compact.h"
#include "vp8/write_bool.h"

static uint32_t state = 0x9b761a42u;
static uint32_t random32(void) {
  state ^= state << 13;
  state ^= state >> 17;
  state ^= state << 5;
  return state;
}

static void transfer_checks(void) {
  Interval fast, slow;
  start_partition(&fast, 32);
  start_partition(&slow, 32);
  for (int test = 0; test < 20000; ++test) {
    Branches b = {0};
    const unsigned n = random32() % 9;
    for (unsigned j = 0; j < n; ++j) {
      unsigned p = random32() & 255, bit = random32() & 1;
      add_branch(&b, p, bit);
    }
    Transfers table;
    fill_transfers(&table, &b);
    emit_symbol(&fast, &table, &b);
    slow_symbol(&slow, &b);
    for (unsigned w = 128; w < 256; ++w) {
      unsigned l = 0, count = 0, range = w;
      for (unsigned j = 0; j < n; ++j) {
        unsigned p = b.op[j] >> 1, bit = b.op[j] & 1;
        unsigned cut = 1 + (((range - 1) * p) >> 8);
        if (bit) {
          l += cut;
          range -= cut;
        } else
          range = cut;
        while (range < 128) {
          range <<= 1;
          l <<= 1;
          ++count;
        }
      }
      unsigned expected = count < 13 ? (l << 12) | (count << 8) | range : 0;
      assert(table.step[w - 128] == expected);
    }
  }
  assert(finish_partition(&fast) && finish_partition(&slow));
  assert(fast.used == slow.used && !memcmp(fast.bytes, slow.bytes, fast.used));
  free(fast.bytes);
  free(slow.bytes);
}

static void reference_forward(int16_t input[4][4], int16_t output[4][4]) {
  int t[4][4];
  for (int i = 0; i < 4; i++) {
    int a = input[i][0] + input[i][3], b = input[i][1] + input[i][2];
    int p = input[i][0] - input[i][3], q = input[i][1] - input[i][2];
    t[i][0] = (a + b) * 8;
    t[i][1] = (p * 5352 + q * 2217 + 1812) >> 9;
    t[i][2] = (a - b) * 8;
    t[i][3] = (p * 2217 - q * 5352 + 937) >> 9;
  }
  for (int i = 0; i < 4; i++) {
    int a = t[0][i] + t[3][i] + 7, b = t[1][i] + t[2][i];
    int p = t[0][i] - t[3][i], q = t[1][i] - t[2][i];
    output[0][i] = (a + b) >> 4;
    output[1][i] = ((p * 5352 + q * 2217 + 12000) >> 16) + (p != 0);
    output[2][i] = (a - b) >> 4;
    output[3][i] = (p * 2217 - q * 5352 + 51000) >> 16;
  }
}

static void transform_checks(void) {
  for (int test = 0; test < 100000; ++test) {
    int16_t input[2][4][4], expected[2][4][4], packed[4][8];
    int16x8_t r[4];
    for (int i = 0; i < 4; ++i) {
      for (int j = 0; j < 8; ++j) {
        int v = (int)(random32() & 255) - (int)(random32() & 255);
        if (test < 256) v = (random32() & 1) ? 255 : -255;
        packed[i][j] = input[j / 4][i][j % 4] = v;
      }
      r[i] = vld1q_s16(packed[i]);
    }
    reference_forward(input[0], expected[0]);
    reference_forward(input[1], expected[1]);
    uint8_t src[16], pred[16];
    int16_t one[16];
    for (int j = 0; j < 16; ++j) {
      int v = input[0][j / 4][j % 4];
      src[j] = (uint8_t)(v > 0 ? v : 0);
      pred[j] = (uint8_t)(v < 0 ? -v : 0);
    }
    vector_store(one, forward_matrix(vld1q_u8(src), vld1q_u8(pred)));
    assert(!memcmp(one, expected[0], sizeof(one)));
    qw_forward_pair(r);
    for (int i = 0; i < 4; ++i) {
      vst1q_s16(packed[i], r[i]);
      assert(!memcmp(packed[i], expected[0][i], 8));
      assert(!memcmp(packed[i] + 4, expected[1][i], 8));
    }
#if defined(SIMDE_X86_AVX2_NATIVE)
    Scale s = make_scale(4 + random32() % 129, 4 + random32() % 281, PLAIN);
    Trim t;
    price_levels(&t, &s, PLAIN, test & 1, test & 2);
    Matrix x = {vget_low_s16(r[0]), vget_low_s16(r[1]), vget_low_s16(r[2]),
                vget_low_s16(r[3])};
    Matrix y = {vget_high_s16(r[0]), vget_high_s16(r[1]), vget_high_s16(r[2]),
                vget_high_s16(r[3])};
    unsigned result[2], weight = 18 + random32() % 10000;
    estimate_both(r, &s, &t, weight, result);
    assert(result[0] == estimate(x, &s, &t, weight));
    assert(result[1] == estimate(y, &s, &t, weight));
#endif
  }
}

static void inverse_checks(void) {
  for (int test = 0; test < 65536; ++test) {
    int16_t in[16], out[16], ref[16], coeff[16] = {0};
    uint8_t bytes[16], a[16], b[16];
    for (int j = 0; j < 16; ++j) {
      in[j] = (int16_t)random32();
      bytes[j] = (uint8_t)random32();
    }
    in[4] = (int16_t)test;
    vector_store(out, cosine(load4(in)));
    for (int j = 0; j < 4; ++j) {
      int sum = (int16_t)(in[j] + in[8 + j]), dif = (int16_t)(in[j] - in[8 + j]);
      int cb = (int16_t)(in[4 + j] + ((in[4 + j] * 20091) >> 16));
      int cd = (int16_t)(in[12 + j] + ((in[12 + j] * 20091) >> 16));
      int odd = (int16_t)(cb + ((in[12 + j] * 35468) >> 16));
      int alt = (int16_t)(((in[4 + j] * 35468) >> 16) - cd);
      ref[j] = (int16_t)(sum + odd);
      ref[j + 4] = (int16_t)(dif + alt);
      ref[j + 8] = (int16_t)(dif - alt);
      ref[j + 12] = (int16_t)(sum - odd);
    }
    assert(!memcmp(out, ref, sizeof(out)));
    int dc = (int16_t)test;
    uint8x16_t pred = vld1q_u8(bytes);
    /* DC comes from the caller, even if the stored DC slot is nonzero.
     * Check the shortcut against scalar rounding and clipping. */
    coeff[0] = (int16_t)random32();
    vst1q_u8(a, correct(pred, coeff, dc, 1));
    vst1q_u8(b, correct(pred, NULL, dc, 0));
    for (int j = 0; j < 16; ++j) {
      int value = bytes[j] + ((dc + 4) >> 3);
      assert(a[j] == (value < 0 ? 0 : value > 255 ? 255 : value));
      assert(a[j] == b[j]);
    }

    /* A single AC anywhere must keep the full inverse transform. */
    coeff[1 + test % 15] = test & 1 ? 128 : -256;
    vst1q_u8(a, correct(pred, coeff, dc, 1));
    coeff[0] = (int16_t)dc;
    Matrix m = transpose4(cosine(transpose4(cosine(load4(coeff)))));
    vector_store(out, m);
    for (int j = 0; j < 16; ++j) {
      int value = bytes[j] + ((out[j] + 4) >> 3);
      assert(a[j] == (value < 0 ? 0 : value > 255 ? 255 : value));
    }
  }
}

int main(void) {
  transfer_checks();
  transform_checks();
  inverse_checks();
  puts("VP8 transfer and transform checks passed");
  return 0;
}
