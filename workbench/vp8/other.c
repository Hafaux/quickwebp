/* Independent controls for the opaque subset. Reuse video codec contexts
 * and request a complete intra frame on every call. Include full RGBA
 * conversion (the same fancy upsampler for both video decoders). */
#include <arm_neon.h>
#include <limits.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "libavcodec/avcodec.h"
#include "vpx/vp8cx.h"
#include "vpx/vp8dx.h"
#include "vpx/vpx_decoder.h"
#include "vpx/vpx_encoder.h"
#include "native/parallel.h"
#include "vp8/convert.h"
#include "vp8/read_rgba.h"

typedef struct {
  int threads, w, h, mode, encoder, decoder, dec_w, dec_h;
  vpx_codec_ctx_t enc, dec;
  AVCodecContext* ff;
  AVFrame* frame;
  AVPacket* packet;
} Other;

void* create(int threads) {
  Other* s = calloc(1, sizeof(*s));
  if (s) s->threads = threads ? threads : 8;
  return s;
}
void destroy(Other* s) {
  if (!s) return;
  if (s->encoder) vpx_codec_destroy(&s->enc);
  if (s->decoder) vpx_codec_destroy(&s->dec);
  avcodec_free_context(&s->ff);
  av_frame_free(&s->frame);
  av_packet_free(&s->packet);
  free(s);
}

static int init(Other* s, int w, int h, int mode) {
  if (s->encoder && s->w == w && s->h == h && s->mode == mode) return 1;
  if (s->encoder) {
    vpx_codec_destroy(&s->enc);
    s->encoder = 0;
  }
  vpx_codec_enc_cfg_t cfg;
  if (vpx_codec_enc_config_default(vpx_codec_vp8_cx(), &cfg, 0)) return 0;
  cfg.g_w = w;
  cfg.g_h = h;
  cfg.g_threads = s->threads;
  cfg.g_lag_in_frames = 0;
  cfg.rc_end_usage = VPX_Q;
  cfg.rc_min_quantizer = cfg.rc_max_quantizer = mode & 63;
  cfg.kf_mode = VPX_KF_DISABLED;
  if (vpx_codec_enc_init(&s->enc, vpx_codec_vp8_cx(), &cfg, 0)) return 0;
  s->encoder = 1;
  const int speed = ((mode >> 6) & 31) * (mode & (1 << 13) ? -1 : 1);
  if (vpx_codec_control(&s->enc, VP8E_SET_CPUUSED, speed) ||
      vpx_codec_control(&s->enc, VP8E_SET_TOKEN_PARTITIONS, (mode >> 11) & 3) ||
      vpx_codec_control(&s->enc, VP8E_SET_CQ_LEVEL, (unsigned)(mode & 63))) {
    vpx_codec_destroy(&s->enc);
    s->encoder = 0;
    return 0;
  }
  s->w = w;
  s->h = h;
  s->mode = mode;
  return 1;
}
static void put32(uint8_t* d, uint32_t v) {
  d[0] = v;
  d[1] = v >> 8;
  d[2] = v >> 16;
  d[3] = v >> 24;
}

size_t encode_image(Other* s, int mode, const uint8_t* rgba, int w, int h,
                    uint8_t** out) {
  *out = NULL;
  if (w < 1 || h < 1 || w > 16383 || h > 16383 || !init(s, w, h, mode)) return 0;
  size_t pixels = (size_t)w * h;
  size_t cells = (size_t)((w + 1) / 2) * ((h + 1) / 2);
  /* vpx_img_wrap initially lays out an even-sized I420 frame. Point it
   * at the tightly packed import planes before submitting the frame. */
  uint8_t* y = malloc(qw_max(6 * cells, 2 * (pixels + cells)));
  if (!y) return 0;
  uint8_t* u = y + pixels;
  uint8_t* v = u + cells;
  int ok = !qw_import(rgba, (size_t)4 * w, w, h, s->threads, y, u, v, v + cells);
  vpx_image_t img;
  if (ok) ok = vpx_img_wrap(&img, VPX_IMG_FMT_I420, w, h, 1, y) != NULL;
  if (ok) {
    img.planes[0] = y;
    img.planes[1] = u;
    img.planes[2] = v;
    img.stride[0] = w;
    img.stride[1] = img.stride[2] = (w + 1) / 2;
    ok = !vpx_codec_encode(&s->enc, &img, 0, 1, VPX_EFLAG_FORCE_KF,
                           VPX_DL_REALTIME);
  }
  free(y);
  if (!ok) return 0;
  vpx_codec_iter_t it = NULL;
  const vpx_codec_cx_pkt_t* pkt;
  while ((pkt = vpx_codec_get_cx_data(&s->enc, &it)) != NULL) {
    if (pkt->kind != VPX_CODEC_CX_FRAME_PKT) continue;
    if (!(pkt->data.frame.flags & VPX_FRAME_IS_KEY)) return 0;
    size_t n = pkt->data.frame.sz, len = 20 + n + (n & 1);
    uint8_t* p = malloc(len);
    if (!p) return 0;
    memcpy(p, "RIFF", 4);
    put32(p + 4, len - 8);
    memcpy(p + 8, "WEBPVP8 ", 8);
    put32(p + 16, n);
    memcpy(p + 20, pkt->data.frame.buf, n);
    if (n & 1) p[20 + n] = 0;
    *out = p;
    return len;
  }
  return 0;
}
void release_image(int mode, uint8_t* data) {
  (void)mode;
  free(data);
}

