/* SPDX-License-Identifier: Apache-2.0 */
/* Build unchanged against either SDK. Exchange files between processes so
 * both libraries can keep their real sonames and exported symbols. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <webp/encode.h>
#include <webp/demux.h>
#include <webp/mux.h>

#ifdef QUICKWEBP_NATIVE
#include <webp/quickwebp.h>
#endif

#define OK(x) assert((x) == WEBP_MUX_OK)
enum { W = 26, H = 19, N = 24 };
static void pattern(uint8_t *rgba, int w, int h, int i) {
  for (int j = 0; j < w * h; j++) {
    rgba[4 * j] = j * 25 + i * 51;
    rgba[4 * j + 1] = i * 79 + j / 7;
    rgba[4 * j + 2] = 72 - j;
    rgba[4 * j + 3] = j % 8 == 0 ? 0 : j % 8 == 1 ? 255 : j * 37 + i;
  }
}
static void api_checks(void) {
  WebPMux *mux = WebPMuxNew();
  assert(mux);
  WebPData tmp, meta = {(const uint8_t *)"123", 3};
  assert(WebPMuxAssemble(mux, &tmp) == WEBP_MUX_INVALID_ARGUMENT);
  assert(WebPMuxSetCanvasSize(mux, 1, 0) == WEBP_MUX_INVALID_ARGUMENT);
  assert(WebPMuxSetChunk(mux, "ALPH", &meta, 1) == WEBP_MUX_INVALID_ARGUMENT);
  assert(WebPMuxGetChunk(mux, "VP8L", &tmp) == WEBP_MUX_INVALID_ARGUMENT);
  assert(WebPMuxDeleteFrame(mux, 0) == WEBP_MUX_NOT_FOUND);
  WebPMuxAnimParams invalid = {0, 65536};
  assert(WebPMuxSetAnimationParams(mux, &invalid) == WEBP_MUX_INVALID_ARGUMENT);
  uint8_t pixels[W * H * 4], *bytes;
  pattern(pixels, W, H, 1);
  size_t size = WebPEncodeRGBA(pixels, W, H, W * 4, 80, &bytes);
  assert(size > 38 && !memcmp(bytes + 30, "ALPH", 4));
  WebPData image = {bytes, size};
  for (size_t n = 1; n <= size; n++) {
    WebPData prefix = {bytes, n};
    WebPDemuxState state;
    WebPDemuxer *part = WebPDemuxPartial(&prefix, &state);
    assert(state == (n < 30     ? WEBP_DEMUX_PARSING_HEADER
                     : n < size ? WEBP_DEMUX_PARSED_HEADER
                                : WEBP_DEMUX_DONE));
    WebPIterator it;
    assert(!!WebPDemuxGetFrame(part, 1, &it) == (n >= 38));
    if (n >= 38) {
      assert(it.has_alpha && it.complete == (n == size) && it.fragment.bytes == bytes + 30);
      WebPDemuxReleaseIterator(&it);
    }
    WebPDemuxDelete(part);
  }
  OK(WebPMuxSetImage(mux, &image, 1));
  WebPFree(bytes);
  OK(WebPMuxSetChunk(mux, "abcd", &meta, 1));
  OK(WebPMuxAssemble(mux, &tmp));
  WebPMuxDelete(mux);
  /* Give the borrowed demuxer two unknown chunks with the same tag. */
  uint8_t *copy = malloc(tmp.size + 12);
  assert(copy);
  memcpy(copy, tmp.bytes, tmp.size);
  memcpy(copy + tmp.size, tmp.bytes + tmp.size - 12, 12);
  copy[tmp.size + 8] = 17;
  for (int j = 0; j < 4; j++) copy[4 + j] = (tmp.size + 4) >> (j * 8);
  WebPData twice = {copy, tmp.size + 12};
  WebPDataClear(&tmp);
  WebPDemuxer *d = WebPDemux(&twice);
  assert(d);
  WebPChunkIterator it;
  assert(WebPDemuxGetChunk(d, "abcd", 0, &it) && it.num_chunks == 2 && it.chunk_num == 2);
  assert(it.chunk.bytes[0] == 17);
  assert(WebPDemuxPrevChunk(&it) && it.chunk.bytes[0] == '1');
  assert(!WebPDemuxPrevChunk(&it) && WebPDemuxNextChunk(&it));
  WebPDemuxReleaseChunkIterator(&it);
  WebPDemuxDelete(d);
  WebPAnimDecoderOptions options;
  assert(WebPAnimDecoderOptionsInit(&options));
  options.color_mode = MODE_RGB;
  assert(!WebPAnimDecoderNew(&twice, &options));
  free(copy);

  WebPAnimEncoder *e = WebPAnimEncoderNew(W, H, NULL);
  WebPPicture pic;
  assert(WebPPictureInit(&pic));
  pic.width = W;
  pic.height = H;
  assert(WebPPictureImportRGBA(&pic, pixels, 4 * W));
  assert(!WebPAnimEncoderAssemble(e, &tmp) && *WebPAnimEncoderGetError(e));
  assert(WebPAnimEncoderAdd(e, &pic, 42, NULL));
  assert(!WebPAnimEncoderAdd(e, &pic, 41, NULL));
  assert(pic.error_code == VP8_ENC_ERROR_INVALID_CONFIGURATION &&
         *WebPAnimEncoderGetError(e));
  WebPAnimEncoderDelete(e);
  e = WebPAnimEncoderNew(W, H, NULL);
  assert(e);
  for (int i = 0; i <= 3; ++i)
    assert(WebPAnimEncoderAdd(e, i == 3 ? NULL : &pic, 12000000 * i, NULL));
  assert(WebPAnimEncoderAssemble(e, &tmp));
  d = WebPDemux(&tmp);
  assert(d && WebPDemuxGetI(d, WEBP_FF_FRAME_COUNT) == 3);
  WebPIterator frame;
  assert(WebPDemuxGetFrame(d, 1, &frame));
  do {
    assert(frame.duration == 12000000);
  } while (WebPDemuxNextFrame(&frame));
  WebPDemuxReleaseIterator(&frame);
  WebPDemuxDelete(d);
  WebPDataClear(&tmp);
  WebPPictureFree(&pic);
  WebPAnimEncoderDelete(e);
}

