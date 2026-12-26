/* SPDX-License-Identifier: Apache-2.0 */
/* Check the one-call encoders against a compact, single-worker context.
 * Include padding, negative stride, and RGB behind transparent pixels. */
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include <webp/decode.h>
#include <webp/encode.h>
#include <webp/quickwebp.h>

typedef size_t lossy_fn(const uint8_t *, int, int, int, float, uint8_t **);
typedef size_t lossless_fn(const uint8_t *, int, int, int, uint8_t **);

int main(void) {
  enum { W = 67, H = 35, ROW = W * 4, PITCH = ROW + 5 };
  lossy_fn *const lossy[] = {WebPEncodeRGB, WebPEncodeBGR, WebPEncodeRGBA, WebPEncodeBGRA};
  lossless_fn *const exact[] = {WebPEncodeLosslessRGB, WebPEncodeLosslessBGR,
                                WebPEncodeLosslessRGBA, WebPEncodeLosslessBGRA};
  uint8_t pixels[H * PITCH], copy[sizeof(pixels)], rgba[H * ROW];
  for (size_t i = 0; i < sizeof(pixels); ++i) pixels[i] = (uint8_t)(i * 43 + i / 5);
  memcpy(copy, pixels, sizeof(pixels));
  qw_encoder *e = qw_encoder_new();
  assert(e && !qw_encoder_set_threads(e, 1));
  for (int layout = 0; layout < 4; ++layout) {
    const int channels = 3 + (layout >> 1), bgr = layout & 1;
    for (int sign = -1; sign <= 1; sign += 2) {
      const uint8_t *input = pixels + (sign < 0 ? (H - 1) * PITCH : 0);
      const int pitch = sign * PITCH;
      for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
          const uint8_t *p = input + y * pitch + x * channels;
          uint8_t *q = rgba + y * ROW + x * 4;
          q[0] = p[bgr ? 2 : 0];
          q[1] = p[1];
          q[2] = p[bgr ? 0 : 2];
          q[3] = channels == 4 ? p[3] : 255;
        }
      }
      for (int k = 0; k < 4; ++k) {
        const int quality[] = {0, 75, 100, 75};
        const qw_encode_options options = {k == 3, quality[k], 1};
        uint8_t *file = NULL, *expected = NULL;
        size_t size = 0;
        assert(!qw_encoder_encode(e, rgba, W, H, ROW, &options, &expected, &size));
        size_t n = options.lossless ? exact[layout](input, W, H, pitch, &file)
                                    : lossy[layout](input, W, H, pitch, quality[k], &file);
        assert(n && file && n == size && !memcmp(file, expected, n));
        int w, h;
        uint8_t *decoded = WebPDecodeRGBA(file, n, &w, &h);
        assert(decoded && w == W && h == H);
        if (options.lossless) assert(!memcmp(decoded, rgba, sizeof(rgba)));
        for (int i = 3; i < H * ROW; i += 4) assert(decoded[i] == rgba[i]);
        WebPFree(decoded);
        WebPFree(file);
        qw_free(expected);
      }
    }
  }
  assert(!memcmp(copy, pixels, sizeof(pixels)));
  uint8_t *out = pixels;
  assert(!WebPEncodeRGBA(pixels, W, H, ROW - 1, 75, &out) && !out);
  assert(!WebPEncodeRGBA(pixels, W, H, -ROW + 1, 75, &out) && !out);
  assert(!WebPEncodeRGBA(pixels, W, H, ROW, 101, &out) && !out);
  assert(!WebPEncodeLosslessRGBA(pixels, WEBP_MAX_DIMENSION + 1, 1, INT32_MAX, &out) && !out);
  qw_encoder_free(e);
  return 0;
}
