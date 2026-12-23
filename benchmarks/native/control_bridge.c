/* SPDX-License-Identifier: Apache-2.0
 * External benchmark controls only. Never linked into QuickWebP. */
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

#include "webp/decode.h"
#include "webp/encode.h"
#include "wpd.h"
#ifdef WITH_IMAGEIO
int imageio_decode(const uint8_t*, size_t, int, int, uint8_t*);
#endif

typedef struct {
  WPDDecoder* wpd;
  int threads;
} Session;

void destroy(Session* s) {
  if (!s) return;
  if (s->wpd) wpd_decoder_free(s->wpd);
  free(s);
}

Session* create(int threads) {
  Session* s = calloc(1, sizeof(*s));
  if (!s) return NULL;
  s->threads = threads;
  s->wpd = wpd_decoder_create();
  WPDDecoderOptions opts = WPD_DECODER_OPTIONS_INIT;
  opts.n_threads = threads;
  if (!s->wpd || wpd_decoder_set_options(s->wpd, &opts) ||
      wpd_decoder_set_output_format(s->wpd, WPD_PIX_FMT_RGBA))
    goto fail;
  return s;
fail:
  destroy(s);
  return NULL;
}


size_t encode_image(Session* s, int mode, const uint8_t* rgba, int w, int h,
                    uint8_t** out) {
  *out = NULL;
  if (mode <= 0) return 0;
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

void release_image(int mode, uint8_t* out) {
  (void)mode;
  WebPFree(out);
}

int decode_image(Session* s, int mode, const uint8_t* data, size_t n, int w,
                 int h, uint8_t* out) {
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
  return 0;
}
