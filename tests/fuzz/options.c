/* SPDX-License-Identifier: Apache-2.0 */
/* Decodes one file through the libwebp-compatible interface with options taken
 * from the first twelve bytes: output mode, crop, scale, flip, dithering,
 * threads, external memory with odd strides, and incremental chunk sizes for
 * WebPIAppend or WebPIUpdate. Every path checks that memory outside a caller's
 * buffer is untouched, reported rows only grow, and incremental output matches
 * the one-call output. The remaining bytes are the file.
 *
 * tests/native/malformed.c runs this on damaged files. With -DQUICKWEBP_FUZZ=ON
 * the CMake target fuzz_options makes it a libFuzzer target. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <webp/decode.h>

#include "options.h"

#ifdef QUICKWEBP_FUZZ_ENTRY
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  return QuickWebPOptionsFuzz(data, size);
}
#endif

#define REQUIRE(ok)                                          \
  do {                                                       \
    if (!(ok)) {                                             \
      fprintf(stderr, "options.c:%d: %s\n", __LINE__, #ok);  \
      abort();                                               \
    }                                                        \
  } while (0)

enum { HEADER = QUICKWEBP_OPTIONS_HEADER };
enum { MOST_PIXELS = 1 << 19, GUARD = 32 };

typedef struct {
  WEBP_CSP_MODE mode;
  int flip, threads, bypass, no_fancy;
  int use_crop, crop_left, crop_top, crop_width, crop_height;
  int use_scale, scaled_width, scaled_height;
  int dithering, alpha_dithering;
  int external, negative, update;
  int stride_seed, chunk_seed;
} Plan;

static int bytes_per_pixel(WEBP_CSP_MODE mode) {
  switch (mode) {
    case MODE_RGB:
    case MODE_BGR: return 3;
    case MODE_RGBA_4444:
    case MODE_rgbA_4444:
    case MODE_RGB_565: return 2;
    case MODE_YUV:
    case MODE_YUVA: return 1;
    default: return 4;
  }
}

static uint8_t mark(size_t at) { return (uint8_t)(0x6d ^ (at * 131u)); }

/* A plane of caller-owned output with odd strides and guard bytes. Only the
 * pixel bytes of each row are allowed to change. */
typedef struct {
  uint8_t *block;
  uint8_t *base;
  size_t alloc, logical;
  int stride, row_bytes, rows, pad;
} PlaneBuf;

static void fill_marks(uint8_t *p, size_t at, size_t n) {
  for (size_t i = 0; i < n; ++i) p[i] = mark(at + i);
}

static int plane_prepare(PlaneBuf *b, int row_bytes, int rows, int pad, int negative) {
  memset(b, 0, sizeof(*b));
  if (row_bytes < 1 || rows < 1 || pad < 1 || row_bytes > INT32_MAX - pad) return 0;
  b->row_bytes = row_bytes;
  b->rows = rows;
  b->pad = pad;
  b->stride = row_bytes + pad;
  const uint64_t span = (uint64_t)(rows - 1) * (uint64_t)b->stride + (uint64_t)row_bytes;
  if (span > ((size_t)1 << 26) - 2 * GUARD) return 0;
  b->logical = (size_t)span;
  b->alloc = b->logical + 2 * GUARD;
  b->block = malloc(b->alloc);
  if (!b->block) return 0;
  uint8_t *low = b->block + GUARD;
  b->base = negative ? low + (size_t)(rows - 1) * (size_t)b->stride : low;
  if (negative) b->stride = -b->stride;
  fill_marks(b->block, 0, GUARD);
  fill_marks(b->block + GUARD + b->logical, GUARD + b->logical, GUARD);
  for (int y = 0; y + 1 < rows; ++y) {
    const size_t at = GUARD + (size_t)y * (size_t)(b->stride < 0 ? -b->stride : b->stride);
    fill_marks(b->block + at + row_bytes, at + row_bytes, (size_t)pad);
  }
  return 1;
}

static int plane_check(const PlaneBuf *b) {
  for (size_t i = 0; i < GUARD; ++i)
    if (b->block[i] != mark(i)) return 0;
  for (size_t i = 0; i < GUARD; ++i)
    if (b->block[GUARD + b->logical + i] != mark(GUARD + b->logical + i)) return 0;
  const size_t step = (size_t)(b->stride < 0 ? -b->stride : b->stride);
  for (int y = 0; y + 1 < b->rows; ++y) {
    const size_t at = GUARD + (size_t)y * step + (size_t)b->row_bytes;
    for (int i = 0; i < b->pad; ++i)
      if (b->block[at + (size_t)i] != mark(at + (size_t)i)) return 0;
  }
  return 1;
}

