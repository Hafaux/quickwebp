/* SPDX-License-Identifier: Apache-2.0 */
#include "webp/demux.h"
#include "core/compose.h"

struct WebPDemuxer {
  QwIndex index;
};
int WebPGetDemuxVersion(void) {
  return 0x010600;
}
void WebPDemuxDelete(WebPDemuxer *d) {
  if (d) {
    qw_index_clear(&d->index);
    free(d);
  }
}
WebPDemuxer *WebPDemuxInternal(const WebPData *data, int partial, WebPDemuxState *state,
                               int abi) {
  if (state) *state = WEBP_DEMUX_PARSE_ERROR;
  if (WEBP_ABI_IS_INCOMPATIBLE(abi, WEBP_DEMUX_ABI_VERSION) || !data || !data->bytes ||
      !data->size)
    return NULL;
  if (data->size < 20) {
    if (state && partial) *state = WEBP_DEMUX_PARSING_HEADER;
    return NULL;
  }
  WebPDemuxer *d = calloc(1, sizeof(*d));
  if (!d) return NULL;
  if (qw_read_index(&d->index, data->bytes, data->size, INT32_MAX, partial, 0)) {
    WebPDemuxDelete(d);
    return NULL;
  }
  if (state) *state = (WebPDemuxState)d->index.state;
  return d;
}
uint32_t WebPDemuxGetI(const WebPDemuxer *d, WebPFormatFeature feature) {
  if (!d) return 0;
  const qw_anim_info *a = &d->index.info;
  switch (feature) {
    case WEBP_FF_FORMAT_FLAGS:
      return d->index.flags;
    case WEBP_FF_CANVAS_WIDTH:
      return a->width;
    case WEBP_FF_CANVAS_HEIGHT:
      return a->height;
    case WEBP_FF_LOOP_COUNT:
      return a->loop_count;
    case WEBP_FF_BACKGROUND_COLOR:
      return a->bgcolor;
    case WEBP_FF_FRAME_COUNT:
      return (uint32_t)a->frame_count;
    default:
      return 0;
  }
}
int WebPDemuxGetFrame(const WebPDemuxer *d, int n, WebPIterator *it) {
  if (!d || !it || n < 0) return 0;
  int count = (int)d->index.info.frame_count;
  if (!n) n = count;
  if (!n || n > count) return 0;
  const qw_anim_frame *f = d->index.frames + n - 1;
  if (!f->width && !f->has_alpha) return 0;
  *it = (WebPIterator){.frame_num = n,
                       .num_frames = count,
                       .x_offset = f->x,
                       .y_offset = f->y,
                       .width = f->width,
                       .height = f->height,
                       .duration = f->duration_ms,
                       .dispose_method = (WebPMuxAnimDispose)f->dispose,
                       .complete = !d->index.partial,
                       .fragment = {f->fragment, f->size},
                       .has_alpha = f->has_alpha,
                       .blend_method = (WebPMuxAnimBlend)f->replace,
                       .private_ = (void *)d};
  return 1;
}
int WebPDemuxNextFrame(WebPIterator *it) {
  return it && it->frame_num < it->num_frames &&
         WebPDemuxGetFrame(it->private_, it->frame_num + 1, it);
}
int WebPDemuxPrevFrame(WebPIterator *it) {
  return it && it->frame_num > 1 && WebPDemuxGetFrame(it->private_, it->frame_num - 1, it);
}
void WebPDemuxReleaseIterator(WebPIterator *it) {
  if (it) it->private_ = NULL;
}
int WebPDemuxGetChunk(const WebPDemuxer *d, const char tag[4], int n, WebPChunkIterator *it) {
  if (!d || !tag || n < 0 || !it) return 0;
  int count = 0;
  const QwChunk *selected = NULL;
  for (size_t i = 0; i < d->index.count; i++) {
    const QwChunk *c = d->index.chunks + i;
    if (qw_tag(c->tag, tag)) {
      count++;
      if (n == count || !n) selected = c;
    }
  }
  if (!selected) return 0;
  *it = (WebPChunkIterator){.chunk_num = n ? n : count,
                            .num_chunks = count,
                            .chunk = {selected->tag + 8, selected->size},
                            .private_ = (void *)d};
  return 1;
}
static int move_chunk(WebPChunkIterator *it, int delta) {
  if (!it || !it->private_ || !it->chunk.bytes ||
      (delta < 0 ? it->chunk_num <= 1 : it->chunk_num >= it->num_chunks))
    return 0;
  return WebPDemuxGetChunk(it->private_, (const char *)it->chunk.bytes - 8,
                           it->chunk_num + delta, it);
}
int WebPDemuxNextChunk(WebPChunkIterator *it) {
  return move_chunk(it, 1);
}
int WebPDemuxPrevChunk(WebPChunkIterator *it) {
  return move_chunk(it, -1);
}
void WebPDemuxReleaseChunkIterator(WebPChunkIterator *it) {
  if (it) it->private_ = NULL;
}

