// Small C ABI for in-memory timings. One handle per calling thread.
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

#include "wll.h"
#ifndef PATCH_ONLY
#include "webp/decode.h"
#include "webp/encode.h"
#include "wpd.h"
#ifdef WITH_IMAGEIO
int imageio_decode(const uint8_t*, size_t, int, int, uint8_t*);
#endif
#endif

typedef struct {
  wll_encoder* enc;
  wll_decoder* dec;
#ifndef PATCH_ONLY
  WPDDecoder* wpd;
  int threads;
#endif
} Session;

void destroy(Session* s) {
  if (!s) return;
  if (s->enc) wll_encoder_free(s->enc);
  if (s->dec) wll_decoder_free(s->dec);
#ifndef PATCH_ONLY
  if (s->wpd) wpd_decoder_free(s->wpd);
#endif
  free(s);
}

Session* create(int threads) {
  Session* s = calloc(1, sizeof(*s));
  if (!s) return NULL;
  s->enc = wll_encoder_new();
  s->dec = wll_decoder_new();
  if (!s->enc || !s->dec || wll_encoder_set_level(s->enc, WLL_LEVEL_FAST))
    goto fail;
#ifndef PATCH_ONLY
  s->threads = threads;
  s->wpd = wpd_decoder_create();
  WPDDecoderOptions opts = WPD_DECODER_OPTIONS_INIT;
  opts.n_threads = threads;
  if (!s->wpd || wpd_decoder_set_options(s->wpd, &opts) ||
      wpd_decoder_set_output_format(s->wpd, WPD_PIX_FMT_RGBA))
    goto fail;
#endif
#ifdef PATCH_ONLY
#ifdef QUICKWEBP_NATIVE
  if (wll_decoder_set_threads(s->dec, threads) ||
      wll_encoder_set_threads(s->enc, threads))
    goto fail;
#else
  extern void wll_pipeline(wll_decoder*, int);
  wll_pipeline(s->dec, threads != 1);
#endif
#endif
  return s;
fail:
  destroy(s);
  return NULL;
}

size_t encode_image(Session* s, int mode, const uint8_t* rgba, int w, int h,
                    uint8_t** out) {
  *out = NULL;
#ifndef PATCH_ONLY
  if (mode > 0) {
    WebPConfig c;
    WebPPicture pic;
    WebPMemoryWriter wr;
    if (!WebPConfigInit(&c) || !WebPPictureInit(&pic)) return 0;
    if (mode >= 256) {
      // The control DLL uses 256 + quality for the fastest preset and
      // 512 + quality for the default preset.
      if (mode >= 768 || (mode & 255) > 100) return 0;
      c.method = mode >= 512 ? 4 : 0;
      c.quality = (float)(mode & 255);
    } else {
      if (!WebPConfigLosslessPreset(&c, mode - 1)) return 0;
      c.exact = 1;
      pic.use_argb = 1;
    }
    c.thread_level = s->threads > 1;
    pic.width = w;
    pic.height = h;
    WebPMemoryWriterInit(&wr);
    pic.writer = WebPMemoryWrite;
    pic.custom_ptr = &wr;
    int ok = WebPPictureImportRGBA(&pic, rgba, w * 4) && WebPEncode(&c, &pic);
    WebPPictureFree(&pic);
    if (!ok) {
      WebPMemoryWriterClear(&wr);
      return 0;
    }
    *out = wr.mem;
    return wr.size;
  }
#endif
#ifdef QUICKWEBP_NATIVE
#ifdef QUICKWEBP_VP8
  if (mode >= 256 && mode <= 356) {
    size_t size = 0;
    if (wll_encoder_encode_lossy(s->enc, rgba, w, h, (size_t)w * 4,
                                 mode - 256, out, &size) != WLL_OK)
      return 0;
    return size;
  }
  if (mode >= 512 && mode <= 612) {
    size_t size = 0;
    if (wll_encoder_encode_lossy_compact(s->enc, rgba, w, h, (size_t)w * 4,
                                         mode - 512, out, &size) != WLL_OK)
      return 0;
    return size;
  }
#endif
  if (mode < 0 || mode > 2) return 0;
  int level = mode == 0   ? WLL_LEVEL_FAST
              : mode == 1 ? WLL_LEVEL_COMPACT
                          : WLL_LEVEL_DEFAULT;
  if (wll_encoder_set_level(s->enc, level)) return 0;
#endif
  size_t n = 0;
  if (wll_encoder_encode(s->enc, rgba, w, h, w * 4, out, &n) != WLL_OK)
    return 0;
  return n;
}

void release_image(int mode, uint8_t* out) {
#ifdef PATCH_ONLY
  (void)mode;
#else
  if (mode > 0) {
    WebPFree(out);
    return;
  }
#endif
  wll_free(out);
}

int decode_image(Session* s, int mode, const uint8_t* data, size_t n, int w,
                 int h, uint8_t* out) {
#ifdef PATCH_ONLY
  (void)mode;
#else
  size_t size = (size_t)w * h * 4;
  if (mode == 1) return WebPDecodeRGBAInto(data, n, out, size, w * 4) != NULL;
  if (mode == 4) {
    WebPDecoderConfig c;
    if (!WebPInitDecoderConfig(&c)) return 0;
    c.options.use_threads = 1;
    c.output.colorspace = MODE_RGBA;
    c.output.is_external_memory = 1;
    c.output.u.RGBA.rgba = out;
    c.output.u.RGBA.stride = 4 * w;
    c.output.u.RGBA.size = size;
    int ok = WebPDecode(data, n, &c) == VP8_STATUS_OK;
    WebPFreeDecBuffer(&c.output);
    return ok;
  }
#ifdef WITH_IMAGEIO
  if (mode == 3) return imageio_decode(data, n, w, h, out);
#endif
  if (mode == 2) {
    WPDOutputBuffer buf = WPD_OUTPUT_BUFFER_INIT;
    buf.plane[0] = (WPDOutputPlane){out, size, w * 4};
    WPDFrame frame = WPD_FRAME_INIT;
    if (wpd_decoder_set_output_buffer(s->wpd, &buf) ||
        wpd_decoder_open_borrowed(s->wpd, data, n))
      return 0;
    int ok = wpd_decoder_next_frame(s->wpd, &frame) == 1;
    wpd_frame_free(&frame);
    return ok;
  }
#endif
  return wll_decoder_decode(s->dec, data, n, out, w, h, w * 4) == WLL_OK;
}
