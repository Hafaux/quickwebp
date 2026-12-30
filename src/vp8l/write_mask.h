/* SPDX-License-Identifier: Apache-2.0 */
/* A headerless VP8L image for an ALPH chunk. Each pixel is one green byte. */
#ifndef QUICKWEBP_WRITE_MASK_H
#define QUICKWEBP_WRITE_MASK_H
#include "write_palette.h"
#include "write_search.h"

static inline int mask_length(const uint8_t *p, const uint8_t *q, int max) {
  int n = 0;
  while (n + 16 <= max) {
    uint64_t a, b, c, d;
    memcpy(&a, p + n, 8);
    memcpy(&b, q + n, 8);
    memcpy(&c, p + n + 8, 8);
    memcpy(&d, q + n + 8, 8);
    if ((a ^ b) | (c ^ d))
      return n + (a != b ? __builtin_ctzll(a ^ b) >> 3 : 8 + (__builtin_ctzll(c ^ d) >> 3));
    n += 16;
  }
  while (n + 8 <= max) {
    uint64_t a, b;
    memcpy(&a, p + n, 8);
    memcpy(&b, q + n, 8);
    if (a != b) return n + (__builtin_ctzll(a ^ b) >> 3);
    n += 8;
  }
  while (n < max && p[n] == q[n]) n++;
  return n;
}

/* A local copy must match at least three bytes. The parse loop has
 * four available, including for the last unaligned probe. */
static inline unsigned mask_prefix(const uint8_t *p) {
  uint32_t v;
  memcpy(&v, p, sizeof(v));
  return v & 0xffffffu;
}

static inline unsigned mask_key(const uint8_t *p, int bits) {
  uint32_t v;
  memcpy(&v, p, 4);
  return (v * 0x56e1ab35u) >> (32 - bits);
}

/* RFC 9649, figure 20, arranged as seven rows of sixteen neighbours,
 * from eight columns left to seven columns right. Check the three-byte
 * prefix and the byte beyond the best match before measuring lengths. */
static inline unsigned mask_neighbours(const uint8_t *p, int i, int width, int available,
                                      int *length, int *distance) {
  static const uint8_t codes[7][16] = {
      {102, 79, 59, 43, 27, 17, 9, 3, 1, 4, 10, 18, 28, 44, 60, 80},
      {103, 87, 63, 47, 33, 21, 11, 7, 5, 8, 12, 22, 34, 48, 64, 88},
      {106, 91, 71, 53, 38, 29, 19, 15, 13, 16, 20, 30, 39, 54, 72, 92},
      {111, 100, 83, 67, 49, 36, 31, 25, 23, 26, 32, 37, 50, 68, 84, 101},
      {116, 109, 95, 77, 65, 51, 45, 41, 35, 42, 46, 52, 66, 78, 96, 110},
      {119, 114, 104, 93, 81, 69, 61, 57, 55, 58, 62, 70, 82, 94, 105, 115},
      {120, 117, 112, 107, 98, 89, 85, 75, 73, 76, 86, 90, 99, 108, 113, 118}};
  unsigned best = 0;
  for (int row = 0; row < 7 && *length < available; row++) {
    int delta = (row + 1) * width + 8;
    if (i < delta) break;
    const uint8_t *base = p + i - delta;
    uint8x16_t a = vceqq_u8(vld1q_u8(base), vdupq_n_u8(p[i]));
    uint8x16_t b = vceqq_u8(vld1q_u8(base + *length), vdupq_n_u8(p[i + *length]));
    uint8x16_t c = vceqq_u8(vld1q_u8(base + 1), vdupq_n_u8(p[i + 1]));
    uint8x16_t d = vceqq_u8(vld1q_u8(base + 2), vdupq_n_u8(p[i + 2]));
    uint16x8_t pair = vreinterpretq_u16_u8(vandq_u8(vandq_u8(a, b), vandq_u8(c, d)));
    uint64_t hits = vget_lane_u64(vreinterpret_u64_u8(vshrn_n_u16(pair, 4)), 0);
    hits &= 0x1111111111111111ull;
    while (hits) {
      int lane = __builtin_ctzll(hits) >> 2;
      hits &= hits - 1;
      /* An earlier lane may have extended the best match. Check its
       * final four bytes, allowing an equally long but cheaper copy. */
      if (*length >= 8) {
        const int pos = *length - 4;
        if (memcmp(p + i + pos, base + lane + pos, 4)) continue;
      }
      int n = mask_length(p + i, base + lane, available);
      if (n > *length || (n == *length && codes[row][lane] < best)) {
        *length = n;
        *distance = delta - lane;
        best = codes[row][lane];
      }
    }
  }
  return best;
}

