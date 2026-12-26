/* SPDX-License-Identifier: Apache-2.0 */
/* A VP8 key-frame reader that can stop at any macroblock and continue with more
 * data. It keeps the YUV planes, which cropping, scaling and planar output need.
 * Parsing, prediction, transforms, loop filter and color conversion are the
 * kernels of the QuickWebP decoder in src/vp8. */
#include <arm_neon.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "compat.h"
#include "core/parallel.h"
/* The kernels below use the baseline instruction set in every build. */
#undef QUICKWEBP_X86_DISPATCH
#include "vp8/opacity.h"
#include "vp8/read_bits.h"
#include "vp8/read_blocks.h"
#include "vp8/read_filter.h"
#include "vp8/read_rgba.h"

struct qwc_vp8 {
  Format fmt;
  Table *tables;
  int width, height, cols, rows, pitch, bypass;
  int row, col, ready;
  uint32_t header_bits, mode_bits; /* of the first partition */
  size_t next[8], end[8]; /* token partitions, relative to the image */
  uint8_t *memory;
  Planes picture;
  Planes above, below; /* unfiltered edges for prediction */
  Choice *choice;      /* one per macroblock */
  Neighbors *north, west;
  qwc_block *blocks;
};

/* In bits. Only differences between two positions in the same data mean something. */
static uint32_t position(const Range *r) {
  return (uint32_t)(8 * (uintptr_t)r->next) - (uint32_t)(r->bits + 8);
}

static void *zalloc(size_t n, size_t size) { return calloc(n ? n : 1, size); }

void qwc_vp8_free(qwc_vp8 *d) {
  if (!d) return;
  free(d->tables);
  free(d->memory);
  free(d->choice);
  free(d->north);
  free(d->blocks);
  free(d);
}

static int read_modes(qwc_vp8 *d) {
  uint8_t *context = zalloc(d->cols, 4);
  if (!context) return -1;
  int ok = 1;
  for (int y = 0; ok && y < d->rows; ++y) {
    mode_row(&d->fmt, d->choice + (size_t)y * d->cols, context, d->cols);
    ok = !d->fmt.modes.error;
  }
  free(context);
  return ok;
}

static int allocate(qwc_vp8 *d, int inspect) {
  const size_t pitch = d->pitch, lines = (size_t)d->rows * 16 * pitch;
  const size_t count = (size_t)d->cols * d->rows;
  /* Three planes, then two edges of one luma and two chroma rows each. They are cleared, as
   * vector reads at the end of a cropped row can touch rows that are not decoded yet. */
  d->memory = zalloc(lines + lines / 2 + 4 * pitch, 1);
  d->choice = malloc(count * sizeof(*d->choice));
  d->north = zalloc(d->cols, sizeof(*d->north));
  if (inspect) d->blocks = zalloc(count, sizeof(*d->blocks));
  if (!d->memory || !d->choice || !d->north || (inspect && !d->blocks)) return 0;
  uint8_t *p = d->memory;
  d->picture = (Planes){p + 16, p + lines + 16, p + lines + lines / 4 + 16};
  p += lines + lines / 2;
  d->above = (Planes){p + 16, p + pitch + 16, p + pitch + pitch / 2 + 16};
  p += 2 * pitch;
  d->below = (Planes){p + 16, p + pitch + 16, p + pitch + pitch / 2 + 16};
  memset(d->above.y - 16, 127, 2 * pitch);
  return 1;
}

/* Everything before the prediction modes. */
static VP8StatusCode read_layout(const qwc_file *f, Format *fmt, size_t *next, size_t *end) {
  /* The headers and modes must be complete, and up to seven partition sizes. */
  const size_t first = 10 + (size_t)(get24(f->image) >> 5);
  const int partial = f->bare || f->available < f->size;
  if (partial && f->available <= first) return VP8_STATUS_SUSPENDED;
  const qw_frame frame = {.image = f->image, .size = f->available,
                          .width = f->width, .height = f->height};
  const int parsed = partition_layout(fmt, &frame, f->bare ? SIZE_MAX : f->size, next, end);
  if (parsed != 1) return parsed < 0 ? VP8_STATUS_SUSPENDED : VP8_STATUS_BITSTREAM_ERROR;
  return modes_fit(&frame) ? VP8_STATUS_OK : VP8_STATUS_NOT_ENOUGH_DATA;
}

VP8StatusCode qwc_vp8_check(const qwc_file *f) {
  Format fmt;
  size_t next[8], end[8];
  return read_layout(f, &fmt, next, end);
}