#ifdef QUICKWEBP_NATIVE
static int cancel_frame(int percent, const WebPPicture *picture) {
  (void)percent;
  (void)picture;
  return 0;
}

static void badge_frame(uint8_t *rgba, int w, int h, int i) {
  pattern(rgba, w, h, 0);
  rgba[0] = rgba[4 * (w * h - 1)] = 17 + i;
  rgba[3] = rgba[4 * w * h - 1] = 255;
  if (i >= 3) rgba[4 * (w * h / 2) + 3] = 113;
}

/* Sparse opaque edits over a detailed background, including hidden colors.
 * A partially transparent edit and a change of exact mode need replacement. */
static void sparse_frames(void) {
  enum { w = 96, h = 80, frames = 15 };
  uint8_t rgba[w * h * 4];
  WebPPicture p;
  WebPConfig c;
  WebPAnimEncoderOptions options;
  assert(WebPPictureInit(&p) && WebPConfigInit(&c) && WebPAnimEncoderOptionsInit(&options));
  p.use_argb = c.lossless = 1;
  p.width = w;
  p.height = h;
  options.kmin = 5;
  options.kmax = 6;
  WebPAnimEncoder *e = WebPAnimEncoderNew(w, h, &options);
  assert(e);
  for (int i = 0; i < frames; ++i) {
    badge_frame(rgba, w, h, i);
    c.exact = i < 5 || i >= 8;
    assert(WebPPictureImportRGBA(&p, rgba, 4 * w));
    if (i == 2) {
      p.progress_hook = cancel_frame;
      assert(!WebPAnimEncoderAdd(e, &p, 17 * i, &c));
      assert(p.error_code == VP8_ENC_ERROR_USER_ABORT);
      p.progress_hook = NULL;
    }
    WebPAuxStats stats;
    p.stats = i == 11 ? &stats : NULL;
    assert(WebPAnimEncoderAdd(e, &p, 17 * i, &c));
    if (p.stats) assert(stats.coded_size > 0);
  }
  WebPData data;
  assert(WebPAnimEncoderAdd(e, NULL, 17 * frames, NULL));
  assert(WebPAnimEncoderAssemble(e, &data));
  WebPAnimEncoderDelete(e);
  WebPPictureFree(&p);
  WebPAnimDecoder *d = WebPAnimDecoderNew(&data, NULL);
  assert(d);
  for (int i = 0; i < frames; ++i) {
    WebPIterator it;
    assert(WebPDemuxGetFrame(WebPAnimDecoderGetDemuxer(d), i + 1, &it));
    /* Exact-mode switches refresh the reference and restart the key interval.
     * Frame 3 edits alpha, frame 11 requests stats, and frame 13 reaches kmin. */
    int blend = i && i != 3 && i != 5 && i != 8 && i != 11 && i != 13;
    assert(it.blend_method == (blend ? WEBP_MUX_BLEND : WEBP_MUX_NO_BLEND));
    WebPDemuxReleaseIterator(&it);
    int t;
    uint8_t *out;
    assert(WebPAnimDecoderGetNext(d, &out, &t) && t == (i + 1) * 17);
    badge_frame(rgba, w, h, i);
    if (i >= 5 && i < 8)
      for (int j = 0; j < w * h; ++j)
        if (!rgba[4 * j + 3]) memset(rgba + 4 * j, 0, 4);
    assert(!memcmp(out, rgba, sizeof(rgba)));
  }
  WebPAnimDecoderDelete(d);
  WebPDataClear(&data);
}