/* A single literal can expose a longer copy of the preceding scanline.
 * This is common at the end of a run of transparent or opaque pixels. */
static inline int mask_defer(const uint8_t *p, int i, int width, int distance, int length,
                             int available) {
  if (length + 2 >= available || width <= 1 || i <= width + 1) return 0;
  for (int d = width - 1; d <= width + 1; d++) {
    if (d == distance) continue;
    /* Only length + 2 bytes matter. Test both ends before the interior. */
    const uint8_t *a = p + i + 1, *b = a - d;
    if (!memcmp(a, b, 4) && !memcmp(a + length - 2, b + length - 2, 4) &&
        (length <= 6 || !memcmp(a + 4, b + 4, (size_t)length - 6)))
      return 1;
  }
  return 0;
}

static void mask_parse(Strip *st, const uint8_t *p, int width, int *dict, int bits,
                       int soft) {
  int i = st->start, end = st->end;
  uint32_t *h = st->hist;
  if (dict) memset(dict, -1, sizeof(*dict) << bits);
  while (i + 3 < end) {
    int available = qw_min(4096, end - i);
    int d = 0, len = 2;
    const unsigned start = mask_prefix(p + i);
    if (i && start == mask_prefix(p + i - 1)) {
      len = mask_length(p + i, p + i - 1, available);
      d = 1;
    }
    if (i >= width && len < available && start == mask_prefix(p + i - width) &&
        (len == 2 || p[i + len] == p[i + len - width])) {
      int n = mask_length(p + i, p + i - width, available);
      if (n > len) len = n, d = width;
    }
    if (width > 1 && i > width && len < available) {
      for (int delta = -1; delta <= 1; delta += 2) {
        int dist = width + delta;
        if (len < available && start == mask_prefix(p + i - dist) &&
            (len == 2 || p[i + len] == p[i + len - dist])) {
          int n = mask_length(p + i, p + i - dist, available);
          if (n > len) len = n, d = dist;
        }
      }
    }
    unsigned code = 0;
    if (soft && width > 8 && i >= width + 8 && len < available)
      code = mask_neighbours(p, i, width, available, &len, &d);
    if (dict) {
      unsigned key = mask_key(p + i, bits);
      int prev = dict[key];
      dict[key] = i;
      /* Distant copies need enough extra pixels to pay for their offset. */
      if (prev >= 0 && i - prev <= MAX_COPY_DISTANCE && i - prev != d && len < available &&
          p[i + len] == p[prev + len]) {
        int n = mask_length(p + i, p + prev, available);
        if (n > len + 3) len = n, d = i - prev;
      }
    }
    if (!d || mask_defer(p, i, width, d, len, available)) {
      h[GREEN + p[i++]]++;
      continue;
    }
    copy_pixels(st, h, i, len, code ? code : qw_near_code(d, width));
    i += len;
    if (dict && i + 2 < end) {
      dict[mask_key(p + i - 2, bits)] = i - 2;
      dict[mask_key(p + i - 1, bits)] = i - 1;
    }
  }
  while (i < end) h[GREEN + p[i++]]++;
}

typedef struct {
  int count;
  int jobs;
  Strip *strips;
  int w;
  int h;
  uint32_t *hist;
  Command *events;
  const uint8_t *alpha;
  int *dict;
  int bits, soft;
} AlphaWork;

static void alpha_strips(void *opaque, size_t task) {
  const AlphaWork *ctx = opaque;
  for (int i = (int)task; i < ctx->count; i += ctx->jobs) {
    Strip *st = ctx->strips + i;
    st->start = (i * ctx->h / ctx->count) * ctx->w;
    st->end = ((i + 1) * ctx->h / ctx->count) * ctx->w;
    st->hist = ctx->hist + i * CACHE;
    st->begin = st->cursor = ctx->events + st->start / 3;
    int *dict = ctx->dict ? ctx->dict + (task << ctx->bits) : NULL;
    mask_parse(st, ctx->alpha, ctx->w, dict, ctx->bits, ctx->soft);
  }
}

