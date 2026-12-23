/* Exhaustive native tests for ALPH encoding, decoding, all 4 RFC 9649 filters,
 * RGBA alpha merge, budget propagation, input immutability and threading.
 * Uses self-contained stubs for qw_encode_mask / qw_vp8l_mask so vp8/opacity.c
 * can be verified independently of the VP8L implementation. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "native/frame.h"
#include "native/mem.h"
#include "native/parallel.h"
#include "vp8/opacity.h"
#include "vp8/opacity_filter.h"

static uint32_t next_u32(uint32_t *state) {
  *state = 1664525u * *state + 1013904223u;
  return *state;
}

/* ---- Independent scalar RFC 9649 reference filters ---- */

static void ref_filter(int filter, const uint8_t *src, uint8_t *dst, int w,
                       int h) {
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      const size_t i = (size_t)y * (size_t)w + (size_t)x;
      int pred = 0;
      switch (filter) {
        case QW_OPACITY_FILTER_NONE:
          pred = 0;
          break;
        case QW_OPACITY_FILTER_HORIZONTAL:
          if (x > 0)
            pred = src[i - 1];
          else if (y > 0)
            pred = src[i - (size_t)w];
          break;
        case QW_OPACITY_FILTER_VERTICAL:
          if (y > 0)
            pred = src[i - (size_t)w];
          else if (x > 0)
            pred = src[i - 1];
          break;
        case QW_OPACITY_FILTER_GRADIENT:
          if (x == 0 && y == 0) {
            pred = 0;
          } else if (y == 0) {
            pred = src[i - 1];
          } else if (x == 0) {
            pred = src[i - (size_t)w];
          } else {
            pred = (int)src[i - 1] + (int)src[i - (size_t)w] -
                   (int)src[i - (size_t)w - 1];
            if (pred < 0)
              pred = 0;
            else if (pred > 255)
              pred = 255;
          }
          break;
        default:
          assert(0);
      }
      dst[i] = (uint8_t)(src[i] - pred);
    }
  }
}

static void ref_unfilter(int filter, const uint8_t *src, uint8_t *dst, int w,
                         int h) {
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      const size_t i = (size_t)y * (size_t)w + (size_t)x;
      int pred = 0;
      switch (filter) {
        case QW_OPACITY_FILTER_NONE:
          pred = 0;
          break;
        case QW_OPACITY_FILTER_HORIZONTAL:
          if (x > 0)
            pred = dst[i - 1];
          else if (y > 0)
            pred = dst[i - (size_t)w];
          break;
        case QW_OPACITY_FILTER_VERTICAL:
          if (y > 0)
            pred = dst[i - (size_t)w];
          else if (x > 0)
            pred = dst[i - 1];
          break;
        case QW_OPACITY_FILTER_GRADIENT:
          if (x == 0 && y == 0) {
            pred = 0;
          } else if (y == 0) {
            pred = dst[i - 1];
          } else if (x == 0) {
            pred = dst[i - (size_t)w];
          } else {
            pred = (int)dst[i - 1] + (int)dst[i - (size_t)w] -
                   (int)dst[i - (size_t)w - 1];
            if (pred < 0)
              pred = 0;
            else if (pred > 255)
              pred = 255;
          }
          break;
        default:
          assert(0);
      }
      dst[i] = (uint8_t)(src[i] + pred);
    }
  }
}

/* ---- Deterministic packbits-style VP8L mask stub ----
 * Lets us test compression ratio selection, gradient comparison, raw fallback,
 * budget accounting through wll_mem, and full pack -> read round-trips. */

static _Thread_local int stub_force_null = 0;
static _Thread_local int stub_force_oversize = 0;
static _Thread_local wll_status stub_read_status = WLL_OK;
static _Thread_local size_t stub_read_alloc_bytes = 0;
static _Thread_local int stub_last_workers = 0;