/* Identical input can require a new frame when hidden RGB becomes exact.
 * Exercise a bottom-up view and a subsequent single-pixel update. */
static void restore_hidden_rgb(void) {
  enum { w = 5, h = 3, pitch = 7 };
  uint32_t pixels[h * pitch] = {0};
  WebPPicture p;
  WebPConfig c;
  assert(WebPPictureInit(&p) && WebPConfigInit(&c));
  p.width = w;
  p.height = h;
  p.use_argb = c.lossless = 1;
  p.argb = pixels + (h - 1) * pitch;
  p.argb_stride = -pitch;
  p.argb[0] = 0x00112233;
  WebPAnimEncoder *e = WebPAnimEncoderNew(w, h, NULL);
  assert(e && WebPAnimEncoderAdd(e, &p, 0, &c));
  c.exact = 1;
  assert(WebPAnimEncoderAdd(e, &p, 10, &c));
  pixels[w - 1] = 0xff012345;
  assert(WebPAnimEncoderAdd(e, &p, 20, &c));
  assert(WebPAnimEncoderAdd(e, NULL, 30, NULL));
  WebPData data;
  assert(WebPAnimEncoderAssemble(e, &data));
  WebPAnimEncoderDelete(e);
  WebPAnimDecoder *d = WebPAnimDecoderNew(&data, NULL);
  assert(d);
  for (int i = 0; i < 3; ++i) {
    uint8_t *out;
    int t;
    assert(WebPAnimDecoderGetNext(d, &out, &t) && t == (i + 1) * 10);
    uint8_t expected[4 * w * h] = {0};
    if (i) memcpy(expected, (const uint8_t[]){17, 34, 51, 0}, 4);
    if (i == 2) memcpy(expected + sizeof(expected) - 4, (const uint8_t[]){1, 35, 69, 255}, 4);
    assert(!memcmp(out, expected, sizeof(expected)));
  }
  assert(!WebPAnimDecoderHasMoreFrames(d));
  WebPAnimDecoderDelete(d);
  WebPDataClear(&data);
}