/* A binary plane fits eight pixels per byte after colour indexing. Check
 * the complete plane as it is packed. Bytes of either 0 or 255 have no
 * bit transitions inside the byte. */
static uint8_t *binary_mask(const uint8_t *p, int w, int h) {
  if (w < 8 || w * h < 1024) return NULL;
  int pitch = (w + 7) >> 3;
  for (int i = 0; i < 32; i++) {
    unsigned v = p[i * ((w * h) / 32)];
    if (v != 0 && v != 255) return NULL;
  }
  uint8_t *out = qw_scratch(NULL, (size_t)pitch * h);
  if (!out) return NULL;
  for (int y = 0; y < h; y++, p += w) {
    uint8_t *row = out + y * pitch;
    int x = 0;
    for (; x + 8 <= w; x += 8) {
      uint64_t word;
      memcpy(&word, p + x, 8);
      if ((word ^ (word << 1)) & 0xfefefefefefefefeull) goto discard;
      word &= 0x0101010101010101ull;
      *row++ = (uint8_t)((word * 0x0102040810204080ull) >> 56);
    }
    if (x != w) {
      uint8_t tail = 0;
      for (; x < w; x++) {
        if (p[x] != 0 && p[x] != 255) goto discard;
        tail |= (p[x] & 1) << (x & 7);
      }
      *row = tail;
    }
  }
  return out;
discard:
  qw_drop(NULL, out);
  return NULL;
}

uint8_t *qw_encode_mask(const uint8_t *alpha, int w, int h, int workers, qw_mask_search search,
                        uint32_t limit, uint32_t *bytes) {
  *bytes = 0;
  int n = w * h;
  if (n < 4) return NULL;
  if (alpha[0] == alpha[n / 2] && alpha[0] == alpha[n - 1] &&
      !memcmp(alpha, alpha + 1, (size_t)n - 1)) {
    size_t length;
    uint8_t *data = solid(NULL, w, h, (uint32_t)alpha[0] << 8, 1, &length);
    if (data && limit && length >= limit) {
      free(data);
      return NULL;
    }
    if (data) *bytes = (uint32_t)length;
    return data;
  }
  uint8_t *indices = binary_mask(alpha, w, h);
  int pitch = indices ? (w + 7) >> 3 : w;
  n = pitch * h;
  if (indices) alpha = indices;
  int count = search == QW_MASK_WHOLE ? 1 : qw_min(h, qw_min(MAX_STRIPS, qw_max(1, n / 32000)));
  int jobs = qw_workers(workers, count, 1);
  int bits = search == QW_MASK_DICT || search == QW_MASK_WHOLE ? 14 : 0;
  Strip *strips = qw_scratch_zero(NULL, count, sizeof(Strip));
  uint32_t *hist = qw_scratch_zero(NULL, (size_t)count * CACHE, sizeof(*hist));
  int *dict = bits ? qw_scratch(NULL, ((size_t)jobs * sizeof(*dict)) << bits) : NULL;
  Command *events = qw_scratch(NULL, (size_t)(n / 3 + count) * sizeof(*events));
  uint8_t *out = NULL;
  size_t size = 0;
  if (!strips || !hist || !events || (bits && !dict)) goto done;
  AlphaWork work = {.count = count,
                    .jobs = jobs,
                    .strips = strips,
                    .w = pitch,
                    .h = h,
                    .hist = hist,
                    .events = events,
                    .alpha = alpha,
                    .dict = dict,
                    .bits = bits,
                    .soft = search == QW_MASK_NEAR};
  qw_parallel(jobs, &work, alpha_strips);
  Layout fmt = {.width = w, .height = h, .pitch = pitch, .mask = alpha, .predictor = -1,
                .groups = 1, .limit = limit};
  if (emit(NULL, &fmt, NULL, strips, count, jobs, &out, &size) && out)
    *bytes = (uint32_t)size;
done:
  qw_drop(NULL, indices);
  qw_drop(NULL, dict);
  qw_drop(NULL, events);
  qw_drop(NULL, hist);
  qw_drop(NULL, strips);
  return out;
}

#endif
