/* Compare the converter with a scalar model written from its definition.
 * The model itself was checked against WebPPictureImportRGBA as a black box. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vp8/convert.c"

#define CHECK(x)                                             \
  do {                                                       \
    if (!(x)) {                                              \
      fprintf(stderr, "convert.c:%d: %s\n", __LINE__, #x);   \
      exit(1);                                               \
    }                                                        \
  } while (0)

static int forward[256], knots[34];
static uint32_t state = 1;

static uint32_t draw(void) {
  state ^= state << 13;
  state ^= state >> 17;
  return state ^= state << 5;
}

static int back(int sum) {
  int i = sum >> 9, f = sum & 511;
  return (knots[i] * (512 - f) + knots[i + 1] * f + 64) >> 7;
}

static void curves(void) {
  for (int i = 0; i < 256; i++) forward[i] = (int)floor(4095 * pow(i / 255., .8) + .5);
#if defined(SIMDE_X86_AVX2_NATIVE)
  for (int i = 0; i < 256; ++i) CHECK(qw_linear_gather[i] == forward[i]);
#endif
  for (int i = 0; i <= 32; i++) knots[i] = (int)floor(255 * pow(128. * i / 4095, 1.25) + .5);
  const Curve c = load_curve();
  for (int x = 0; x < 256; x += 16) {
    uint8_t t[16], g[3][16];
    for (int k = 0; k < 16; k++) t[k] = (uint8_t)(x + k);
    uint8x16x3_t p = linear(&c, vld1q_u8(t));
    for (int k = 0; k < 3; k++) vst1q_u8(g[k], p.val[k]);
    for (int k = 0; k < 16; k++) CHECK(16 * g[0][k] + g[1][k] + g[2][k] == forward[x + k]);
  }
  for (int x = 0; x <= 4 * 4095; x += 16) {
    uint16_t t[16];
    int16_t g[16];
    for (int k = 0; k < 16; k++) t[k] = (uint16_t)qw_min(x + k, 4 * 4095);
    int16x8x2_t p = gamma4(load32(qw_knot), load32(qw_rise), t);
    vst1q_s16(g, p.val[0]);
    vst1q_s16(g + 8, p.val[1]);
    for (int k = 0; k < 16; k++) CHECK(g[k] == back(t[k]));
  }
  for (uint32_t x = 1; x <= 1020; x++) {
    float32x4_t q = vdivq_f32(vdupq_n_f32(1 << 19), vcvtq_f32_u32(vdupq_n_u32(x)));
    CHECK(vgetq_lane_u32(vcvtq_u32_f32(q), 0) == (1u << 19) / x);
  }
}

static void model(const uint8_t *s, size_t stride, int w, int h, uint8_t *y, uint8_t *u,
                  uint8_t *v) {
  for (int j = 0; j < h; j++)
    for (int i = 0; i < w; i++) {
      const uint8_t *p = s + j * stride + 4 * i;
      y[j * w + i] = (uint8_t)((16839 * p[0] + 33059 * p[1] + 6420 * p[2] + 1081344) >> 16);
    }
  for (int j = 0; j < h; j += 2)
    for (int i = 0; i < w; i += 2) {
      int64_t c[3], alpha = 0, sum[3] = {0}, mean[3] = {0};
      for (int k = 0; k < 4; k++) {
        const uint8_t *p = s + qw_min(j + k / 2, h - 1) * stride + 4 * qw_min(i + k % 2, w - 1);
        alpha += p[3];
        for (int n = 0; n < 3; n++) sum[n] += forward[p[n]], mean[n] += p[3] * forward[p[n]];
      }
      for (int n = 0; n < 3; n++) {
        if (alpha != 0 && alpha != 1020) sum[n] = (mean[n] * ((1 << 19) / alpha)) >> 17;
        c[n] = back((int)sum[n]);
      }
      const int at = j / 2 * ((w + 1) / 2) + i / 2, half = (128 << 18) + (1 << 17);
      u[at] = (uint8_t)((-9719 * c[0] - 19081 * c[1] + 28800 * c[2] + half) >> 18);
      v[at] = (uint8_t)((28800 * c[0] - 24116 * c[1] - 4684 * c[2] + half) >> 18);
    }
}

enum { GUARD = 64 };

static uint8_t *plane(size_t n) {
  uint8_t *p = malloc(n + 2 * GUARD);
  CHECK(p);
  memset(p, 0xA5, n + 2 * GUARD);
  return p + GUARD;
}

static void release(uint8_t *p, size_t n) {
  for (int i = 0; i < GUARD; i++) CHECK(p[-1 - i] == 0xA5 && p[n + i] == 0xA5);
  free(p - GUARD);
}

/* The source ends with its last pixel, so sanitizers see any overread. */
static void compare(const uint8_t *s, size_t stride, int w, int h, int workers) {
  const size_t n = (size_t)w * h, m = (size_t)((w + 1) / 2) * ((h + 1) / 2);
  uint8_t *y = plane(n), *u = plane(m), *v = plane(m), *a = plane(n);
  uint8_t *ey = plane(n), *eu = plane(m), *ev = plane(m);
  int clear = 0;
  for (int j = 0; j < h; j++)
    for (int i = 0; i < w; i++) clear |= s[j * stride + 4 * i + 3] != 255;
  model(s, stride, w, h, ey, eu, ev);
  CHECK(!qw_import(s, stride, w, h, workers, y, u, v, a) == !clear);
  CHECK(!memcmp(y, ey, n) && !memcmp(u, eu, m) && !memcmp(v, ev, m));
  if (clear)
    for (int j = 0; j < h; j++)
      for (int i = 0; i < w; i++) CHECK(a[(size_t)j * w + i] == s[j * stride + 4 * i + 3]);
  release(y, n), release(u, m), release(v, m), release(a, n);
  release(ey, n), release(eu, m), release(ev, m);
}