uint8_t *qw_encode_mask(uint8_t *alpha, int w, int h, int workers,
                        qw_mask_search search, uint32_t *bytes) {
  (void)search;
  assert(alpha != NULL && bytes != NULL && w > 0 && h > 0);
  assert(workers >= 1 && workers <= WLL_MAX_WORKERS);
  stub_last_workers = workers;
  const size_t n = (size_t)w * (size_t)h;
  if (stub_force_null) {
    *bytes = 0;
    return NULL;
  }
  if (stub_force_oversize) {
    uint8_t *big = (uint8_t *)malloc(n + 8u);
    assert(big != NULL);
    big[0] = 1;
    memset(big + 1, 0, n + 7u);
    *bytes = (uint32_t)(n + 8u);
    return big;
  }
  /* Simple PackBits RLE payload:
   * byte 0: flag = 1 (C = 1)
   * body: [0..127] => literal run of (len + 1) bytes;
   *       [128..255] => repeat next byte (len - 128 + 2) times.
   * Returns NULL if encoded size >= n + 1. */
  const size_t cap = n + 16u;
  uint8_t *out = (uint8_t *)malloc(cap);
  if (!out) {
    *bytes = 0;
    return NULL;
  }
  out[0] = 1;
  size_t pos = 1;
  size_t i = 0;
  while (i < n) {
    size_t run = 1;
    while (i + run < n && run < 129u && alpha[i + run] == alpha[i]) ++run;
    if (run >= 3u) {
      if (pos + 2u >= n + 1u) {
        free(out);
        *bytes = 0;
        return NULL;
      }
      out[pos++] = (uint8_t)(128u + (run - 2u));
      out[pos++] = alpha[i];
      i += run;
    } else {
      size_t lit = 1;
      while (i + lit < n && lit < 128u) {
        if (i + lit + 2u < n && alpha[i + lit] == alpha[i + lit + 1u] &&
            alpha[i + lit] == alpha[i + lit + 2u]) {
          break;
        }
        ++lit;
      }
      if (pos + 1u + lit >= n + 1u) {
        free(out);
        *bytes = 0;
        return NULL;
      }
      out[pos++] = (uint8_t)(lit - 1u);
      memcpy(out + pos, alpha + i, lit);
      pos += lit;
      i += lit;
    }
  }
  *bytes = (uint32_t)pos;
  return out;
}

wll_status qw_vp8l_mask(wll_mem *mem, int workers, const uint8_t *src,
                        size_t bytes, uint8_t *mask, int width, int height) {
  assert(src != NULL && mask != NULL && width > 0 && height > 0);
  assert(workers >= 1 && workers <= WLL_MAX_WORKERS);
  stub_last_workers = workers;
  if (stub_read_status != WLL_OK) return stub_read_status;
  void *scratch = NULL;
  if (stub_read_alloc_bytes > 0) {
    scratch = wll_mem_alloc(mem, stub_read_alloc_bytes);
    if (!scratch) {
      return (mem && mem->exceeded) ? WLL_ERR_LIMIT : WLL_ERR_OUT_OF_MEMORY;
    }
    memset(scratch, 0x33, stub_read_alloc_bytes);
  }
  const size_t n = (size_t)width * (size_t)height;
  size_t in = 0, out = 0;
  while (in < bytes && out < n) {
    uint8_t tag = src[in++];
    if (tag < 128u) {
      size_t len = (size_t)tag + 1u;
      if (in + len > bytes || out + len > n) {
        wll_mem_free(mem, scratch);
        return WLL_ERR_INVALID_DATA;
      }
      memcpy(mask + out, src + in, len);
      in += len;
      out += len;
    } else {
      size_t len = (size_t)(tag - 128u) + 2u;
      if (in >= bytes || out + len > n) {
        wll_mem_free(mem, scratch);
        return WLL_ERR_INVALID_DATA;
      }
      memset(mask + out, src[in++], len);
      out += len;
    }
  }
  wll_mem_free(mem, scratch);
  return (out == n && in == bytes) ? WLL_OK : WLL_ERR_INVALID_DATA;
}

/* ---- Pattern generator ---- */