static void plane_free(PlaneBuf *b) {
  free(b->block);
  memset(b, 0, sizeof(*b));
}

typedef struct {
  PlaneBuf plane[4];
  int count;
} OutBuf;

static void outbuf_free(OutBuf *b) {
  for (int i = 0; i < b->count; ++i) plane_free(&b->plane[i]);
  b->count = 0;
}

/* Fills `out` for external memory. The caller sets the colorspace before or
 * after; only the buffer fields are replaced here. */
static int outbuf_prepare(OutBuf *b, WEBP_CSP_MODE mode, int w, int h, int seed, int negative,
                          WebPDecBuffer *out) {
  memset(b, 0, sizeof(*b));
  out->is_external_memory = 1;
  if (WebPIsRGBMode(mode)) {
    const int row = w * bytes_per_pixel(mode);
    const int pad = 1 + (seed & 15);
    if (!plane_prepare(&b->plane[0], row, h, pad, negative)) return 0;
    b->count = 1;
    out->u.RGBA.rgba = b->plane[0].base;
    out->u.RGBA.stride = b->plane[0].stride;
    out->u.RGBA.size = b->plane[0].logical;
    return 1;
  }
  const int uw = (w + 1) / 2, uh = (h + 1) / 2;
  const int row_bytes[4] = {w, uw, uw, w};
  const int rows[4] = {h, uh, uh, h};
  b->count = mode == MODE_YUVA ? 4 : 3;
  for (int i = 0; i < b->count; ++i) {
    const int pad = 1 + ((seed * 5 + i * 7) & 15);
    if (!plane_prepare(&b->plane[i], row_bytes[i], rows[i], pad, negative)) {
      outbuf_free(b);
      return 0;
    }
  }
  WebPYUVABuffer *p = &out->u.YUVA;
  p->y = b->plane[0].base;
  p->y_stride = b->plane[0].stride;
  p->y_size = b->plane[0].logical;
  p->u = b->plane[1].base;
  p->u_stride = b->plane[1].stride;
  p->u_size = b->plane[1].logical;
  p->v = b->plane[2].base;
  p->v_stride = b->plane[2].stride;
  p->v_size = b->plane[2].logical;
  if (b->count == 4) {
    p->a = b->plane[3].base;
    p->a_stride = b->plane[3].stride;
    p->a_size = b->plane[3].logical;
  } else {
    p->a = NULL;
    p->a_stride = 0;
    p->a_size = 0;
  }
  return 1;
}

static int outbuf_check(const OutBuf *b) {
  for (int i = 0; i < b->count; ++i)
    if (!plane_check(&b->plane[i])) return 0;
  return 1;
}

/* A compact copy of the pixels in row order, for comparing two decoders. */
typedef struct {
  int count;
  uint8_t *data[4];
  size_t bytes[4];
  int row_bytes[4], rows[4];
} Shot;

static void shot_free(Shot *s) {
  for (int i = 0; i < s->count; ++i) free(s->data[i]);
  memset(s, 0, sizeof(*s));
}

static void copy_plane(Shot *s, int index, const uint8_t *src, int src_stride, int row_bytes,
                       int rows) {
  s->row_bytes[index] = row_bytes;
  s->rows[index] = rows;
  s->bytes[index] = (size_t)row_bytes * (size_t)rows;
  s->data[index] = malloc(s->bytes[index]);
  REQUIRE(s->data[index]);
  for (int y = 0; y < rows; ++y)
    memcpy(s->data[index] + (size_t)y * (size_t)row_bytes,
           src + (ptrdiff_t)y * src_stride, (size_t)row_bytes);
}

static void shot_take(Shot *s, const WebPDecBuffer *out, WEBP_CSP_MODE mode, int w, int h) {
  memset(s, 0, sizeof(*s));
  if (WebPIsRGBMode(mode)) {
    s->count = 1;
    copy_plane(s, 0, out->u.RGBA.rgba, out->u.RGBA.stride, w * bytes_per_pixel(mode), h);
    return;
  }
  const int uw = (w + 1) / 2, uh = (h + 1) / 2;
  const int count = mode == MODE_YUVA ? 4 : 3;
  s->count = count;
  copy_plane(s, 0, out->u.YUVA.y, out->u.YUVA.y_stride, w, h);
  copy_plane(s, 1, out->u.YUVA.u, out->u.YUVA.u_stride, uw, uh);
  copy_plane(s, 2, out->u.YUVA.v, out->u.YUVA.v_stride, uw, uh);
  if (count == 4) copy_plane(s, 3, out->u.YUVA.a, out->u.YUVA.a_stride, w, h);
}

