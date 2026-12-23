/* Native libwebp control. Include import, alpha, mux and output release.
 * This adapter is benchmark-only. The runner gives each caller a private
 * session. */
#include <stdint.h>
#include <stdlib.h>

#include "webp/decode.h"
#include "webp/encode.h"

void* create(int threads) { return (void*)(intptr_t)(threads + 1); }
void destroy(void* ctx) { (void)ctx; }

size_t encode_image(void* ctx, int mode, const uint8_t* src, int w, int h,
                    uint8_t** out) {
  WebPConfig c;
  WebPPicture pic;
  WebPMemoryWriter wr;
  *out = NULL;
  if (!WebPConfigInit(&c) || !WebPPictureInit(&pic)) return 0;
  c.quality = (float)(mode & 127);
  c.method = (mode >> 7) & 7;
  c.partitions = (mode >> 10) & 3;
  c.thread_level = ((intptr_t)ctx != 2);
  if (mode & (1 << 12)) c.alpha_compression = 0;
  if (mode & (1 << 13)) c.exact = 1;
  if (mode & (1 << 14)) c.use_sharp_yuv = 1;
  if (mode & (1 << 15)) c.segments = 1;
  pic.width = w;
  pic.height = h;
  WebPMemoryWriterInit(&wr);
  pic.writer = WebPMemoryWrite;
  pic.custom_ptr = &wr;
  const int ok =
      WebPPictureImportRGBA(&pic, src, 4 * w) && WebPEncode(&c, &pic);
  WebPPictureFree(&pic);
  if (!ok) {
    WebPMemoryWriterClear(&wr);
    return 0;
  }
  *out = wr.mem;
  return wr.size;
}

void release_image(int mode, uint8_t* out) {
  (void)mode;
  WebPFree(out);
}

int decode_image(void* ctx, int mode, const uint8_t* data, size_t n, int w,
                 int h, uint8_t* out) {
  if ((intptr_t)ctx == 2 && !mode)
    return WebPDecodeRGBAInto(data, n, out, (size_t)w * h * 4, 4 * w) != NULL;
  WebPDecoderConfig c;
  if (!WebPInitDecoderConfig(&c)) return 0;
  c.options.use_threads = ((intptr_t)ctx != 2);
  /* Diagnostic options are excluded from full-quality comparisons. */
  c.options.bypass_filtering = mode & 1;
  c.options.no_fancy_upsampling = (mode >> 1) & 1;
  c.output.colorspace = MODE_RGBA;
  c.output.is_external_memory = 1;
  c.output.u.RGBA.rgba = out;
  c.output.u.RGBA.stride = 4 * w;
  c.output.u.RGBA.size = (size_t)w * h * 4;
  int ok = WebPDecode(data, n, &c) == VP8_STATUS_OK;
  WebPFreeDecBuffer(&c.output);
  return ok;
}
