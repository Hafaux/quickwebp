/* SPDX-License-Identifier: Apache-2.0 */
#include "animation/mux.h"
#include "webp/encode.h"
#include <stdio.h>
#include <limits.h>

struct WebPAnimEncoder {
  WebPMux *mux;
  WebPAnimEncoderOptions options;
  uint32_t *previous;
  int start, last, finished, lossless;
  size_t added, since_key, bytes;
  const char *error;
};

int WebPAnimEncoderOptionsInitInternal(WebPAnimEncoderOptions *o, int abi) {
  if (!o || WEBP_ABI_IS_INCOMPATIBLE(abi, WEBP_MUX_ABI_VERSION)) return 0;
  *o = (WebPAnimEncoderOptions){
      .anim_params = {UINT32_MAX, 0}, .kmin = INT_MAX - 1, .kmax = INT_MAX};
  return 1;
}
void WebPAnimEncoderDelete(WebPAnimEncoder *e) {
  if (e) {
    WebPMuxDelete(e->mux);
    free(e->previous);
    free(e);
  }
}
WebPAnimEncoder *WebPAnimEncoderNewInternal(int w, int h,
                                            const WebPAnimEncoderOptions *options, int abi) {
  WebPAnimEncoderOptions o;
  if (!WebPAnimEncoderOptionsInitInternal(&o, abi) || w <= 0 || h <= 0 ||
      w > QW_MAX_DIMENSION || h > QW_MAX_DIMENSION)
    return NULL;
  if (options) o = *options;
  if (o.minimize_size || o.kmax <= 0) o.kmax = INT_MAX;
  if (o.kmin >= o.kmax) o.kmin = o.kmax - 1;
  if (o.kmin < o.kmax / 2) o.kmin = o.kmax / 2;
  WebPAnimEncoder *e = calloc(1, sizeof(*e));
  if (!e) return NULL;
  e->options = o;
  e->error = "";
  e->mux = WebPMuxNew();
  if (!e->mux || WebPMuxSetCanvasSize(e->mux, w, h) != WEBP_MUX_OK) {
    WebPAnimEncoderDelete(e);
    return NULL;
  }
  return e;
}
const char *WebPAnimEncoderGetError(WebPAnimEncoder *e) {
  return e ? e->error : NULL;
}
static int fail(WebPAnimEncoder *e, WebPPicture *p, WebPEncodingError code,
                const char *message) {
  if (p) p->error_code = code;
  if (e) e->error = message;
  return 0;
}
static WebPEncodingError compress_rect(WebPPicture *p, const WebPConfig *config,
                                       qw_anim_frame r, WebPMemoryWriter *writer) {
  WebPPicture view;
  if (!WebPPictureView(p, r.x, r.y, r.width, r.height, &view))
    return VP8_ENC_ERROR_BAD_DIMENSION;
  view.writer = WebPMemoryWrite;
  view.custom_ptr = writer;
  WebPConfig c = *config;
  c.show_compressed = 0;
  WebPEncodingError status = WebPEncode(&c, &view) ? VP8_ENC_OK : view.error_code;
  /* The view borrows ARGB, but lossy encoding can allocate its own YUV planes. */
  WebPPictureFree(&view);
  return status;
}
/* In a sparse rectangle, unchanged pixels can be represented by transparent
 * black if every changed pixel is opaque. Compare both encodings. */
static void try_blend(WebPAnimEncoder *e, WebPPicture *p, const WebPConfig *config,
                      qw_anim_frame *r, WebPMemoryWriter *best) {
  WebPPicture patch;
  if (!WebPPictureInit(&patch)) return;
  patch.width = r->width;
  patch.height = r->height;
  patch.use_argb = 1;
  if (!WebPPictureAlloc(&patch)) return;
  const uint32_t *src = p->argb + (ptrdiff_t)r->y * p->argb_stride + r->x;
  const uint32_t *prev = e->previous + r->y * p->width + r->x;
  if (!qw_blend_patch((const uint8_t *)src, 4u * p->argb_stride, (const uint8_t *)prev,
                      4u * p->width, r->width, r->height, (uint8_t *)patch.argb))
    goto done;
  WebPMemoryWriter alternate;
  WebPMemoryWriterInit(&alternate);
  qw_anim_frame local = {.width = r->width, .height = r->height};
  if (compress_rect(&patch, config, local, &alternate) == VP8_ENC_OK &&
      alternate.size < best->size) {
    WebPMemoryWriterClear(best);
    *best = alternate;
    r->replace = 0;
  } else
    WebPMemoryWriterClear(&alternate);
done:
  WebPPictureFree(&patch);
}