qwc_vp8 *qwc_vp8_new(const qwc_file *f, int bypass_filter, int inspect,
                     VP8StatusCode *status) {
  *status = VP8_STATUS_OUT_OF_MEMORY;
  qwc_vp8 *d = zalloc(1, sizeof(*d));
  if (!d) return NULL;
  d->width = f->width;
  d->height = f->height;
  d->cols = (f->width + 15) / 16;
  d->rows = (f->height + 15) / 16;
  d->pitch = d->cols * 16 + 64;
  d->bypass = bypass_filter;
  const VP8StatusCode layout = read_layout(f, &d->fmt, d->next, d->end);
  if (layout) {
    *status = layout;
    goto fail;
  }
  if (!allocate(d, inspect)) goto fail;
  /* The tables only speed up larger images. */
  if (f->size >= 3400) d->tables = malloc(32 * sizeof(Table));
  if (d->tables) {
    for (int t = 0; t < 4; ++t) prepare_plane(&d->fmt, d->tables, t);
  }
  const uint32_t from = position(&d->fmt.modes);
  d->header_bits = from - (uint32_t)(8 * (uintptr_t)(f->image + 10));
  const int modes = read_modes(d);
  d->mode_bits = position(&d->fmt.modes) - from;
  if (modes < 0) goto fail;
  if (!modes) {
    *status = VP8_STATUS_NOT_ENOUGH_DATA;
    goto fail;
  }
  *status = VP8_STATUS_OK;
  return d;
fail:
  qwc_vp8_free(d);
  return NULL;
}

static int nonzeros(const Residue *r, int from, int to, int first, int last) {
  int n = 0;
  for (int i = from; i < to; ++i)
    if ((r->ac | r->dc) >> i & 1)
      for (int j = first; j < last; ++j) n += r->coeff[i][j] != 0;
  return n;
}

static void note(qwc_block *b, const Choice *m, const Residue *r, uint32_t bits) {
  const int split = m->y == SPLIT;
  static const uint8_t names[4] = {0, 2, 3, 1}; /* DC, V, H, TM */
  b->small = split;
  b->mode = split ? 0 : names[m->y];
  b->uv = names[m->uv];
  b->skipped = m->skip;
  b->segment = m->segment;
  b->bits = bits;
  if (m->skip) return;
  b->nonzero[0] = (uint16_t)(split ? nonzeros(r, 0, 16, 0, 1) : nonzeros(r, 24, 25, 0, 16));
  b->nonzero[1] = (uint16_t)nonzeros(r, 0, 16, 1, 16);
  b->nonzero[2] = (uint16_t)nonzeros(r, 16, 24, 0, 16);
}

/* Returns 0 at the end of the available data, before changing any state. */
static int macroblock(qwc_vp8 *d, Range *r, Planes pic, int x) {
  Choice *m = d->choice + (size_t)d->row * d->cols + x;
  const Range start = *r;
  const Neighbors north = d->north[x], west = d->west;
  Residue residue;
  token_block(r, &d->fmt, m, d->north + x, &d->west, &residue);
  if (r->error) {
    *r = start;
    d->north[x] = north;
    d->west = west;
    return 0;
  }
  m->skip = !(residue.dc | residue.ac);
  if (d->blocks)
    note(d->blocks + (size_t)d->row * d->cols + x, m, &residue, position(r) - position(&start));
  reconstruct(pic, d->above, d->pitch, x, !d->row, m, &residue);
  const int half = d->pitch / 2;
  memcpy(d->below.y + 16 * x, pic.y + 15 * d->pitch + 16 * x, 16);
  memcpy(d->below.u + 8 * x, pic.u + 7 * half + 8 * x, 8);
  memcpy(d->below.v + 8 * x, pic.v + 7 * half + 8 * x, 8);
  return 1;
}

static void begin_row(qwc_vp8 *d, Planes pic) {
  for (int i = 0; i < 16; ++i) pic.y[i * d->pitch - 1] = 129;
  for (int i = 0; i < 8; ++i) pic.u[i * d->pitch / 2 - 1] = pic.v[i * d->pitch / 2 - 1] = 129;
  d->below.y[-1] = d->below.u[-1] = d->below.v[-1] = 129;
  memset(&d->west, 0, sizeof(d->west));
}

