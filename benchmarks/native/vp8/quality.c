/* Supplemental metrics, outside the timed interval. Compare visible RGB
 * composited onto black and count all differences in straight RGBA separately.
 * SSIM uses full-range BT.601 luma, non-overlapping 8x8 windows, population
 * moments and pixel weighting. Include the right and bottom partial windows.
 */
#include <stdint.h>

static int visible(int c, int a) { return (c * a + 127) / 255; }

static int luma(const uint8_t* src, int* rgb) {
  for (int i = 0; i < 3; ++i) rgb[i] = visible(src[i], src[3]);
  return (299 * rgb[0] + 587 * rgb[1] + 114 * rgb[2] + 500) / 1000;
}

void quality(const uint8_t* ref, const uint8_t* got, int w, int h,
             uint64_t* sse, double* ssim) {
  uint64_t error = 0;
  double score = 0;
  for (int y = 0; y < h; y += 8) {
    for (int x = 0; x < w; x += 8) {
      int n = 0, a = 0, b = 0, aa = 0, bb = 0, ab = 0;
      for (int j = y; j < y + 8 && j < h; ++j) {
        for (int i = x; i < x + 8 && i < w; ++i) {
          const int offset = 4 * (j * w + i);
          int p[3], q[3];
          const int u = luma(ref + offset, p), v = luma(got + offset, q);
          for (int k = 0; k < 3; ++k) {
            const int d = p[k] - q[k];
            error += d * d;
          }
          ++n;
          a += u;
          b += v;
          aa += u * u;
          bb += v * v;
          ab += u * v;
        }
      }
      const double c1 = 2.55 * 2.55 * n * n, c2 = 7.65 * 7.65 * n * n;
      const double brightness = (2 * a * b + c1) / (a * a + b * b + c1);
      const double structure =
          (2 * (n * ab - a * b) + c2) / (n * (aa + bb) - a * a - b * b + c2);
      score += n * brightness * structure;
    }
  }
  *sse = error;
  *ssim = score / (w * h);
}