static void fill_pattern(uint8_t *buf, int w, int h, int mode,
                         uint32_t *state) {
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      const size_t i = (size_t)y * (size_t)w + (size_t)x;
      const uint32_t v = next_u32(state);
      switch (mode) {
        case 0:
          buf[i] = 0;
          break;
        case 1:
          buf[i] = (uint8_t)(v >> 24);
          break;
        case 2:
          buf[i] = (uint8_t)((v >> 30) - 2u);
          break;
        case 3:
          buf[i] = !(v & 127u) ? (uint8_t)(v >> 24) : 0;
          break;
        case 4:
          /* Extreme gradient underflow/overflow stress: 0+0-255 and 255+255-0 */
          buf[i] = ((x + y) & 1) ? 255 : 0;
          break;
        case 5:
          buf[i] = (uint8_t)((x * 3 + y * 5) & 255);
          break;
        case 6:
          buf[i] = (x < 12 || y % 19 == 0) ? (uint8_t)(v >> 24) : 128;
          break;
        default:
          buf[i] = (x == y || x + y == w) ? 254 : (uint8_t)(y & 255);
          break;
      }
    }
  }
}

/* ---- Test 1: All 4 filters encode & decode, separate & in-place, MT ---- */

static void check_filter_case(int w, int h, int mode, int workers,
                              uint32_t *state) {
  const size_t n = (size_t)w * (size_t)h;
  const size_t pad = next_u32(state) % 17u;
  uint8_t *src_raw = (uint8_t *)malloc(pad + n + 16u);
  uint8_t *exp_enc = (uint8_t *)malloc(n);
  uint8_t *got_enc_raw = (uint8_t *)malloc(pad + n + 16u);
  uint8_t *got_dec_raw = (uint8_t *)malloc(pad + n + 16u);
  assert(src_raw && exp_enc && got_enc_raw && got_dec_raw);
  memset(src_raw, 0x7d, pad + n + 16u);
  uint8_t *src = src_raw + pad;
  uint8_t *got_enc = got_enc_raw + pad;
  uint8_t *got_dec = got_dec_raw + pad;
  fill_pattern(src, w, h, mode, state);

  for (int f = 0; f < 4; ++f) {
    memset(got_enc_raw, 0x7d, pad + n + 16u);
    ref_filter(f, src, exp_enc, w, h);
    qw_opacity_filter(f, src, got_enc, w, h, workers);
    assert(memcmp(exp_enc, got_enc, n) == 0);
    for (size_t i = 0; i < pad; ++i) assert(got_enc_raw[i] == 0x7d);
    for (size_t i = 0; i < 16u; ++i) assert(got_enc[n + i] == 0x7d);

    /* Out-of-place unfilter */
    memset(got_dec_raw, 0x7d, pad + n + 16u);
    qw_opacity_unfilter(f, exp_enc, got_dec, w, h, workers);
    assert(memcmp(src, got_dec, n) == 0);
    for (size_t i = 0; i < pad; ++i) assert(got_dec_raw[i] == 0x7d);
    for (size_t i = 0; i < 16u; ++i) assert(got_dec[n + i] == 0x7d);

    /* In-place unfilter */
    memcpy(got_dec, exp_enc, n);
    qw_opacity_unfilter(f, got_dec, got_dec, w, h, workers);
    assert(memcmp(src, got_dec, n) == 0);
    for (size_t i = 0; i < pad; ++i) assert(got_dec_raw[i] == 0x7d);
    for (size_t i = 0; i < 16u; ++i) assert(got_dec[n + i] == 0x7d);

    /* Also verify ref_unfilter agrees on arbitrary residual input */
    ref_unfilter(f, src, exp_enc, w, h);
    memset(got_dec_raw, 0x7d, pad + n + 16u);
    qw_opacity_unfilter(f, src, got_dec, w, h, workers);
    assert(memcmp(exp_enc, got_dec, n) == 0);
    memcpy(got_dec, src, n);
    qw_opacity_unfilter(f, got_dec, got_dec, w, h, workers);
    assert(memcmp(exp_enc, got_dec, n) == 0);
  }
  free(src_raw);
  free(exp_enc);
  free(got_enc_raw);
  free(got_dec_raw);
}

