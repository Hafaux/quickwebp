/* Additional lossless decoder controls, used only by the benchmark.
 * Each calling thread owns one reusable context. */
#include <stdint.h>
#include <stdlib.h>

#include "webp/decode.h"
#define WUFFS_IMPLEMENTATION
#define WUFFS_CONFIG__STATIC_FUNCTIONS
#define WUFFS_CONFIG__MODULES
#define WUFFS_CONFIG__MODULE__BASE
#define WUFFS_CONFIG__MODULE__VP8
#define WUFFS_CONFIG__MODULE__WEBP
#include "wuffs.c"

typedef struct {
  wuffs_webp__decoder* reader;
  uint8_t* scratch;
  size_t capacity;
} Workspace;

Workspace* create(int threads) {
  (void)threads;
  Workspace* ws = calloc(1, sizeof(*ws));
  if (!ws) return NULL;
  ws->reader = malloc(sizeof__wuffs_webp__decoder());
  if (!ws->reader) {
    free(ws);
    return NULL;
  }
  return ws;
}

void destroy(Workspace* ws) {
  if (!ws) return;
  free(ws->reader);
  free(ws->scratch);
  free(ws);
}

/* Equivalent to the WebPDecodeRGBAInto comparison with worker use enabled. */
static int threaded(const uint8_t* data, size_t size, int w, int h,
                    uint8_t* out) {
  WebPDecoderConfig settings;
  if (!WebPInitDecoderConfig(&settings)) return 0;
  settings.options.use_threads = 1;
  settings.output.colorspace = MODE_RGBA;
  settings.output.is_external_memory = 1;
  settings.output.u.RGBA.rgba = out;
  settings.output.u.RGBA.stride = 4 * w;
  settings.output.u.RGBA.size = (size_t)w * h * 4;
  int ok = WebPDecode(data, size, &settings) == VP8_STATUS_OK &&
           settings.output.width == w && settings.output.height == h;
  WebPFreeDecBuffer(&settings.output);
  return ok;
}

int decode_image(Workspace* ws, int mode, const uint8_t* data, size_t size,
                 int w, int h, uint8_t* out) {
  if (mode == 1) return threaded(data, size, w, h, out);
  wuffs_webp__decoder* reader = ws->reader;
  wuffs_base__io_buffer input =
      wuffs_base__ptr_u8__reader((uint8_t*)data, size, true);
  wuffs_base__image_config config;
  wuffs_base__pixel_buffer image;
  if (wuffs_webp__decoder__initialize(
          reader, sizeof__wuffs_webp__decoder(), WUFFS_VERSION,
          WUFFS_INITIALIZE__LEAVE_INTERNAL_BUFFERS_UNINITIALIZED)
          .repr)
    return 0;
  if (wuffs_webp__decoder__decode_image_config(reader, &config, &input).repr ||
      wuffs_base__pixel_config__width(&config.pixcfg) != (uint32_t)w ||
      wuffs_base__pixel_config__height(&config.pixcfg) != (uint32_t)h)
    return 0;

  size_t need = wuffs_webp__decoder__workbuf_len(reader).max_incl;
  if (need > ws->capacity || !ws->scratch) {
    uint8_t* tmp = realloc(ws->scratch, need ? need : 1);
    if (!tmp) return 0;
    ws->scratch = tmp;
    ws->capacity = need;
  }
  wuffs_base__pixel_config__set(&config.pixcfg,
                                WUFFS_BASE__PIXEL_FORMAT__RGBA_NONPREMUL,
                                WUFFS_BASE__PIXEL_SUBSAMPLING__NONE, w, h);
  wuffs_base__slice_u8 dst = wuffs_base__make_slice_u8(out, (size_t)w * h * 4);
  if (wuffs_base__pixel_buffer__set_from_slice(&image, &config.pixcfg, dst)
          .repr)
    return 0;
  wuffs_base__slice_u8 work = wuffs_base__make_slice_u8(ws->scratch, need);
  return !wuffs_webp__decoder__decode_frame(
              reader, &image, &input, WUFFS_BASE__PIXEL_BLEND__SRC, work, NULL)
              .repr;
}