static void finish_row(qwc_vp8 *d, Planes pic) {
  /* The last macroblock of the next row repeats its upper right sample. */
  memset(d->below.y + 16 * d->cols, d->below.y[16 * d->cols - 1], 4);
  if (!d->bypass)
    filter_row(&d->fmt, pic, d->pitch, d->cols, !d->row, d->choice + (size_t)d->row * d->cols);
  Planes swap = d->above;
  d->above = d->below;
  d->below = swap;
  d->col = 0;
  ++d->row;
  /* The filter of the next row changes three rows of this one and reads four. */
  d->ready = d->row == d->rows ? d->height : 16 * d->row - 8;
}

VP8StatusCode qwc_vp8_feed(qwc_vp8 *d, const uint8_t *image, size_t available) {
  VP8StatusCode status = VP8_STATUS_OK;
  while (d->row < d->rows) {
    const size_t line = (size_t)d->row * 16 * d->pitch;
    Planes pic = {d->picture.y + line, d->picture.u + line / 4, d->picture.v + line / 4};
    const int lane = d->row & (d->fmt.parts - 1);
    /* The input may have moved. Bind just the active partition to the
     * current buffer, and only once its first byte is in range. */
    if (d->next[lane] > available) return VP8_STATUS_SUSPENDED;
    Range r = d->fmt.tokens[lane];
    r.next = image + d->next[lane];
    r.end = image + (d->end[lane] < available ? d->end[lane] : available);
    if (!d->col) begin_row(d, pic);
    while (d->col < d->cols && macroblock(d, &r, pic, d->col)) ++d->col;
    d->next[lane] = (size_t)(r.next - image);
    d->fmt.tokens[lane] = r;
    if (d->col < d->cols) {
      /* More data may follow the last partition, whatever the headers say. */
      status = d->end[lane] <= available && lane + 1 < d->fmt.parts ? VP8_STATUS_NOT_ENOUGH_DATA
                                                                    : VP8_STATUS_SUSPENDED;
      break;
    }
    finish_row(d, pic);
  }
  return status;
}

qwc_planes qwc_vp8_planes(const qwc_vp8 *d) {
  return (qwc_planes){d->picture.y, d->picture.u, d->picture.v, d->pitch, d->pitch / 2,
                      d->width, d->height, d->ready};
}

void qwc_vp8_header_bytes(const qwc_vp8 *d, int bytes[2]) {
  bytes[0] = (int)((d->header_bits + 7) / 8);
  bytes[1] = (int)((d->mode_bits + 7) / 8);
}

const qwc_block *qwc_vp8_blocks(const qwc_vp8 *d) { return d->blocks; }

/* Coarse chroma steps show as bands in smooth areas. Noise of up to a quarter of
 * the step hides them. Blocks with chroma detail do not need it. */
void qwc_vp8_dither(qwc_vp8 *d, int from, int to, int strength) {
  const int half = (d->width + 1) / 2, stride = d->pitch / 2;
  if (strength <= 0) return;
  for (int y = from; y < to; ++y) {
    uint32_t seed = 0x9e3779b9u ^ ((uint32_t)y * 0x01000193u);
    const Choice *m = d->choice + (size_t)(y / 8) * d->cols;
    for (int x = 0; x < half; ++x) {
      const uint32_t noise = qwc_random(&seed);
      const Choice *b = m + x / 8;
      if (!b->skip) continue;
      const int step = qwc_min(d->fmt.segment[b->segment].uv.ac, 48);
      const int range = strength * step; /* 400 is one level */
      uint8_t *u = d->picture.u + (size_t)y * stride + x;
      uint8_t *v = d->picture.v + (size_t)y * stride + x;
      const int a = (int)(noise & 0xffff) - 32768, c = (int)(noise >> 16) - 32768;
      *u = (uint8_t)qwc_clamp(*u + (int)lround(a * (double)range / (400. * 32768)), 0, 255);
      *v = (uint8_t)qwc_clamp(*v + (int)lround(c * (double)range / (400. * 32768)), 0, 255);
    }
  }
}

/* Undo the visible steps of an alpha plane stored with few levels: blur it, but
 * never move a sample past the middle between its level and the next one. */