static void test_filters(void) {
  uint32_t state = 0x51a0f31u;
  int cases = 0;
  /* Small exhaustive dimensions */
  const int ws[] = {1,  2,  3,  4,  7,  8,  9,  15, 16, 17,
                    31, 32, 33, 47, 63, 64, 65, 95, 96, 97};
  const int hs[] = {1, 2, 3, 7, 8, 9, 15, 16, 17, 31, 32, 33};
  for (size_t wi = 0; wi < sizeof(ws) / sizeof(*ws); ++wi) {
    for (size_t hi = 0; hi < sizeof(hs) / sizeof(*hs); ++hi) {
      check_filter_case(ws[wi], hs[hi], (int)((wi + hi) & 7u), 1, &state);
      ++cases;
    }
  }
  /* Narrow tall, wide flat, and large multi-threaded cases (including wavefront) */
  const int large[][2] = {{1, 513},    {513, 1},    {7, 1025},   {1025, 7},
                          {257, 259},  {512, 512},  {517, 521},  {769, 643},
                          {1024, 576}, {1025, 577}, {1280, 720}};
  const int workers[] = {1, 2, 3, 4, 8, 16};
  for (size_t i = 0; i < sizeof(large) / sizeof(*large); ++i) {
    for (size_t wi = 0; wi < sizeof(workers) / sizeof(*workers); ++wi) {
      check_filter_case(large[i][0], large[i][1], (int)((i + wi) & 7u),
                        workers[wi], &state);
      ++cases;
    }
  }
  printf("Verified %d filter encode/decode cases across all 4 filters.\n",
         cases);
}

/* ---- Test 2: qw_opacity_merge ---- */

static void test_merge(void) {
  uint32_t state = 0x99ab123u;
  const int dims[][2] = {{1, 1},    {1, 17},    {17, 1},    {15, 5},
                         {16, 5},   {17, 5},    {31, 19},   {32, 19},
                         {33, 19},  {127, 65},  {513, 257}, {1024, 513},
                         {1025, 577}};
  const size_t extra_strides[] = {0, 1, 3, 7, 16, 63};
  const int workers[] = {0, 1, 2, 4, 8, 16, 32};
  int cases = 0;

  for (size_t di = 0; di < sizeof(dims) / sizeof(*dims); ++di) {
    const int w = dims[di][0], h = dims[di][1];
    const size_t n = (size_t)w * (size_t)h;
    for (size_t si = 0; si < sizeof(extra_strides) / sizeof(*extra_strides);
         ++si) {
      const size_t stride = (size_t)w * 4u + extra_strides[si];
      const size_t pad_a = next_u32(&state) % 16u;
      const size_t pad_r = next_u32(&state) % 16u;
      const size_t rgba_bytes = (size_t)h * stride;
      uint8_t *a_raw = (uint8_t *)malloc(pad_a + n + 16u);
      uint8_t *r_raw = (uint8_t *)malloc(pad_r + rgba_bytes + 16u);
      uint8_t *ref = (uint8_t *)malloc(rgba_bytes);
      assert(a_raw && r_raw && ref);
      uint8_t *alpha = a_raw + pad_a;
      uint8_t *rgba = r_raw + pad_r;
      for (size_t i = 0; i < n; ++i) alpha[i] = (uint8_t)(next_u32(&state) >> 24);

      const int wk = workers[(di + si) % (sizeof(workers) / sizeof(*workers))];
      memset(r_raw, 0xa5, pad_r + rgba_bytes + 16u);
      for (size_t i = 0; i < rgba_bytes; ++i)
        rgba[i] = ref[i] = (uint8_t)(next_u32(&state) >> 24);
      for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
          ref[(size_t)y * stride + (size_t)x * 4u + 3u] =
              alpha[(size_t)y * (size_t)w + (size_t)x];
        }
      }
      qw_opacity_merge(wk, alpha, w, h, rgba, stride);
      assert(memcmp(rgba, ref, rgba_bytes) == 0);
      for (size_t i = 0; i < pad_r; ++i) assert(r_raw[i] == 0xa5);
      for (size_t i = 0; i < 16u; ++i) assert(rgba[rgba_bytes + i] == 0xa5);
      free(a_raw);
      free(r_raw);
      free(ref);
      ++cases;
    }
  }

  /* Invalid arguments must be safe no-ops */
  uint8_t dummy[16] = {0};
  qw_opacity_merge(1, NULL, 2, 2, dummy, 8);
  qw_opacity_merge(1, dummy, 2, 2, NULL, 8);
  qw_opacity_merge(1, dummy, 0, 2, dummy, 8);
  qw_opacity_merge(1, dummy, 2, 0, dummy, 8);
  qw_opacity_merge(1, dummy, 2, 2, dummy, 7);
  printf("Verified %d qw_opacity_merge cases (tight, odd-strided, MT).\n",
         cases);
}

