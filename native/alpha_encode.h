/* SPDX-License-Identifier: Apache-2.0 */
#ifndef QW_ALPHA_COPY_LIMIT
#define QW_ALPHA_COPY_LIMIT 32768
#endif
_Static_assert(QW_ALPHA_COPY_LIMIT > 0, "positive initial mask capacity");

// Sampling can only nominate a palette. Check every alpha value before
// packing each row, including tails and rare values outside the sample.
static uint8_t* map_alpha(const uint8_t* s, int w, int h, uint32_t* pal, unsigned* count,
                          int* stride) {
  size_t n = (size_t)w * h;
  uint8_t lookup[256];
  memset(lookup, 255, sizeof(lookup));
  unsigned m = 0;
  uint32_t rnd = 0x94b8253;
  for (unsigned j = 0; j < 256; j++) {
    rnd = 1664525u * rnd + 1013904223u;
    size_t i = (rnd * n) >> 32;
    unsigned v = s[i];
    if (lookup[v] == 255) {
      if (m == 16) return NULL;
      pal[m] = v << 8;
      lookup[v] = m++;
    }
  }
  if (m == 1) {
    size_t i = 0;
    while (i < n && s[i] == (pal[0] >> 8)) ++i;
    if (i == n) return NULL;
    pal[m] = s[i] << 8;
    lookup[s[i]] = m++;
  }
  uint8_t* idx = malloc(n);
  if (!idx) return NULL;
  if (m == 2) {
    size_t i = 0;
    uint8x16_t match = vdupq_n_u8(255);
    uint8x16_t zero = vdupq_n_u8(pal[0] >> 8), one = vdupq_n_u8(pal[1] >> 8);
    for (; i + 16 <= n; i += 16) {
      uint8x16_t v = vld1q_u8(s + i);
      uint8x16_t mapped = vceqq_u8(v, one);
      match = vandq_u8(match, vorrq_u8(mapped, vceqq_u8(v, zero)));
      vst1q_u8(idx + i, vshrq_n_u8(mapped, 7));
    }
    if (vminvq_u8(match) != 255) goto reject;
    for (; i < n; i++)
      if ((idx[i] = lookup[s[i]]) == 255) goto reject;
    bundle_indices(idx, w, h, 1);
  } else {
    for (size_t i = 0; i < n; i++)
      if ((idx[i] = lookup[s[i]]) == 255) goto reject;
    if (m <= 4)
      bundle_indices(idx, w, h, 2);
    else
      bundle_indices(idx, w, h, 4);
  }
  int ratio = m == 2 ? 8 : m <= 4 ? 4 : 2;
  *stride = (w + ratio - 1) / ratio;
  *count = m;
  return idx;
reject:
  free(idx);
  return NULL;
}
static int scan_mask(wide_strip* job, int w, size_t capacity) {
  uint32_t prev[16384] = {0};
  return wide_scan(job, w, prev, capacity, 0);
}

uint8_t* qw_encode_mask(uint8_t* alpha, int w, int h, int workers, qw_mask_search search,
                        uint32_t* bytes) {
  const size_t n = (size_t)w * h;
  wll_bw bw;
  if (!wll_bw_init(&bw, 1024, NULL)) return NULL;
  if (!memcmp(alpha, alpha + 1, n - 1)) {
    // ALPH flags, no transforms/cache/meta codes, one literal in each
    // of the five Huffman trees. No pixel payload is necessary.
    wll_bw_put(&bw, 1, 8);
    wll_bw_put(&bw, 0, 3);
    int val = *alpha;
    if (val <= 1)
      wll_bw_put(&bw, 1 | (val << 3), 4);
    else
      wll_bw_put(&bw, 5 | (val << 3), 11);
    wll_bw_put(&bw, 0x1111, 16);
    wll_bw_flush(&bw);
    uint8_t* one = !bw.error && bw.pos <= n ? malloc(bw.pos) : NULL;
    if (one) {
      *bytes = (uint32_t)bw.pos;
      memcpy(one, bw.buf, bw.pos);
    }
    wll_bw_free(&bw);
    return one;
  }
  unsigned count = 0;
  uint32_t palette[16];
  uint8_t* packed = n >= 1024 ? map_alpha(alpha, w, h, palette, &count, &w) : NULL;
  size_t len = (size_t)w * h;
  if (packed) {
    alpha = packed;
    uint8_t seen[256] = {0};
    unsigned kinds = 0;
    for (unsigned i = 0; i < 256; i++) {
      uint8_t v = packed[(i * len) >> 8];
      kinds += !seen[v];
      seen[v] = 1;
    }
    // Packed bytes have their own distribution. Keep the dictionary
    // for repeating patterns with only a few distinct byte values.
    search = kinds >= 32 || (search != QW_MASK_DICT && kinds >= 16) ? QW_MASK_LOCAL : QW_MASK_DICT;
  }
  // Logical strips are independent of thread count. Avoid reserving
  // worst-case space on large sparse masks. Grow each list as needed.
  int parts = (int)((len + 131071) / 131072);
  if (parts > 8) parts = 8;
  wide_strip* jobs = malloc(parts * sizeof(*jobs));
  uint8_t* packet = NULL;
  if (!jobs) goto done;
  run_jobs(parts, workers, ^(size_t j) {
    wide_strip* job = jobs + j;
    memset(job, 0, offsetof(wide_strip, dict));
    const size_t start = len * j / parts;
    job->count = len * (j + 1) / parts - start;
    job->dict.count = 256;
    job->index = alpha + start;
    size_t max_copies = job->count / 3 + 1;
    size_t capacity = max_copies > QW_ALPHA_COPY_LIMIT ? QW_ALPHA_COPY_LIMIT : max_copies;
    job->copies = malloc(capacity * sizeof(*job->copies));
    if (!job->copies) return;
    if (search == QW_MASK_NEAR)
      job->ok = wide_scan(job, w, NULL, capacity, 1);
    else if (search == QW_MASK_LOCAL)
      job->ok = wide_scan(job, w, NULL, capacity, 0);
    else
      job->ok = scan_mask(job, w, capacity);
  });
  for (int j = 0; j < parts; j++)
    if (!jobs[j].ok) goto done;
  wll_bw_put(&bw, 1, 8);
  if (packed) {
    int flag;
    write_wide_table(&bw, palette, count, &flag);
  } else
    wll_bw_put(&bw, 0, 1);
  if (wide_stream(&bw, jobs, parts, workers, NULL, n + 1) > 0) {
    packet = bw.packet;
    bw.packet = NULL;
    *bytes = (uint32_t)bw.packet_size;
  }
done:
  if (jobs)
    for (int j = 0; j < parts; j++) free(jobs[j].copies);
  free(packed);
  free(jobs);
  wll_bw_free(&bw);
  return packet;
}