static void shot_same(const Shot *a, const Shot *b) {
  REQUIRE(a->count == b->count);
  for (int i = 0; i < a->count; ++i) {
    REQUIRE(a->rows[i] == b->rows[i]);
    REQUIRE(a->row_bytes[i] == b->row_bytes[i]);
    REQUIRE(!memcmp(a->data[i], b->data[i], a->bytes[i]));
  }
}

/* Checks the public fields of an external output buffer after a successful decode. */
static void check_external(const Plan *p, const OutBuf *b, const WebPDecBuffer *out, int w,
                           int h) {
  REQUIRE(out->width == w && out->height == h);
  if (WebPIsRGBMode(p->mode)) {
    REQUIRE(out->u.RGBA.rgba == b->plane[0].base);
    REQUIRE(out->u.RGBA.stride == b->plane[0].stride);
    REQUIRE(out->u.RGBA.size == b->plane[0].logical);
    return;
  }
  REQUIRE(out->u.YUVA.y == b->plane[0].base);
  REQUIRE(out->u.YUVA.y_stride == b->plane[0].stride);
  REQUIRE(out->u.YUVA.y_size == b->plane[0].logical);
  REQUIRE(out->u.YUVA.u == b->plane[1].base);
  REQUIRE(out->u.YUVA.u_stride == b->plane[1].stride);
  REQUIRE(out->u.YUVA.u_size == b->plane[1].logical);
  REQUIRE(out->u.YUVA.v == b->plane[2].base);
  REQUIRE(out->u.YUVA.v_stride == b->plane[2].stride);
  REQUIRE(out->u.YUVA.v_size == b->plane[2].logical);
  if (p->mode == MODE_YUVA) {
    REQUIRE(out->u.YUVA.a == b->plane[3].base);
    REQUIRE(out->u.YUVA.a_stride == b->plane[3].stride);
    REQUIRE(out->u.YUVA.a_size == b->plane[3].logical);
  }
}

static void set_options(WebPDecoderOptions *o, const Plan *p) {
  o->use_cropping = p->use_crop;
  o->crop_left = p->crop_left;
  o->crop_top = p->crop_top;
  o->crop_width = p->crop_width;
  o->crop_height = p->crop_height;
  o->use_scaling = p->use_scale;
  o->scaled_width = p->scaled_width;
  o->scaled_height = p->scaled_height;
  o->use_threads = p->threads;
  o->dithering_strength = p->dithering;
  o->alpha_dithering_strength = p->alpha_dithering;
  o->flip = p->flip;
  o->bypass_filtering = p->bypass;
  o->no_fancy_upsampling = p->no_fancy;
}

/* An image stream without a chunk around it, also right after the RIFF header. It does not
 * say how long it is, so it has to come at once. */
static int is_bare(const uint8_t *file, size_t size) {
  const size_t at = size >= 12 && !memcmp(file, "RIFF", 4) ? 12 : 0;
  file += at;
  return size - at < 8 || (memcmp(file, "VP8X", 4) && memcmp(file, "ALPH", 4) &&
                           memcmp(file, "VP8 ", 4) && memcmp(file, "VP8L", 4));
}

static size_t pick_chunk(unsigned seed, size_t size) {
  if (!size) return 1;
  size_t chunk;
  if (seed < 12)
    chunk = 1 + seed % 3;
  else if (seed < 48)
    chunk = 4 + seed % 13;
  else if (seed < 200) {
    const size_t div = 2 + seed % 15;
    chunk = size / div;
    if (!chunk) chunk = 1;
  } else {
    chunk = size;
  }
  if (size > 1024) {
    const size_t floor = (size + 15) / 16;
    if (chunk < floor) chunk = floor;
  }
  return chunk ? chunk : 1;
}