/* ---- Test 3: qw_opacity_read flags, budgets, errors ---- */

static void test_read_protocol(void) {
  enum { W = 67, H = 53, N = W * H };
  uint8_t src[N], filtered[N], out[N];
  uint32_t state = 0x13579bdu;
  fill_pattern(src, W, H, 5, &state);

  wll_mem mem;
  wll_mem_init(&mem, 0);
  /* Tiny budget: raw C=0 MUST succeed with zero allocations */
  mem.budget = 1;

  for (int f = 0; f < 4; ++f) {
    ref_filter(f, src, filtered, W, H);
    uint8_t payload[1 + N + 11];
    memcpy(payload + 1, filtered, N);
    memset(payload + 1 + N, 0xee, 11);

    /* All valid Rsv (0..3 ignored per RFC 9649) and P (0..1) */
    for (unsigned rsv = 0; rsv < 4u; ++rsv) {
      for (unsigned pre = 0; pre <= 1u; ++pre) {
        payload[0] = (uint8_t)((rsv << 6) | (pre << 4) | ((unsigned)f << 2));
        memset(out, 0xcc, N);
        assert(qw_opacity_read(&mem, 4, payload, 1u + N, out, W, H) == WLL_OK);
        assert(memcmp(out, src, N) == 0);
        assert(mem.allocated == 0 && !mem.exceeded);
        /* Trailing bytes after raw payload are accepted */
        memset(out, 0xdd, N);
        assert(qw_opacity_read(&mem, 1, payload, sizeof(payload), out, W, H) ==
               WLL_OK);
        assert(memcmp(out, src, N) == 0);
      }
    }

    /* Truncated raw payload rejected */
    payload[0] = (uint8_t)((unsigned)f << 2);
    assert(qw_opacity_read(&mem, 1, payload, N, out, W, H) ==
           WLL_ERR_INVALID_DATA);
  }

  /* Invalid header bits */
  uint8_t valid_raw[1 + N];
  memset(valid_raw, 0, sizeof(valid_raw));
  for (unsigned c = 2u; c <= 3u; ++c) {
    valid_raw[0] = (uint8_t)c;
    assert(qw_opacity_read(&mem, 1, valid_raw, sizeof(valid_raw), out, W, H) ==
           WLL_ERR_INVALID_DATA);
  }
  for (unsigned pre = 2u; pre <= 3u; ++pre) {
    valid_raw[0] = (uint8_t)(pre << 4);
    assert(qw_opacity_read(&mem, 1, valid_raw, sizeof(valid_raw), out, W, H) ==
           WLL_ERR_INVALID_DATA);
  }

  /* Empty / NULL data and invalid args */
  assert(qw_opacity_read(&mem, 1, NULL, 10, out, W, H) == WLL_ERR_INVALID_DATA);
  assert(qw_opacity_read(&mem, 1, valid_raw, 0, out, W, H) ==
         WLL_ERR_INVALID_DATA);
  valid_raw[0] = 1; /* C=1 with zero-length VP8L bitstream */
  assert(qw_opacity_read(&mem, 1, valid_raw, 1, out, W, H) ==
         WLL_ERR_INVALID_DATA);
  assert(qw_opacity_read(&mem, 1, valid_raw, sizeof(valid_raw), NULL, W, H) ==
         WLL_ERR_INVALID_ARG);
  assert(qw_opacity_read(&mem, 1, valid_raw, sizeof(valid_raw), out, 0, H) ==
         WLL_ERR_INVALID_ARG);
  assert(qw_opacity_read(&mem, 1, valid_raw, sizeof(valid_raw), out, W, 0) ==
         WLL_ERR_INVALID_ARG);
  assert(qw_opacity_read(&mem, 1, valid_raw, sizeof(valid_raw), out,
                         WLL_MAX_DIMENSION + 1, H) == WLL_ERR_INVALID_ARG);
  assert(qw_opacity_read(&mem, 1, valid_raw, sizeof(valid_raw), out, W,
                         WLL_MAX_DIMENSION + 1) == WLL_ERR_INVALID_ARG);

  /* Compressed C=1 across all 4 filters + budget propagation through wll_mem */
  uint8_t sparse[N];
  fill_pattern(sparse, W, H, 3, &state);
  for (int f = 0; f < 4; ++f) {
    ref_filter(f, sparse, filtered, W, H);
    uint32_t fsize = 0;
    uint8_t *fdata = qw_encode_mask(filtered, W, H, 1, QW_MASK_DICT, &fsize);
    assert(fdata != NULL && fsize > 1);
    fdata[0] = (uint8_t)(1u | ((unsigned)f << 2));
    mem.budget = 0;
    memset(out, 0xbb, N);
    assert(qw_opacity_read(&mem, 4, fdata, fsize, out, W, H) == WLL_OK);
    assert(memcmp(out, sparse, N) == 0);
    free(fdata);
  }

  uint32_t csize = 0;
  uint8_t *cdata = qw_encode_mask(sparse, W, H, 1, QW_MASK_DICT, &csize);
  assert(cdata != NULL && csize > 1);
  stub_read_alloc_bytes = 4096;
  mem.budget = 2048;
  mem.exceeded = 0;
  assert(qw_opacity_read(&mem, 2, cdata, csize, out, W, H) == WLL_ERR_LIMIT);
  assert(mem.exceeded == 1 && mem.allocated == 0);

  mem.budget = 8192;
  mem.exceeded = 0;
  assert(qw_opacity_read(&mem, 2, cdata, csize, out, W, H) == WLL_OK);
  assert(memcmp(out, sparse, N) == 0 && mem.allocated == 0);

  /* Error propagation from qw_vp8l_mask */
  stub_read_alloc_bytes = 0;
  stub_read_status = WLL_ERR_INVALID_DATA;
  assert(qw_opacity_read(&mem, 2, cdata, csize, out, W, H) ==
         WLL_ERR_INVALID_DATA);
  stub_read_status = WLL_ERR_OUT_OF_MEMORY;
  assert(qw_opacity_read(&mem, 2, cdata, csize, out, W, H) ==
         WLL_ERR_OUT_OF_MEMORY);
  stub_read_status = WLL_OK;

  /* Worker clamping */
  assert(qw_opacity_read(&mem, 0, cdata, csize, out, W, H) == WLL_OK);
  assert(stub_last_workers == 1);
  assert(qw_opacity_read(&mem, 99, cdata, csize, out, W, H) == WLL_OK);
  assert(stub_last_workers == WLL_MAX_WORKERS);

  free(cdata);
  wll_mem_release(&mem);
  printf("Verified qw_opacity_read protocol, flags, errors and budget limits.\n");
}