struct WebPAnimDecoder {
  WebPDemuxer *demux;
  WebPAnimDecoderOptions options;
  uint8_t *canvas, *scratch;
  size_t next;
  int time;
};
int WebPAnimDecoderOptionsInitInternal(WebPAnimDecoderOptions *o, int abi) {
  if (!o || WEBP_ABI_IS_INCOMPATIBLE(abi, WEBP_DEMUX_ABI_VERSION)) return 0;
  *o = (WebPAnimDecoderOptions){.color_mode = MODE_RGBA};
  return 1;
}
void WebPAnimDecoderDelete(WebPAnimDecoder *d) {
  if (d) {
    WebPDemuxDelete(d->demux);
    free(d->canvas);
    free(d->scratch);
    free(d);
  }
}
WebPAnimDecoder *WebPAnimDecoderNewInternal(const WebPData *data,
                                            const WebPAnimDecoderOptions *o, int abi) {
  WebPAnimDecoderOptions opt;
  if (!WebPAnimDecoderOptionsInitInternal(&opt, abi)) return NULL;
  if (o) opt = *o;
  if (opt.color_mode != MODE_RGBA && opt.color_mode != MODE_BGRA &&
      opt.color_mode != MODE_rgbA && opt.color_mode != MODE_bgrA)
    return NULL;
  WebPAnimDecoder *d = calloc(1, sizeof(*d));
  if (!d) return NULL;
  d->options = opt;
  d->demux = WebPDemux(data);
  if (!d->demux) goto fail;
  const qw_anim_info *a = &d->demux->index.info;
  size_t pixels = (size_t)a->width * a->height;
  if (pixels > QW_DEFAULT_MAX_PIXELS || a->duration_ms > INT32_MAX) goto fail;
  size_t scratch = 0;
  for (size_t n = 0; n < a->frame_count; n++) {
    const qw_anim_frame *f = d->demux->index.frames + n;
    size_t bytes = 4u * f->width * f->height;
    if (bytes > scratch && qw_needs_blend(f, n)) scratch = bytes;
  }
  d->canvas = malloc(4 * pixels);
  if (scratch) d->scratch = malloc(scratch);
  if (d->canvas && (!scratch || d->scratch)) return d;
fail:
  WebPAnimDecoderDelete(d);
  return NULL;
}
int WebPAnimDecoderGetInfo(const WebPAnimDecoder *d, WebPAnimInfo *info) {
  if (!d || !info) return 0;
  const qw_anim_info *a = &d->demux->index.info;
  *info = (WebPAnimInfo){.canvas_width = a->width,
                         .canvas_height = a->height,
                         .loop_count = a->loop_count,
                         .bgcolor = a->bgcolor,
                         .frame_count = (uint32_t)a->frame_count};
  return 1;
}
int WebPAnimDecoderHasMoreFrames(const WebPAnimDecoder *d) {
  return d && d->next < d->demux->index.info.frame_count;
}
int WebPAnimDecoderGetNext(WebPAnimDecoder *d, uint8_t **buf, int *timestamp) {
  if (!WebPAnimDecoderHasMoreFrames(d) || !buf || !timestamp) return 0;
  const qw_anim_frame *f = d->demux->index.frames + d->next;
  const qw_anim_info *a = &d->demux->index.info;
  WebPDecoderConfig config;
  if (!WebPInitDecoderConfig(&config)) return 0;
  config.options.use_threads = d->options.use_threads;
  config.output.colorspace = d->options.color_mode;
  config.output.is_external_memory = 1;
  int pitch;
  uint8_t *dst = qw_frame_target(d->canvas, d->scratch, a, f, d->next, &pitch);
  config.output.u.RGBA =
      (WebPRGBABuffer){dst, pitch, (size_t)pitch * (f->height - 1) + 4u * f->width};
  VP8StatusCode s = WebPDecode(f->fragment, f->size, &config);
  WebPFreeDecBuffer(&config.output);
  if (s != VP8_STATUS_OK) return 0;
  if (dst == d->scratch)
    qw_blend(d->canvas, a->width, f, dst, WebPIsPremultipliedMode(d->options.color_mode));
  d->time += f->duration_ms;
  d->next++;
  *buf = d->canvas;
  *timestamp = d->time;
  return 1;
}
void WebPAnimDecoderReset(WebPAnimDecoder *d) {
  if (d) {
    d->time = 0;
    d->next = 0;
  }
}
const WebPDemuxer *WebPAnimDecoderGetDemuxer(const WebPAnimDecoder *d) {
  return d ? d->demux : NULL;
}