static WebPData native_encode(void) {
  qw_anim_encoder *encoder;
  assert(!qw_anim_encoder_new(W, H, 17, 0xab981234, NULL, &encoder));
  uint8_t pixels[W * H * 4];
  pattern(pixels, W, H, 1);
  for (int i = 0; i < N; i++) {
    qw_encode_options o = {i % 4 != 3, 87, 1};
    if (i % 3) {
      pixels[0] ^= 16;
      pixels[3] = 255;
      pixels[sizeof(pixels) - 3] ^= 7;
      pixels[sizeof(pixels) - 1] = 255;
    }
    assert(!qw_anim_encoder_add(encoder, pixels, 4 * W, i * 3, &o));
  }
  uint8_t *data;
  size_t n;
  assert(!qw_anim_encoder_assemble(encoder, &data, &n));
  qw_anim_encoder_free(encoder);
  return (WebPData){data, n};
}
#endif

static WebPData rectangles(void) {
  WebPMux *m = WebPMuxNew();
  WebPMuxAnimParams params = {0x98112233, 7};
  OK(WebPMuxSetAnimationParams(m, &params));
  OK(WebPMuxSetCanvasSize(m, W, H));
  uint8_t bytes[] = {1, 2, 3};
  WebPData chunk = {bytes, 3};
  OK(WebPMuxSetChunk(m, "ICCP", &chunk, 1));
  OK(WebPMuxSetChunk(m, "EXIF", &chunk, 0));
  OK(WebPMuxSetChunk(m, "XMP ", &chunk, 1));
  OK(WebPMuxSetChunk(m, "abcd", &chunk, 1));
  bytes[0] = 4;
  WebPData view;
  OK(WebPMuxGetChunk(m, "ICCP", &view));
  assert(view.bytes[0] == 1);
  OK(WebPMuxGetChunk(m, "EXIF", &view));
  assert(view.bytes[0] == 4);
  for (int i = 0; i < N; i++) {
    uint8_t pixels[W * H * 4], *enc = NULL;
    int x = i % 7 ? i % 5 * 2 : 0, y = i % 7 ? i % 4 * 2 : 0, w = W - x - i % 7,
        h = H - y - i % 5;
    pattern(pixels, w, h, i);
    size_t n = i % 3 ? WebPEncodeLosslessRGBA(pixels, w, h, 4 * w, &enc)
                     : WebPEncodeRGBA(pixels, w, h, 4 * w, 74, &enc);
    assert(n);
    WebPMuxFrameInfo f = {0};
    f.bitstream.bytes = enc;
    f.bitstream.size = n;
    f.x_offset = x + 1;
    f.y_offset = y + 1;
    f.duration = i * 13;
    f.id = WEBP_CHUNK_ANMF;
    f.dispose_method = (i % 3) == 1 ? WEBP_MUX_DISPOSE_BACKGROUND : WEBP_MUX_DISPOSE_NONE;
    f.blend_method = (i % 5) == 0 ? WEBP_MUX_NO_BLEND : WEBP_MUX_BLEND;
    OK(WebPMuxPushFrame(m, &f, 1));
    WebPFree(enc);
  }
  WebPData data;
  OK(WebPMuxAssemble(m, &data));
  WebPMuxDelete(m);
  m = WebPMuxCreate(&data, 1);
  assert(m);
  WebPDataClear(&data);
  WebPMuxFrameInfo last;
  OK(WebPMuxGetFrame(m, 0, &last));
  assert(last.duration == (N - 1) * 13);
  OK(WebPMuxDeleteFrame(m, 0));
  OK(WebPMuxPushFrame(m, &last, 0));
  OK(WebPMuxDeleteChunk(m, "XMP "));
  assert(WebPMuxGetChunk(m, "XMP ", &view) == WEBP_MUX_NOT_FOUND);
  OK(WebPMuxAssemble(m, &data));
  WebPMuxDelete(m);
  WebPDataClear(&last.bitstream);
  return data;
}
static WebPData encode(int mode) {
  WebPAnimEncoderOptions o;
  assert(WebPAnimEncoderOptionsInit(&o));
  o.anim_params.bgcolor = 0x5a705030;
  o.anim_params.loop_count = 12;
  o.allow_mixed = mode == 1;
  o.minimize_size = mode == 2;
  o.kmax = 5;
  o.kmin = 3;
  WebPAnimEncoder *e = WebPAnimEncoderNew(W, H, &o);
  assert(e);
  WebPConfig c;
  assert(WebPConfigInit(&c));
  c.exact = 1;
  c.lossless = 1;
  WebPPicture pic;
  assert(WebPPictureInit(&pic));
  pic.width = W;
  pic.height = H;
  pic.use_argb = 1;
  uint8_t pixels[W * H * 4];
  pattern(pixels, W, H, 1);
  WebPData meta = {(const uint8_t *)"hello", 5}, out;
  OK(WebPAnimEncoderSetChunk(e, "EXIF", &meta, 1));
  OK(WebPAnimEncoderGetChunk(e, "EXIF", &out));
  assert(out.size == 5);
  OK(WebPAnimEncoderDeleteChunk(e, "EXIF"));
  int t = 20;
  for (int i = 0; i < N; i++) {
    if (i != 3) {
      int j = 4 * (i * 17 % (W * H));
      pixels[j] ^= 14;
      pixels[j + 3] = i % 2 ? 0 : 255;
    }
    if (mode == 3) c.lossless = i % 2;
    assert(WebPPictureImportRGBA(&pic, pixels, 4 * W));
    assert(WebPAnimEncoderAdd(e, &pic, t, &c));
    t += 31 + i;
  }
  assert(WebPAnimEncoderAdd(e, NULL, t, NULL));
  assert(WebPAnimEncoderAssemble(e, &out));
  WebPAnimEncoderDelete(e);
  WebPPictureFree(&pic);
  return out;
}
static void inspect(const WebPData *data, FILE *out, int test_partial) {
  WebPDemuxer *d = WebPDemux(data);
  assert(d);
  int n = WebPDemuxGetI(d, WEBP_FF_FRAME_COUNT);
  assert(n >= 2);
  for (int k = 0; k <= WEBP_FF_FRAME_COUNT; k++) {
    unsigned value = WebPDemuxGetI(d, (WebPFormatFeature)k);
    if (out) fwrite(&value, sizeof(value), 1, out);
  }
  WebPIterator it;
  assert(WebPDemuxGetFrame(d, 1, &it));
  do {
    assert(it.complete);
    int fields[] = {it.frame_num, it.num_frames,   it.x_offset,          it.y_offset,
                    it.width,     it.height,       it.duration,          it.dispose_method,
                    it.has_alpha, it.blend_method, (int)it.fragment.size};
    if (out) fwrite(fields, sizeof(fields), 1, out);
  } while (WebPDemuxNextFrame(&it));
  assert(it.frame_num == n);
  while (WebPDemuxPrevFrame(&it)) {
  }
  assert(it.frame_num == 1);
  WebPDemuxReleaseIterator(&it);
  WebPChunkIterator chunk;
  if (test_partial) {
    assert(WebPDemuxGetChunk(d, "abcd", 0, &chunk) && chunk.chunk.size == 3);
    assert(!WebPDemuxNextChunk(&chunk) && !WebPDemuxPrevChunk(&chunk));
    WebPDemuxReleaseChunkIterator(&chunk);
    for (size_t k = 1; k <= data->size; k += k < 140 ? 1 : 73) {
      WebPData prefix = {data->bytes, k};
      WebPDemuxState state;
      WebPDemuxer *part = WebPDemuxPartial(&prefix, &state);
      assert(state != WEBP_DEMUX_PARSE_ERROR);
      int partial[] = {!!part, state,
                       part ? (int)WebPDemuxGetI(part, WEBP_FF_FRAME_COUNT) : 0};
      if (out) fwrite(partial, sizeof(partial), 1, out);
      WebPDemuxDelete(part);
    }
  }
  WebPDemuxDelete(d);
  WEBP_CSP_MODE modes[] = {MODE_RGBA, MODE_BGRA, MODE_rgbA, MODE_bgrA};
  for (int k = 0; k < 4; k++) {
#ifdef QUICKWEBP_NATIVE
    qw_animation *native = NULL;
    if (!k) assert(!qw_animation_open(data->bytes, data->size, NULL, &native));
#endif
    WebPAnimDecoderOptions o;
    assert(WebPAnimDecoderOptionsInit(&o));
    o.color_mode = modes[k];
    o.use_threads = k % 2;
    WebPAnimDecoder *dec = WebPAnimDecoderNew(data, &o);
    assert(dec && WebPAnimDecoderGetDemuxer(dec));
    WebPAnimInfo info;
    assert(WebPAnimDecoderGetInfo(dec, &info));
    assert(info.canvas_width == W && info.canvas_height == H);
    for (int pass = 0; pass < 2; pass++) {
      uint8_t *buf;
      int t;
      for (int i = 0; i < n; i++) {
        assert(WebPAnimDecoderHasMoreFrames(dec));
        assert(WebPAnimDecoderGetNext(dec, &buf, &t));
#ifdef QUICKWEBP_NATIVE
        if (!k) {
          const uint8_t *rgba;
          uint64_t end;
          assert(!qw_animation_next(native, &rgba, &end));
          assert(end == (unsigned)t && !memcmp(buf, rgba, 4 * W * H));
        }
#endif
        if (out) {
          fwrite(&t, sizeof(t), 1, out);
          fwrite(buf, W * H * 4, 1, out);
        }
      }
      assert(!WebPAnimDecoderHasMoreFrames(dec));
      assert(!WebPAnimDecoderGetNext(dec, &buf, &t));
      WebPAnimDecoderReset(dec);
#ifdef QUICKWEBP_NATIVE
      qw_animation_reset(native);
#endif
    }
    WebPAnimDecoderDelete(dec);
#ifdef QUICKWEBP_NATIVE
    qw_animation_free(native);
#endif
  }
}
int main(int argc, char **argv) {
  assert(!WebPNewInternal(0x0200));
  assert(WebPGetMuxVersion() == 0x010600 && WebPGetDemuxVersion() == 0x010600);
  if (argc == 1) {
    api_checks();
#ifdef QUICKWEBP_NATIVE
    sparse_frames();
    restore_hidden_rgb();
#endif
    for (int i = 0; i <= 4; i++) {
      WebPData data = i ? encode(i) : rectangles();
      inspect(&data, NULL, !i);
      WebPDataClear(&data);
    }
    return 0;
  }
  assert(argc == 4);
  int mode = atoi(argv[1]);
  if (!strcmp(argv[2], "write")) {
    WebPData data;
#ifdef QUICKWEBP_NATIVE
    if (mode == 5)
      data = native_encode();
    else
#endif
      data = mode ? encode(mode) : rectangles();
    FILE *f = fopen(argv[3], "wb");
    assert(f);
    assert(fwrite(data.bytes, 1, data.size, f) == data.size);
    fclose(f);
#ifdef QUICKWEBP_NATIVE
    if (mode == 5) {
      qw_free((void *)data.bytes);
      return 0;
    }
#endif
    WebPDataClear(&data);
  } else {
    FILE *f = fopen(argv[2], "rb");
    assert(f);
    fseek(f, 0, SEEK_END);
    size_t n = ftell(f);
    rewind(f);
    uint8_t *b = malloc(n);
    assert(b && fread(b, 1, n, f) == n);
    fclose(f);
    WebPData data = {b, n};
    f = fopen(argv[3], "wb");
    assert(f);
    inspect(&data, f, !mode);
    fclose(f);
    free(b);
  }
  return 0;
}