/* ---- Test 4: qw_opacity_pack heuristics, immutability & determinism ---- */

static void test_pack(void) {
  /* Invalid arguments */
  uint8_t tiny[4] = {10, 20, 30, 40};
  uint32_t bytes = 99;
  assert(qw_opacity_pack(NULL, 2, 2, 1, 0, &bytes) == NULL && bytes == 0);
  assert(qw_opacity_pack(tiny, 2, 2, 1, 0, NULL) == NULL);
  bytes = 99;
  assert(qw_opacity_pack(tiny, 0, 2, 1, 0, &bytes) == NULL && bytes == 0);
  bytes = 99;
  assert(qw_opacity_pack(tiny, 2, -1, 1, 0, &bytes) == NULL && bytes == 0);
  bytes = 99;
  assert(qw_opacity_pack(tiny, WLL_MAX_DIMENSION + 1, 1, 1, 0, &bytes) == NULL &&
         bytes == 0);

  /* Small n <= 4 emits raw without modifying input */
  const int small_dims[][2] = {{1, 1}, {1, 4}, {4, 1}, {2, 2}};
  for (size_t i = 0; i < sizeof(small_dims) / sizeof(*small_dims); ++i) {
    int w = small_dims[i][0], h = small_dims[i][1];
    size_t n = (size_t)w * (size_t)h;
    uint8_t copy[4];
    memcpy(copy, tiny, n);
    uint8_t *p = qw_opacity_pack(tiny, w, h, 4, 1, &bytes);
    assert(p != NULL && bytes == n + 1u && p[0] == 0);
    assert(memcmp(p + 1, copy, n) == 0);
    assert(memcmp(tiny, copy, n) == 0);
    uint8_t dec[4];
    assert(qw_opacity_read(NULL, 1, p, bytes, dec, w, h) == WLL_OK);
    assert(memcmp(dec, copy, n) == 0);
    free(p);
  }

  /* 31 mask shapes (mirroring lossy.c check_masks) + smooth 2D gradient */
  enum { W = 517, H = 257, N = W * H };
  static uint8_t mask[N], backup[N], decoded[N];
  uint32_t seed = 0xff4131u;
  int fast_modes = 0;
  int dense_saw_gradient = 0;

  for (int k = 1; k <= 32; ++k) {
    for (int i = 0; i < N; ++i) {
      uint32_t v = next_u32(&seed) >> 8;
      unsigned a = ((v % (unsigned)k) * 13u + 19u) & 255u;
      if (k == 18 || k == 19) {
        a = (unsigned)(i & 1) * 255u;
        if (k == 19 && i == N - 1) a = 109u;
      }
      if (k == 20) a = (unsigned)((i % W) * 17 + i / W) & 255u;
      if (k == 21) a = (unsigned)((i / W) * (i / W)) & 255u;
      if (k == 22) a = (unsigned)(i % W) & 255u;
      if (k == 23) a = (v >> 16) & 255u;
      if (k >= 24 && k <= 31) {
        const int x = (i % W + 2 * W - (i / W) * (k - 27)) % W;
        a = x < 80 ? (unsigned)(x + 1) : 0u;
      }
      if (k == 32) {
        /* 2D bilinear ramp where gradient filter has zero residual */
        a = (unsigned)((i % W) * 2 + (i / W) * 3) & 255u;
      }
      mask[i] = (uint8_t)a;
    }
    memcpy(backup, mask, N);

    for (int dense = 0; dense <= 1; ++dense) {
      uint32_t b1 = 0, b16 = 0;
      uint8_t *p1 = qw_opacity_pack(mask, W, H, 1, dense, &b1);
      assert(memcmp(mask, backup, N) == 0);
      uint8_t *p16 = qw_opacity_pack(mask, W, H, 16, dense, &b16);
      assert(memcmp(mask, backup, N) == 0);
      assert(p1 && p16 && b1 > 0 && b1 <= N + 1u);
      /* Deterministic across worker counts */
      assert(b1 == b16 && memcmp(p1, p16, b1) == 0);

      if (!dense && k <= 23) fast_modes |= 1 << (p1[0] & 15);
      if (dense && (p1[0] & 15) == ((QW_OPACITY_FILTER_GRADIENT << 2) | 1))
        dense_saw_gradient = 1;

      /* Round-trip decode with 1 and 8 workers */
      assert(qw_opacity_read(NULL, 1, p1, b1, decoded, W, H) == WLL_OK);
      assert(memcmp(decoded, backup, N) == 0);
      assert(qw_opacity_read(NULL, 8, p16, b16, decoded, W, H) == WLL_OK);
      assert(memcmp(decoded, backup, N) == 0);
      free(p1);
      free(p16);
    }
  }
  /* Fast mode covers raw (0), C=1 F=0 (1), C=1 F=1 (5), C=1 F=2 (9). */
  assert(fast_modes == ((1 << 0) | (1 << 1) | (1 << 5) | (1 << 9)));
  assert(dense_saw_gradient == 1);

  /* Fallback when qw_encode_mask returns NULL or oversize (> n + 1) */
  stub_force_null = 1;
  uint32_t rbytes = 0;
  uint8_t *raw1 = qw_opacity_pack(mask, W, H, 4, 1, &rbytes);
  assert(raw1 && rbytes == N + 1u && raw1[0] == 0);
  assert(memcmp(raw1 + 1, backup, N) == 0 && memcmp(mask, backup, N) == 0);
  free(raw1);
  stub_force_null = 0;

  stub_force_oversize = 1;
  uint8_t *raw2 = qw_opacity_pack(mask, W, H, 4, 1, &rbytes);
  assert(raw2 && rbytes == N + 1u && raw2[0] == 0);
  assert(memcmp(raw2 + 1, backup, N) == 0 && memcmp(mask, backup, N) == 0);
  free(raw2);
  stub_force_oversize = 0;

  printf("Verified qw_opacity_pack across 32 mask shapes, immutability and "
         "determinism.\n");
}