/* Equal frames share an ANMF until its 24-bit duration would overflow.
 * Continue displaying the canvas with a transparent source-over pixel. */
static int hold(WebPAnimEncoder *e, int ms) {
  const uint8_t clear[4] = {0};
  uint8_t *bytes = NULL;
  size_t n = WebPEncodeLosslessRGBA(clear, 1, 1, 4, &bytes);
  if (!n) return 0;
  WebPMuxFrameInfo f = {.bitstream = {bytes, n},
                        .id = WEBP_CHUNK_ANMF,
                        .duration = ms,
                        .blend_method = WEBP_MUX_BLEND};
  WebPMuxError status = WebPMuxPushFrame(e->mux, &f, 1);
  WebPFree(bytes);
  return status == WEBP_MUX_OK;
}

static int extend(WebPAnimEncoder *e, int elapsed) {
  size_t n = e->mux->file.info.frame_count;
  if (!n) return 1;
  int *duration = &e->mux->file.frames[n - 1].duration_ms;
  if (*duration > 0xffffff - elapsed) return hold(e, elapsed);
  *duration += elapsed;
  return 1;
}

int WebPAnimEncoderAdd(WebPAnimEncoder *e, WebPPicture *p, int timestamp,
                       const WebPConfig *config) {
  if (!e) return fail(e, p, VP8_ENC_ERROR_NULL_PARAMETER, "Missing encoder");
  e->error = "";
  unsigned elapsed = e->added ? (unsigned)timestamp - (unsigned)e->last : 0;
  if (elapsed > 0xffffff)
    return fail(e, p, VP8_ENC_ERROR_INVALID_CONFIGURATION,
                "Invalid frame timestamp or duration");
  WebPMux *m = e->mux;
  size_t n = m->file.info.frame_count;
  if (!p) {
    if (!extend(e, (int)elapsed))
      return fail(e, NULL, VP8_ENC_ERROR_OUT_OF_MEMORY, "Cannot extend last frame");
    e->last = timestamp;
    e->finished = 1;
    return 1;
  }
  p->error_code = VP8_ENC_OK;
  if (p->width != m->width || p->height != m->height)
    return fail(e, p, VP8_ENC_ERROR_BAD_DIMENSION, "Frame and canvas dimensions differ");
  WebPConfig c;
  if (config)
    c = *config;
  else {
    if (!WebPConfigInit(&c)) return 0;
    c.lossless = 1;
  }
  if (!WebPValidateConfig(&c))
    return fail(e, p, VP8_ENC_ERROR_INVALID_CONFIGURATION, "Invalid WebP configuration");
  if (!p->use_argb && !WebPPictureYUVAToARGB(p))
    return fail(e, p, p->error_code, "Cannot convert YUV frame");
  if (p->argb_stride > -p->width && p->argb_stride < p->width && p->argb)
    return fail(e, p, VP8_ENC_ERROR_BAD_DIMENSION, "Invalid frame stride");
  if (!p->argb) return fail(e, p, VP8_ENC_ERROR_NULL_PARAMETER, "Missing pixels");
  const int w = p->width, h = p->height;
  if (!e->previous) e->previous = malloc(4u * w * h);
  if (!e->previous)
    return fail(e, p, VP8_ENC_ERROR_OUT_OF_MEMORY, "Cannot allocate reference frame");
  int key = !n || e->since_key + 1 >= (size_t)e->options.kmax ||
            (!e->lossless && c.lossless && !e->options.allow_mixed) || p->argb_stride < 0;
  qw_anim_frame r = qw_difference((const uint8_t *)p->argb, (size_t)p->argb_stride * 4,
                                  key ? NULL : (const uint8_t *)e->previous, w, h);
  if (!r.width) {
    if (!extend(e, (int)elapsed))
      return fail(e, p, VP8_ENC_ERROR_OUT_OF_MEMORY, "Cannot extend last frame");
    e->last = timestamp;
    e->added++;
    e->finished = 0;
    return 1;
  }
  if (!key && e->since_key + 1 >= (size_t)e->options.kmin &&
      r.width * r.height >= (w * h / 8) * 7) {
    r = (qw_anim_frame){.width = w, .height = h, .replace = 1};
    key = 1;
  }
  WebPMemoryWriter best;
  WebPMemoryWriterInit(&best);
  WebPEncodingError code = compress_rect(p, &c, r, &best);
  if (code != VP8_ENC_OK) {
    WebPMemoryWriterClear(&best);
    return fail(e, p, code, "Cannot encode frame");
  }
  if (e->options.allow_mixed) {
    WebPMemoryWriter other;
    WebPMemoryWriterInit(&other);
    WebPConfig alt = c;
    alt.lossless = !c.lossless;
    if (compress_rect(p, &alt, r, &other) == VP8_ENC_OK && other.size < best.size) {
      WebPMemoryWriterClear(&best);
      best = other;
      c = alt;
    } else
      WebPMemoryWriterClear(&other);
  }
  if (!key && e->options.minimize_size) try_blend(e, p, &c, &r, &best);
  if (best.size > UINT32_MAX - e->bytes) {
    WebPMemoryWriterClear(&best);
    return fail(e, p, VP8_ENC_ERROR_FILE_TOO_BIG, "File exceeds RIFF limit");
  }
  WebPMuxFrameInfo f = {.bitstream = {best.mem, best.size},
                        .x_offset = r.x,
                        .y_offset = r.y,
                        .id = WEBP_CHUNK_ANMF,
                        .blend_method = r.replace ? WEBP_MUX_NO_BLEND : WEBP_MUX_BLEND};
  int previous_ms = n ? m->file.frames[n - 1].duration_ms : 0;
  WebPMuxError status =
      extend(e, (int)elapsed) ? WebPMuxPushFrame(m, &f, 1) : WEBP_MUX_MEMORY_ERROR;
  WebPMemoryWriterClear(&best);
  if (status != WEBP_MUX_OK) {
    if (m->file.info.frame_count > n) {
      WebPMuxError removed = WebPMuxDeleteFrame(m, 0);
      (void)removed;
    }
    if (n) m->file.frames[n - 1].duration_ms = previous_ms;
    return fail(e, p,
                status == WEBP_MUX_MEMORY_ERROR ? VP8_ENC_ERROR_OUT_OF_MEMORY
                                                : VP8_ENC_ERROR_BAD_WRITE,
                "Cannot store frame");
  }
  if (!n) e->start = timestamp;
  for (int y = 0; y < h; y++)
    memcpy(e->previous + y * w, p->argb + (ptrdiff_t)y * p->argb_stride, 4u * w);
  e->added++;
  e->last = timestamp;
  e->since_key = key ? 0 : e->since_key + 1;
  e->lossless = c.lossless;
  e->finished = 0;
  e->bytes += f.bitstream.size;
  if (e->options.verbose)
    fprintf(stderr, "Frame %zu at %d ms: %dx%d+%d+%d, %zu bytes\n", n + 1, timestamp, r.width,
            r.height, r.x, r.y, f.bitstream.size);
  return 1;
}
int WebPAnimEncoderAssemble(WebPAnimEncoder *e, WebPData *out) {
  if (!e || !out) return 0;
  e->error = "";
  WebPDataInit(out);
  size_t n = e->mux->file.info.frame_count;
  if (!n) return fail(e, NULL, VP8_ENC_ERROR_BAD_WRITE, "No frames to assemble");
  int duration = e->mux->file.frames[n - 1].duration_ms;
  if (!e->finished && e->added > 1) {
    size_t average = ((unsigned)e->last - (unsigned)e->start) / (e->added - 1);
    if (!extend(e, (int)average))
      return fail(e, NULL, VP8_ENC_ERROR_OUT_OF_MEMORY, "Cannot estimate final duration");
  }
  WebPMuxError s = WebPMuxSetAnimationParams(e->mux, &e->options.anim_params);
  if (s == WEBP_MUX_OK) s = WebPMuxAssemble(e->mux, out);
  if (e->mux->file.info.frame_count > n) {
    WebPMuxError removed = WebPMuxDeleteFrame(e->mux, 0);
    (void)removed;
  }
  e->mux->file.frames[n - 1].duration_ms = duration;
  /* Assembly may have simplified a lone full frame to a still. */
  e->mux->file.info.animated = 1;
  e->mux->file.frames[0].replace = 1;
  if (s != WEBP_MUX_OK)
    return fail(e, NULL, VP8_ENC_ERROR_BAD_WRITE, "Cannot assemble animation");
  return 1;
}
WebPMuxError WebPAnimEncoderSetChunk(WebPAnimEncoder *e, const char tag[4], const WebPData *d,
                                     int copy) {
  return WebPMuxSetChunk(e ? e->mux : NULL, tag, d, copy);
}
WebPMuxError WebPAnimEncoderGetChunk(const WebPAnimEncoder *e, const char tag[4],
                                     WebPData *d) {
  return WebPMuxGetChunk(e ? e->mux : NULL, tag, d);
}
WebPMuxError WebPAnimEncoderDeleteChunk(WebPAnimEncoder *e, const char tag[4]) {
  return WebPMuxDeleteChunk(e ? e->mux : NULL, tag);
}
