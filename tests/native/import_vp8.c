/* Independent scalar checks of the encoder input stage. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lossy/color.c"

static void tables(void) {
  InitInverseGamma();
  for (int x = 0; x < 256; x += 16) {
    uint8_t t[16];
    for (int k = 0; k < 16; k++) t[k] = x + k;
    uint8x16_t a = vld1q_u8(t), b = low_lookup(a);
    uint16_t u[16];
    vst1q_u16(u, linear8(vget_low_u8(a), vget_low_u8(b)));
    vst1q_u16(u + 8, linear8(vget_high_u8(a), vget_high_u8(b)));
    for (int k = 0; k < 16; k++) assert(u[k] == GammaToLinear(x + k));
  }
  for (int x = 0; x <= 4 * 4095; x += 8) {
    uint16_t t[8], u[8];
    for (int k = 0; k < 8; k++) t[k] = qw_min(x + k, 4 * 4095);
    vst1q_u16(u, ungamma(vld1q_u16(t)));
    for (int k = 0; k < 8; k++) assert(u[k] == LinearToGamma(t[k], 0));
  }
  for (int x = 1; x <= 1020; x += 4) {
    uint16_t t[4] = {x, x + 1, x + 2, x + 3};
    uint32_t u[4];
    vst1q_u32(u, inverse4(vld1_u16(t)));
    for (int k = 0; k < 4; k++) assert(u[k] == kInvAlpha[x + k]);
  }
}

static void colors(void) {
  for (int r = 0; r < 256; r++)
    for (int g = 0; g < 256; g++)
      for (int b = 0; b < 256; b += 16) {
        uint8_t t[64], u[16], a[16], channel[16];
        for (int i = 0; i < 16; ++i) {
          t[4 * i] = r;
          t[4 * i + 1] = g;
          t[4 * i + 2] = b + i;
          t[4 * i + 3] = i * 17;
        }
        uint8x16x4_t p = ya16(t, u, a);
        for (int k = 0; k < 4; ++k) {
          vst1q_u8(channel, p.val[k]);
          for (int i = 0; i < 16; ++i) assert(channel[i] == t[4 * i + k]);
        }
        for (int i = 0; i < 16; i++) {
          assert(a[i] == i * 17);
          assert(u[i] == VP8RGBToY(r, g, b + i, YUV_HALF));
        }
      }
}

static unsigned rng = 1823;
static uint8_t byte(void) {
  rng = rng * 1664525u + 1013904223u;
  return rng >> 24;
}
static void weights(void) {
  for (int rep = 0; rep < 16; rep++)
    for (int s = 0; s <= 1020; s++) {
      uint8_t a[64], b[64], u[8], v[8];
      for (int i = 0; i < 64; i++) {
        a[i] = byte();
        b[i] = byte();
      }
      for (int j = 0; j < 8; j++) {
        int total = (s + 13 * j) % 1021;
        for (int k = 0; k < 4; k++) {
          int id = (k + rep) % 4;
          (id < 2 ? a : b)[8 * j + 4 * (id & 1) + 3] =
              qw_min(255, qw_max(0, total - 255 * k));
        }
      }
      mixed16(vld4q_u8(a), vld4q_u8(b), u, v);
      for (int j = 0; j < 8; j++) {
        uint8_t cu, cv;
        chroma(a + j * 8, b + j * 8, 4, 1, &cu, &cv);
        assert(u[j] == cu && v[j] == cv);
      }
    }
}

static void borders(void) {
  for (int w = 1; w <= 64; w++)
    for (int h = 1; h <= 32; h++) {
      enum { PITCH = 69, UVP = 37 };
      uint8_t a[PITCH * 32], src[PITCH * 32 + 2 * UVP * 16], dst[sizeof(src)];
      for (size_t i = 0; i < sizeof(src); i++) src[i] = byte();
      for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) {
          int part = (i / 8 + 3 * (j / 8) + w + h) % 6;
          a[j * PITCH + i] = part < 3 ? 0 : part == 3 ? 255 : (byte() & 3);
        }
      memcpy(dst, src, sizeof(src));
      WebPPicture pic = {.width = w,
                         .height = h,
                         .a = a,
                         .a_stride = PITCH,
                         .y = src,
                         .y_stride = PITCH,
                         .u = src + 32 * PITCH,
                         .v = src + 32 * PITCH + 16 * UVP,
                         .uv_stride = UVP};
      WebPCleanupTransparentArea(&pic);
      pic.y = dst;
      pic.u = dst + 32 * PITCH;
      pic.v = pic.u + 16 * UVP;
      cleanup(&pic, 0);
      assert(!memcmp(src, dst, sizeof(src)));
    }
}

// Exhaust the 16-bit transparency map of an 8x8 tile. Leave a single
// nonzero alpha in each visible 2x2 group, including values as low as 1.
static void compact_chroma(void) {
  for (unsigned clear = 0; clear <= 65535; ++clear) {
    uint8_t a[8 * 9] = {0}, y[8 * 9] = {0}, u[4 * 5], v[4 * 5];
    int total = 0, su = 0, sv = 0;
    for (int i = 0; i < 16; ++i) {
      const int j = (i / 4) * 5 + i % 4;
      u[j] = byte();
      v[j] = byte();
      if (clear & (1u << i)) continue;
      const int x = 2 * (i % 4) + (i & 1);
      const int row = 2 * (i / 4) + (i >> 1 & 1);
      a[row * 9 + x] = i + 1;
      su += u[j];
      sv += v[j];
      total++;
    }
    assert(smooth(y, 9, a, 9, u, v, 5, 1) == !total);
    if (!total) continue;
    for (int i = 0; i < 16; ++i) {
      if (!(clear & (1u << i))) continue;
      const int j = (i / 4) * 5 + i % 4;
      assert(u[j] == (su + total / 2) / total);
      assert(v[j] == (sv + total / 2) / total);
    }
  }
}

int main(void) {
  tables();
  colors();
  weights();
  borders();
  compact_chroma();
  puts(
      "Verified all RGB luma values, gamma tables, alpha sums and 2,048 padded "
      "cleanup cases plus 65,536 compact chroma masks.");
  return 0;
}