/* ---- Test 5: Concurrent callers under TSan ---- */

static void concurrent_caller_job(void *ctx, size_t tid) {
  (void)ctx;
  enum { W = 640, H = 520, N = W * H };
  uint32_t seed = 0x7001u + (uint32_t)tid * 997u;
  uint8_t *src = (uint8_t *)malloc(N);
  uint8_t *dec = (uint8_t *)malloc(N);
  const size_t stride = (size_t)W * 4u + (tid & 3u) * 3u;
  uint8_t *rgba = (uint8_t *)malloc((size_t)H * stride);
  assert(src && dec && rgba);
  fill_pattern(src, W, H, (int)(tid & 7u), &seed);
  memset(rgba, (int)(0x20 + tid), (size_t)H * stride);

  wll_mem mem;
  wll_mem_init(&mem, 1u << 20);
  mem.budget = 4u << 20;

  uint32_t packed_sz = 0;
  uint8_t *packed =
      qw_opacity_pack(src, W, H, 4, (int)(tid & 1u), &packed_sz);
  assert(packed != NULL && packed_sz > 0);
  assert(qw_opacity_read(&mem, 4, packed, packed_sz, dec, W, H) == WLL_OK);
  assert(memcmp(dec, src, N) == 0);
  qw_opacity_merge(4, dec, W, H, rgba, stride);
  for (int y = 0; y < H; ++y) {
    for (int x = 0; x < W; ++x) {
      assert(rgba[(size_t)y * stride + (size_t)x * 4u + 3u] ==
             src[(size_t)y * W + (size_t)x]);
    }
  }
  free(packed);
  wll_mem_release(&mem);
  free(src);
  free(dec);
  free(rgba);
}

static void test_concurrent_callers(void) {
  qw_parallel(8, NULL, concurrent_caller_job);
  printf("Verified 8 concurrent callers running pack + read + merge.\n");
}

int main(void) {
  test_filters();
  test_merge();
  test_read_protocol();
  test_pack();
  test_concurrent_callers();
  puts("All opacity tests passed.");
  return 0;
}