/* Returns 1 if the one-call status was OK. */
static int one_call(const Plan *p, const uint8_t *file, size_t size, int ow, int oh,
                    Shot *shot) {
  WebPDecoderConfig c;
  REQUIRE(WebPInitDecoderConfig(&c));
  set_options(&c.options, p);
  c.output.colorspace = p->mode;
  OutBuf ob;
  memset(&ob, 0, sizeof(ob));
  if (p->external) {
    REQUIRE(outbuf_prepare(&ob, p->mode, ow, oh, p->stride_seed, p->negative, &c.output));
  }
  const VP8StatusCode status = WebPDecode(file, size, &c);
  if (status == VP8_STATUS_OUT_OF_MEMORY) {
    WebPFreeDecBuffer(&c.output);
    if (p->external) outbuf_free(&ob);
    return 0;
  }
  const int ok = status == VP8_STATUS_OK;
  int w = ow, h = oh;
  if (p->external) {
    REQUIRE(outbuf_check(&ob));
    REQUIRE(c.output.private_memory == NULL);
    if (ok) {
      REQUIRE(w > 0);
      check_external(p, &ob, &c.output, w, h);
    }
  } else if (!ok) {
    REQUIRE(c.output.private_memory == NULL);
  } else {
    if (w > 0) REQUIRE(c.output.width == w && c.output.height == h);
    REQUIRE(c.output.width > 0 && c.output.height > 0);
    REQUIRE(c.output.private_memory != NULL);
  }
  if (ok) {
    if (w < 1) {
      w = c.output.width;
      h = c.output.height;
    }
    shot_take(shot, &c.output, p->mode, w, h);
  }
  WebPFreeDecBuffer(&c.output);
  REQUIRE(c.output.private_memory == NULL);
  if (p->external) {
    REQUIRE(outbuf_check(&ob));
    outbuf_free(&ob);
  }
  return ok;
}

static void check_rows(WebPIDecoder *dec, const Plan *p, int *previous) {
  int last = 0, w = 0, h = 0, stride = 0;
  uint8_t *pixels;
  if (WebPIsRGBMode(p->mode)) {
    pixels = WebPIDecGetRGB(dec, &last, &w, &h, &stride);
  } else {
    uint8_t *u = NULL, *v = NULL, *a = NULL;
    int uv_stride = 0, a_stride = 0;
    pixels = WebPIDecGetYUVA(dec, &last, &u, &v, &a, &w, &h, &stride, &uv_stride, &a_stride);
  }
  if (!pixels) return;
  REQUIRE(last >= *previous);
  REQUIRE(last >= 0 && last <= h);
  *previous = last;
}

/* Returns 1 if the incremental decoder finished with VP8_STATUS_OK. */
static int incremental(const Plan *p, const uint8_t *file, size_t size, int ow, int oh,
                       Shot *shot) {
  WebPDecoderConfig c;
  REQUIRE(WebPInitDecoderConfig(&c));
  set_options(&c.options, p);
  c.output.colorspace = p->mode;
  OutBuf ob;
  memset(&ob, 0, sizeof(ob));
  if (p->external)
    REQUIRE(outbuf_prepare(&ob, p->mode, ow, oh, p->stride_seed, p->negative, &c.output));
  WebPIDecoder *dec = WebPIDecode(NULL, 0, &c);
  REQUIRE(dec != NULL);
  size_t chunk = pick_chunk((unsigned)p->chunk_seed, size);
  if (is_bare(file, size)) chunk = size ? size : 1;
  VP8StatusCode status = VP8_STATUS_SUSPENDED;
  int previous = 0;
  for (size_t at = 0; at < size && status == VP8_STATUS_SUSPENDED;) {
    const size_t n = size - at < chunk ? size - at : chunk;
    status = p->update ? WebPIUpdate(dec, file, at + n) : WebPIAppend(dec, file + at, n);
    at += n;
    check_rows(dec, p, &previous);
  }
  const int ok = status == VP8_STATUS_OK;
  int w = ow, h = oh;
  if (ok) {
    int last = 0, stride = 0;
    uint8_t *pixels;
    if (WebPIsRGBMode(p->mode)) {
      pixels = WebPIDecGetRGB(dec, &last, &w, &h, &stride);
    } else {
      uint8_t *u = NULL, *v = NULL, *a = NULL;
      int uv_stride = 0, a_stride = 0;
      pixels = WebPIDecGetYUVA(dec, &last, &u, &v, &a, &w, &h, &stride, &uv_stride, &a_stride);
    }
    if (ow > 0) REQUIRE(w == ow && h == oh && last == oh);
    else REQUIRE(w > 0 && h > 0 && last == h);
    REQUIRE(pixels && last >= previous);
  }
  if (p->external) {
    REQUIRE(outbuf_check(&ob));
    REQUIRE(c.output.private_memory == NULL);
    if (ok) check_external(p, &ob, &c.output, w, h);
  }
  if (ok) shot_take(shot, &c.output, p->mode, w, h);
  WebPIDelete(dec);
  WebPFreeDecBuffer(&c.output);
  REQUIRE(c.output.private_memory == NULL);
  if (p->external) {
    REQUIRE(outbuf_check(&ob));
    outbuf_free(&ob);
  }
  return ok;
}