typedef struct {
  const uint8_t *y, *u, *v;
  uint8_t* dst;
  int ys, us, w, h, jobs;
} Rows;

static void convert_rows(void* context, size_t k) {
  const Rows* r = context;
  const int first = (r->h / 2 + 1) * k / r->jobs;
  const int end = (r->h / 2 + 1) * (k + 1) / r->jobs;
  for (int i = first; i < end; ++i) {
    int row = qw_max(0, 2 * i - 1), both = i && row + 1 < r->h;
    int a = qw_max(0, i - 1), b = qw_min((r->h - 1) / 2, i);
    row_pair(r->y + row * r->ys, r->ys, r->u + a * r->us, r->v + a * r->us,
             (b - a) * r->us, r->dst + 4 * r->w * row, 4 * r->w, r->w, both, NULL);
  }
}

static int to_rgba(const uint8_t* y, const uint8_t* u, const uint8_t* v,
                   int ys, int us, int vs, uint8_t* dst, int w, int h,
                   int threads) {
  int jobs = qw_min((h + 1) / 2, qw_workers(threads, w * h, 32768));
  int padded = (w + 15) & ~15;
  uint8_t* copy = NULL;
  Rows r = {y, u, v, dst, ys, us, w, h, jobs};
  if (ys < padded || us < padded / 2 || us != vs) {
    /* The vector upsampler loads complete 16-pixel groups. Make the
     * final group readable if this decoder supplies unpadded planes. */
    int half = padded / 2, chroma = half * ((h + 1) / 2);
    copy = calloc(1, (size_t)padded * h + 2 * chroma);
    if (!copy) return 0;
    uint8_t* a = copy + padded * h;
    uint8_t* b = a + chroma;
    for (int j = 0; j < h; ++j) memcpy(copy + j * padded, y + j * ys, w);
    for (int j = 0; 2 * j < h; ++j) {
      memcpy(a + j * half, u + j * us, (w + 1) / 2);
      memcpy(b + j * half, v + j * vs, (w + 1) / 2);
    }
    r = (Rows){copy, a, b, dst, padded, half, w, h, jobs};
  }
  qw_parallel(jobs, &r, convert_rows);
  free(copy);
  return 1;
}

int decode_image(Other* s, int mode, const uint8_t* data, size_t n, int w,
                 int h, uint8_t* dst) {
  if (w < 1 || h < 1 || w > 16383 || h > 16383) return 0;
  if (n < 30 || n > INT_MAX || memcmp(data + 12, "VP8 ", 4)) return 0;
  uint32_t len;
  memcpy(&len, data + 16, 4);
  if (len > n - 20) return 0;
  if (mode == 0) {
    if (s->decoder && (w != s->dec_w || h != s->dec_h)) {
      vpx_codec_destroy(&s->dec);
      s->decoder = 0;
    }
    if (!s->decoder) {
      vpx_codec_dec_cfg_t cfg = {.w = w, .h = h, .threads = s->threads};
      if (vpx_codec_dec_init(&s->dec, vpx_codec_vp8_dx(), &cfg, 0)) return 0;
      s->decoder = 1;
      s->dec_w = w;
      s->dec_h = h;
    }
    if (vpx_codec_decode(&s->dec, data + 20, len, NULL, 0)) return 0;
    vpx_codec_iter_t it = NULL;
    vpx_image_t* im = vpx_codec_get_frame(&s->dec, &it);
    if (!im || im->d_w != (unsigned)w || im->d_h != (unsigned)h) return 0;
    return to_rgba(im->planes[0], im->planes[1], im->planes[2], im->stride[0],
            im->stride[1], im->stride[2], dst, w, h, s->threads);
  }
  if (!s->ff) {
    const AVCodec* codec =
        avcodec_find_decoder(mode == 1 ? AV_CODEC_ID_VP8 : AV_CODEC_ID_WEBP);
    if (!codec) return 0;
    s->ff = avcodec_alloc_context3(codec);
    s->frame = av_frame_alloc();
    s->packet = av_packet_alloc();
    if (!s->ff || !s->frame || !s->packet) return 0;
    s->ff->thread_count = s->threads;
    s->ff->thread_type = FF_THREAD_SLICE;
    if (avcodec_open2(s->ff, codec, NULL) < 0) return 0;
  }
  AVPacket* pkt = s->packet;
  AVFrame* im = s->frame;
  int size = mode == 1 ? (int)len : (int)n;
  if (av_new_packet(pkt, size) < 0) return 0;
  memcpy(pkt->data, data + (mode == 1 ? 20 : 0), size);
  int ok = avcodec_send_packet(s->ff, pkt) >= 0 &&
           avcodec_receive_frame(s->ff, im) >= 0;
  av_packet_unref(pkt);
  if (!ok || im->width != w || im->height != h ||
      im->format != AV_PIX_FMT_YUV420P)
    return 0;
  ok = to_rgba(im->data[0], im->data[1], im->data[2], im->linesize[0],
          im->linesize[1], im->linesize[2], dst, w, h, s->threads);
  av_frame_unref(im);
  return ok;
}