static int smooth_levels(uint8_t *a, int width, int height, int strength) {
  int used[256] = {0}, below[256], above[256], levels = 0, last = -1;
  const size_t n = (size_t)width * height;
  for (size_t i = 0; i < n; ++i) used[a[i]] = 1;
  for (int i = 0; i < 256; ++i) {
    if (!used[i]) continue;
    below[i] = last < 0 ? 0 : i - last;
    if (last >= 0) above[last] = i - last;
    above[i] = 0;
    last = i;
    ++levels;
  }
  if (levels < 2 || levels > 128) return 1;
  enum { RADIUS = 4 };
  uint32_t *sums = zalloc((size_t)width + 1, sizeof(*sums));
  uint8_t *copy = malloc(n);
  if (!sums || !copy) {
    free(sums);
    free(copy);
    return 0;
  }
  memcpy(copy, a, n);
  for (int y = 0; y < height; ++y) {
    const int top = qwc_max(0, y - RADIUS), bottom = qwc_min(height, y + RADIUS + 1);
    memset(sums, 0, ((size_t)width + 1) * sizeof(*sums));
    for (int j = top; j < bottom; ++j)
      for (int x = 0; x < width; ++x) sums[x + 1] += copy[(size_t)j * width + x];
    for (int x = 0; x < width; ++x) sums[x + 1] += sums[x];
    for (int x = 0; x < width; ++x) {
      const int l = qwc_max(0, x - RADIUS), r = qwc_min(width, x + RADIUS + 1);
      const int value = copy[(size_t)y * width + x];
      if (value == 0 || value == 255) continue; /* keep clear and opaque areas */
      const int count = (r - l) * (bottom - top);
      const int mean = (int)((sums[r] - sums[l] + count / 2) / count);
      const int move = qwc_clamp(mean - value, -(below[value] / 2), above[value] / 2);
      a[(size_t)y * width + x] = (uint8_t)(value + move * strength / 100);
    }
  }
  free(sums);
  free(copy);
  return 1;
}

VP8StatusCode qwc_alpha_read(const uint8_t *data, size_t size, int workers, int dithering,
                   uint8_t *plane, int width, int height) {
  const qw_status status = qw_opacity_read(NULL, workers, data, size, plane, width, height);
  if (status == QW_ERR_OUT_OF_MEMORY) return VP8_STATUS_OUT_OF_MEMORY;
  if (status) return VP8_STATUS_BITSTREAM_ERROR;
  /* The header says whether the encoder has reduced the levels. Other planes are exact. */
  const int reduced = (data[0] >> 4 & 3) == 1;
  return dithering <= 0 || !reduced || smooth_levels(plane, width, height, dithering)
             ? VP8_STATUS_OK
             : VP8_STATUS_OUT_OF_MEMORY;
}

void qwc_fancy_rows(const uint8_t *y0, const uint8_t *y1, const uint8_t *u0,
                    const uint8_t *v0, const uint8_t *u1, const uint8_t *v1,
                    uint8_t *out0, uint8_t *out1, int width) {
  /* row_pair() addresses the second row of each input by a step. */
  const int count = (width + 1) / 2;
  Chroma cu = vertical_mix(u0, u1, count), cv = vertical_mix(v0, v1, count);
  Chroma pu = extend_chroma(cu, 0), pv = extend_chroma(cv, 0);
  for (int x = 0; x < width; x += 16) {
    const int t = x / 2 + 8;
    const Chroma nu = t < count ? vertical_mix(u0 + t, u1 + t, count - t) : extend_chroma(cu, 1);
    const Chroma nv = t < count ? vertical_mix(v0 + t, v1 + t, count - t) : extend_chroma(cv, 1);
    color16(out0 + x * 4, y0 + x, horizontal_mix(pu.a, cu.a, nu.a),
            horizontal_mix(pv.a, cv.a, nv.a), width - x, NULL);
    if (out1)
      color16(out1 + x * 4, y1 + x, horizontal_mix(pu.b, cu.b, nu.b),
              horizontal_mix(pv.b, cv.b, nv.b), width - x, NULL);
    pu = cu;
    pv = cv;
    cu = nu;
    cv = nv;
  }
}

void qwc_plain_row(const uint8_t *y, const uint8_t *u, const uint8_t *v, int half,
                   uint8_t *out, int width) {
  for (int x = 0; x < width; x += 16) {
    uint8x16_t uu, vv;
    if (half) {
      const uint8x8_t a = vld1_u8(u + x / 2), b = vld1_u8(v + x / 2);
      const uint8x8x2_t aa = vzip_u8(a, a), bb = vzip_u8(b, b);
      uu = vcombine_u8(aa.val[0], aa.val[1]);
      vv = vcombine_u8(bb.val[0], bb.val[1]);
    } else {
      uu = vld1q_u8(u + x);
      vv = vld1q_u8(v + x);
    }
    color16(out + x * 4, y + x, uu, vv, width - x, NULL);
  }
}
