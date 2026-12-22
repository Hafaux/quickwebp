/* RGBA8 to 4:2:0 using the exact gamma, alpha weights and rounding of
 * libwebp's standard WebPPictureImportRGBA. Reuse its private constants
 * from the pinned source. See third_party/libwebp for copyright and grant. */
#include "src/enc/picture_csp_enc.c"
#include "lossy/parallel.h"

static uint16_t inverse_gamma[4 * 4095 + 1];

static void InitInverseGamma(void);
WEBP_DSP_INIT_FUNC(InitInverseGamma) {
  InitGammaTables();
  for (int v = 0; v <= 4 * 4095; ++v) inverse_gamma[v] = LinearToGamma(v, 0);
}

static inline unsigned avg(const uint8_t* a, const uint8_t* b, int i) {
  return inverse_gamma[GammaToLinear(a[0]) + GammaToLinear(b[0]) +
                       GammaToLinear(a[i]) + GammaToLinear(b[i])];
}

static inline unsigned avg_weighted(const uint8_t* a, const uint8_t* b, int i,
                                    const uint8_t* p, const uint8_t* q,
                                    unsigned inv) {
  unsigned sum = GammaToLinear(a[0]) * p[0] + GammaToLinear(b[0]) * q[0] +
                 GammaToLinear(a[i]) * p[i] + GammaToLinear(b[i]) * q[i];
  return inverse_gamma[(sum * inv) >> (kAlphaFix - 2)];
}

static inline void chroma(const uint8_t* a, const uint8_t* b, int i, int alpha,
                          uint8_t* u, uint8_t* v) {
  unsigned total = alpha ? a[3] + a[i + 3] + b[3] + b[i + 3] : 0;
  int r, g, blue;
  if (!total || total == 1020) {
    r = avg(a, b, i);
    g = avg(a + 1, b + 1, i);
    blue = avg(a + 2, b + 2, i);
  } else {
    unsigned inv = kInvAlpha[total];
    r = avg_weighted(a, b, i, a + 3, b + 3, inv);
    g = avg_weighted(a + 1, b + 1, i, a + 3, b + 3, inv);
    blue = avg_weighted(a + 2, b + 2, i, a + 3, b + 3, inv);
  }
  *u = VP8RGBToU(r, g, blue, YUV_HALF << 2);
  *v = VP8RGBToV(r, g, blue, YUV_HALF << 2);
}

static void uv_row(const uint8_t* a, const uint8_t* b, int w, int alpha,
                   uint8_t* u, uint8_t* v) {
  for (int x = 0; x < w / 2; ++x)
    chroma(a + 8 * x, b + 8 * x, 4, alpha, u + x, v + x);
  if (w & 1)
    chroma(a + 4 * (w - 1), b + 4 * (w - 1), 0, alpha, u + w / 2, v + w / 2);
}

static inline void ya_row(const uint8_t* restrict src, uint8_t* restrict y,
                          uint8_t* restrict a, int w) {
  for (int x = 0; x < w; ++x) {
    y[x] = VP8RGBToY(src[x * 4], src[x * 4 + 1], src[x * 4 + 2], YUV_HALF);
    a[x] = src[x * 4 + 3];
  }
}

int qw_to_yuva(WebPPicture* pic, const uint8_t* src, size_t stride,
               int threads) {
  const int w = pic->width, h = pic->height;
  pic->colorspace = WEBP_YUV420A;
  if (!WebPPictureAllocYUVA(pic)) return 0;
  InitInverseGamma();
  WebPInitAlphaProcessing();
  const int bands = (h + 7) / 8;
  const int jobs = qw_min(bands, qw_workers(threads, w * h, 8192));
  unsigned char alpha[16];
  unsigned char* any = alpha;
  qw_apply(jobs, ^(size_t k) {
    const int first = 8 * (bands * k / jobs);
    const int end = qw_min(h, 8 * (bands * (k + 1) / jobs));
    const int start_uv = (first >> 1) * pic->uv_stride;
    WebPPicture slice = *pic;
    slice.height = end - first;
    slice.y += first * pic->y_stride;
    slice.a += first * pic->a_stride;
    slice.u += start_uv;
    slice.v += start_uv;
    int transparent = 0;
    for (int y = first; y < end; y += 2) {
      const int y1 = qw_min(y + 1, h - 1);
      const uint8_t* a = src + y * stride;
      const uint8_t* b = src + y1 * stride;
      ya_row(a, pic->y + y * pic->y_stride, pic->a + y * pic->a_stride, w);
      if (y1 != y)
        ya_row(b, pic->y + y1 * pic->y_stride, pic->a + y1 * pic->a_stride, w);
      const uint8_t* mask = pic->a + y * pic->a_stride;
      int visible = WebPHasAlpha8b(mask, w);
      if (!visible && y1 != y)
        visible = WebPHasAlpha8b(mask + pic->a_stride, w);
      transparent |= visible;
      const int uv = (y >> 1) * pic->uv_stride;
      if (visible)
        uv_row(a, b, w, 1, pic->u + uv, pic->v + uv);
      else
        uv_row(a, b, w, 0, pic->u + uv, pic->v + uv);
    }
    any[k] = transparent;
    if (transparent) WebPCleanupTransparentArea(&slice);
  });
  int found = 0;
  for (int i = 0; i < jobs; ++i) found |= alpha[i];
  if (!found) {
    pic->a = NULL;
    pic->colorspace = WEBP_YUV420;
  }
  return 1;
}