static void image(int w, int h, int kind, int workers) {
  const size_t stride = 4 * (size_t)w + draw() % 9, size = (h - 1) * stride + 4 * (size_t)w;
  uint8_t *s = malloc(size);
  CHECK(s);
  for (size_t i = 0; i < size; i++) s[i] = (uint8_t)(draw() >> 11);
  const int dark = draw() % 3 ? 0 : 1 + draw() % 7;
  const size_t one = draw() % ((size_t)w * h);
  for (int j = 0; j < h; j++)
    for (int i = 0; i < w; i++) {
      uint8_t *p = s + j * stride + 4 * i;
      for (int k = 0; k < 3; k++) p[k] >>= dark;
      switch (kind) {
        case 0: p[3] = 255; break;
        case 1: p[3] = (size_t)j * w + i == one ? 254 : 255; break;
        case 2: p[3] = p[3] & 1 ? 255 : 0; break;
        case 3: p[3] &= 3; break;
        case 4: p[3] = i / 40 & 1 ? 255 : p[3]; break;
        case 5: p[3] = 0; break;
        case 6: p[3] |= 0xFC; break;
        default: break;
      }
    }
  compare(s, stride, w, h, workers);
  free(s);
}

static void colors(void) {
  enum { W = 1024 };
  uint8_t *s = malloc(W * W * 4);
  CHECK(s);
  for (int part = 0; part < 16; part++) {
    for (int i = 0; i < W * W; i++) {
      int x = part * W * W + i;
      s[4 * i] = (uint8_t)x, s[4 * i + 1] = (uint8_t)(x >> 8), s[4 * i + 2] = (uint8_t)(x >> 16);
      s[4 * i + 3] = 255;
    }
    compare(s, 4 * W, W, W, 2);
  }
  free(s);
}

/* Verify every unsigned byte plus signed byte, including both saturation
 * endpoints. This also covers the x86 mixed-signedness SIMD replacement. */
static void saturating_add(void) {
  for (int a = 0; a < 256; ++a) {
    for (int b = -128; b < 128; b += 16) {
      int8_t delta[16];
      uint8_t result[16];
      for (int i = 0; i < 16; ++i) delta[i] = (int8_t)(b + i);
      vst1q_u8(result, vsqaddq_u8(vdupq_n_u8((uint8_t)a), vld1q_s8(delta)));
      for (int i = 0; i < 16; ++i) CHECK(result[i] == qw_max(0, qw_min(255, a + b + i)));
    }
  }
}

static void leading_zeros(void) {
  for (int base = 0; base < 256; base += 16) {
    uint8_t input[16], result[16];
    for (int i = 0; i < 16; ++i) input[i] = (uint8_t)(base + i);
    vst1q_u8(result, vclzq_u8(vld1q_u8(input)));
    for (int i = 0; i < 16; ++i) {
      int count = 0;
      for (unsigned bit = 128; bit && !(input[i] & bit); bit >>= 1) ++count;
      CHECK(result[i] == count);
    }
  }
  for (unsigned base = 0; base < 65536; base += 8) {
    uint16_t input[8], result[8];
    for (int i = 0; i < 8; ++i) input[i] = (uint16_t)(base + i);
    vst1q_u16(result, vclzq_u16(vld1q_u16(input)));
    int16_t signed_result[8];
    vst1q_s16(signed_result, vclzq_s16(vreinterpretq_s16_u16(vld1q_u16(input))));
    for (int i = 0; i < 8; ++i) {
      int count = 0;
      for (unsigned bit = 32768; bit && !(input[i] & bit); bit >>= 1) ++count;
      CHECK(result[i] == count && signed_result[i] == count);
    }
  }
  for (int n = 0; n < 33; ++n) {
    uint32_t input[4] = {n == 32 ? 0u : (UINT32_C(1) << n), 0, UINT32_MAX, draw()};
    uint32_t result[4];
    vst1q_u32(result, vclzq_u32(vld1q_u32(input)));
    for (int i = 0; i < 4; ++i) {
      int count = 0;
      for (uint32_t bit = UINT32_C(1) << 31; bit && !(input[i] & bit); bit >>= 1) ++count;
      CHECK(result[i] == (uint32_t)count);
    }
  }
}

int main(void) {
  leading_zeros();
  saturating_add();
  curves();
  colors();
  for (int w = 1; w <= 70; w++)
    for (int h = 1; h <= 5; h++)
      for (int kind = 0; kind < 8; kind++) image(w, h, kind, 1);
  for (int i = 0; i < 200; i++)
    image(1 + draw() % 1400, 1 + draw() % 300, i % 8, 1 + i % 3);
  /* More rows than fit one flag each at the usual slice size */
  image(3, 70001, 1, 3);
  image(9, 70000, 4, 3);
  puts("Colour import matches its definition.");
  return 0;
}