static void plan_options(Plan *p, const uint8_t *h, const WebPBitstreamFeatures *f,
                         int known) {
  memset(p, 0, sizeof(*p));
  p->mode = (WEBP_CSP_MODE)(h[0] % MODE_LAST);
  const unsigned flags = h[1];
  p->flip = flags & 1;
  p->threads = flags >> 1 & 1;
  p->use_crop = flags >> 2 & 1;
  p->use_scale = flags >> 3 & 1;
  p->external = flags >> 4 & 1;
  p->update = flags >> 5 & 1;
  p->bypass = flags >> 6 & 1;
  p->no_fancy = flags >> 7 & 1;
  p->dithering = h[8] % 101;
  p->alpha_dithering = h[9] % 101;
  p->chunk_seed = h[10];
  p->negative = h[11] >> 7;
  p->stride_seed = h[11] & 0x7f;
  if (!known) {
    p->use_crop = 0;
    p->use_scale = 0;
    p->external = 0;
    p->negative = 0;
    return;
  }
  const int w = f->width, hgt = f->height;
  if (p->use_crop) {
    const int even = f->format == 1 ? ~1 : ~0;
    const int raw_left = h[2] % w, raw_top = h[3] % hgt;
    const int left = raw_left & even, top = raw_top & even;
    p->crop_left = raw_left;
    p->crop_top = raw_top;
    p->crop_width = 1 + h[4] % (w - left);
    p->crop_height = 1 + h[5] % (hgt - top);
  }
  int cw = p->use_crop ? p->crop_width : w;
  int ch = p->use_crop ? p->crop_height : hgt;
  if (p->use_scale) {
    const unsigned mw = (unsigned)(cw < 256 ? 2 * cw : 256);
    const unsigned mh = (unsigned)(ch < 256 ? 2 * ch : 256);
    p->scaled_width = 1 + h[6] % mw;
    p->scaled_height = 1 + h[7] % mh;
    cw = p->scaled_width;
    ch = p->scaled_height;
  }
  /* Validate the stride plan before spending time on decoding. */
  if (p->external) {
    if (WebPIsRGBMode(p->mode)) {
      if (cw > INT32_MAX / bytes_per_pixel(p->mode) - 20) p->external = 0;
    }
  }
}

int QuickWebPOptionsFuzz(const uint8_t *data, size_t size) {
  if (size < HEADER) return 0;
  const uint8_t *file = data + HEADER;
  const size_t file_size = size - HEADER;
  WebPBitstreamFeatures f;
  memset(&f, 0, sizeof(f));
  const int known = WebPGetFeatures(file, file_size, &f) == VP8_STATUS_OK;
  int ow = 0, oh = 0;
  if (known) {
    if (f.width < 1 || f.height < 1) return 0;
    if ((uint64_t)f.width * (uint64_t)f.height > MOST_PIXELS) return 0;
  }
  Plan p;
  plan_options(&p, data, &f, known);
  if (known) {
    int cw = p.use_crop ? p.crop_width : f.width;
    int ch = p.use_crop ? p.crop_height : f.height;
    if (p.use_scale) {
      cw = p.scaled_width;
      ch = p.scaled_height;
    }
    if (cw < 1 || ch < 1) return 0;
    if ((uint64_t)cw * (uint64_t)ch > MOST_PIXELS) return 0;
    ow = cw;
    oh = ch;
  }
  Shot a, b;
  memset(&a, 0, sizeof(a));
  memset(&b, 0, sizeof(b));
  const int one = one_call(&p, file, file_size, ow, oh, &a);
  const int inc = incremental(&p, file, file_size, ow, oh, &b);
  if (ow > 0) {
    /* Incremental decoding may finish some incomplete files that one call rejects. */
    REQUIRE(!one || inc);
    if (one && inc) shot_same(&a, &b);
  }
  shot_free(&a);
  shot_free(&b);
  return 0;
}
