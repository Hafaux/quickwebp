/* SPDX-License-Identifier: Apache-2.0 */
/* Exercise bounded playback, reassembly and partial indexing independently. */
#include <webp/demux.h>
#include <webp/mux.h>
#include <webp/quickwebp.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  if (size > (1u << 20)) return 0;
  const WebPData file = {data, size};
  WebPDemuxState state;
  WebPDemuxer *d = WebPDemuxPartial(&file, &state);
  if (d) {
    WebPIterator it;
    if (WebPDemuxGetFrame(d, 0, &it)) WebPDemuxReleaseIterator(&it);
    WebPDemuxDelete(d);
  }
  WebPMux *m = WebPMuxCreate(&file, size & 1);
  if (m) {
    WebPData out;
    if (WebPMuxAssemble(m, &out) == WEBP_MUX_OK) {
      WebPDemuxDelete(WebPDemux(&out));
      WebPDataClear(&out);
    }
    WebPMuxDelete(m);
  }
  const qw_anim_limits limits = {1 << 16, 1 << 20, 1 << 24, 64, 1 << 18};
  qw_animation *a;
  if (!qw_animation_open(data, size, &limits, &a)) {
    const uint8_t *rgba;
    qw_animation_set_threads(a, 1);
    for (size_t i = 0; i < qw_animation_info(a)->frame_count; i++) {
      if (qw_animation_next(a, &rgba, NULL)) break;
    }
    qw_animation_free(a);
    WebPAnimDecoder *decoder = WebPAnimDecoderNew(&file, NULL);
    uint8_t *pixels;
    int time;
    while (WebPAnimDecoderHasMoreFrames(decoder) &&
           WebPAnimDecoderGetNext(decoder, &pixels, &time)) {}
    WebPAnimDecoderDelete(decoder);
  }
  return 0;
}
