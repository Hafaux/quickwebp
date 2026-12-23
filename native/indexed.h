/* SPDX-License-Identifier: Apache-2.0 */
/* Uses the WLL-derived encoder helpers in encode_jobs.h. See NOTICE.
 * Palette output for 17..256 colors. Index zero is a normal color and
 * the complete RGBA word is the dictionary key, even when alpha is zero. */
#include "encode_jobs.h"

typedef struct {
  uint64_t slot[4096];
  uint32_t colors[256];
  unsigned count;
} wide_palette;

static inline int wide_id(wide_palette* pal, uint32_t rgba) {
  unsigned key = (rgba * 0x1e35a7bdu) >> 20;
  for (;;) {
    const uint64_t entry = pal->slot[key];
    if (!entry) break;
    if ((uint32_t)entry == rgba) return (int)(entry >> 32) - 1;
    key = (key + 1) & 4095;
  }
  if (pal->count == 256) return -1;
  int i = pal->count++;
  pal->colors[i] = rgba;
  pal->slot[key] = ((uint64_t)(i + 1) << 32) | rgba;
  return i;
}

static int choose_wide(wide_palette* pal, const uint8_t* src, size_t stride, int w, size_t n) {
  uint32_t rnd = 0x5E3779B9u;
  unsigned active = 0, alpha = 0;
  uint32_t previous = load_rgba(src);
  for (unsigned j = 0; j < 512; j++) {
    rnd = 1664525u * rnd + 1013904223u;
    const size_t start = n * j / 512;
    const size_t pos = start + ((rnd * (n * (j + 1) / 512 - start)) >> 32);
    uint32_t v = load_rgba(src + (pos / w) * stride + (pos % w) * 4);
    if (wide_id(pal, v) < 0) return 0;
    active |= ((v >> 8) ^ v) | ((v >> 8) ^ (v >> 16));
    alpha += ((v ^ previous) >> 24) != 0;
    previous = v;
  }
  if (!(active & 255) && alpha < 8) return 0;
  /* A few shaded edges can push a mostly transparent graphic past
   * the palette limit. Probe adjacent pixels before copying dictionaries
   * and running the per-strip match search. */
  if (n >= 32768 && alpha && w >= 16) {
    const size_t h = n / w;
    for (unsigned j = 0; j < 256; j++) {
      rnd = 1664525u * rnd + 1013904223u;
      const size_t x = ((uint64_t)rnd * (w - 16 + 1)) >> 32;
      const size_t y = j * h / 256;
      const uint8_t* p = src + y * stride + 4 * x;
      for (int k = 0; k < 16; k++) {
        const uint32_t v = load_rgba(p + k * 4);
        if (k && v == load_rgba(p + (k - 1) * 4)) continue;
        if (wide_id(pal, v) < 0) return 0;
      }
    }
  }
  return 1;
}

/* Each strip uses its own dictionary. A copy never crosses a strip boundary,
 * so reassigning indices during the merge cannot invalidate a match. */
typedef struct {
  uint32_t pos, token;
} wide_copy;

typedef struct {
  uint8_t map[256];
  uint32_t green[280], dist[40];
  wide_copy* copies;
  uint8_t *index, *target;
  size_t count, used, extra, start, bits;
  int ok;
  uint64_t tail;
  wide_palette dict;
} wide_strip;

static inline void wide_literals(wide_strip* job, size_t i, size_t end) {
  const uint8_t* p = job->index;
  uint32_t* counts = job->green;
  for (; i < end; ++i) counts[p[i]]++;
}

// Match a soft outline against eight possible horizontal shifts in each
// of the previous four rows. Compare the next unmatched byte as well as
// the four-byte prefix. Verify every proposed copy with index_match.
static inline void near_mask_copy(const uint8_t* p, uint32_t v, int width, size_t pos, size_t limit,
                                   size_t* distance, size_t* length) {
  const uint8x8_t a = vdup_n_u8(v), b = vdup_n_u8(v >> 8);
  const uint8x8_t c = vdup_n_u8(v >> 16), d = vdup_n_u8(v >> 24);
  for (int y = 1; y <= 4; ++y) {
    const size_t off = (size_t)y * width + 4;
    if (off > pos) break;
    // width >= 16 keeps all lanes strictly behind p + *length.
    const uint8_t* ref = p - off;
    const uint8x8_t ab = vand_u8(vceq_u8(vld1_u8(ref), a), vceq_u8(vld1_u8(ref + 1), b));
    const uint8x8_t cd = vand_u8(vceq_u8(vld1_u8(ref + 2), c), vceq_u8(vld1_u8(ref + 3), d));
    const uint8x8_t next = vceq_u8(vld1_u8(ref + *length), vdup_n_u8(p[*length]));
    const uint8x8_t match = vand_u8(vand_u8(ab, cd), next);
    uint64_t bits = vget_lane_u64(vreinterpret_u64_u8(match), 0) & UINT64_C(0x0101010101010101);
    while (bits) {
      const size_t delta = off - (__builtin_ctzll(bits) >> 3);
      bits &= bits - 1;
      if (p[*length] != (p - delta)[*length]) continue;
      const size_t len = index_match(p, delta, limit);
      if (len > *length) {
        *distance = delta;
        *length = len;
        if (len == limit) return;
      }
    }
  }
}

// The palette path provides a fixed worst-case array (capacity = 0).
// The alpha path may start with a short, growable list. It can also
// omit the dictionary and restrict copies to the left or top neighbor.
static inline __attribute__((always_inline)) int wide_scan(wide_strip* job, int width,
                                                           uint32_t* prev, size_t capacity,
                                                           int nearby) {
  const uint8_t* s = job->index;
  const size_t n = job->count;

  size_t anchor = 0;
  for (size_t i = 1; i + 4 <= n;) {
    const uint8_t* p = s + i;
    const uint32_t v = load_rgba(p);
    const unsigned key = ((v & 0x00ffffffu) * 0x1e35a7bdu) >> 18;
    const size_t old = prev ? prev[key] : 0;
    if (prev) prev[key] = (uint32_t)i;
    const size_t limit = n - i < WLL_MAX_LENGTH ? n - i : WLL_MAX_LENGTH;
    size_t d = 0, len = 0;
    if (!((v ^ load_rgba(p - 1)) & 0x00ffffffu)) {
      d = 1;
      len = index_match(p, 1, limit);
    }
    if (i >= (size_t)width && !((v ^ load_rgba(p - width)) & 0x00ffffffu) && len < limit) {
      size_t up = index_match(p, width, limit);
      if (up > len) {
        d = width;
        len = up;
      }
    }
    if (prev && old < i && i - old <= WLL_WINDOW_SIZE &&
        !((v ^ load_rgba(s + old)) & 0x00ffffffu) && len < limit) {
      size_t off = i - old;
      size_t far = index_match(p, off, limit);
      if (far >= 3 && (!len || far > len + 1)) {
        d = off;
        len = far;
      }
    }
    if (nearby && width >= 16 && len <= 8 && len < limit)
      near_mask_copy(p, v, width, i, limit, &d, &len);
    if (!d) {
      i++;
      continue;
    }
    while (i > anchor && i > d && len < WLL_MAX_LENGTH && s[i - 1] == s[i - d - 1]) {
      --i;
      ++len;
    }
    /* Keep the first few positions and spaced anchors of longer copies.
     * Hashes only propose a distance. index_match checks the actual bytes. */
    if (prev && d > 1) {
      for (size_t q = i + 1; q < i + len && q + 4 <= n; q += q - i < 4 ? 1 : 12) {
        uint32_t x = load_rgba(s + q) & 0x00ffffffu;
        prev[(x * 0x1e35a7bdu) >> 18] = (uint32_t)q;
      }
    }
    const uint32_t plane = wll_distance_to_plane_code(width, (uint32_t)d);
    wide_literals(job, anchor, i);
    int sym, nb;
    uint32_t ext;
    wll_prefix_encode((uint32_t)len, &sym, &nb, &ext);
    job->green[256 + sym]++;
    job->extra += nb;
    wll_prefix_encode(plane, &sym, &nb, &ext);
    job->dist[sym]++;
    job->extra += nb;
    if (capacity && job->used == capacity) {
      size_t next = capacity * 2;
      if (next > n / 3) next = n / 3;
      if (next <= capacity) return 0;
      wide_copy* more = realloc(job->copies, next * sizeof(*more));
      if (!more) return 0;
      job->copies = more;
      capacity = next;
    }
    job->copies[job->used++] = (wide_copy){(uint32_t)i, ((plane - 1) << 12) | (uint32_t)len};
    i += len;
    anchor = i;
  }
  wide_literals(job, anchor, n);
  return 1;
}

static void wide_parse(wide_strip* job, int width) {
  uint32_t prev[16384] = {0};
  wide_scan(job, width, prev, 0, 0);
}
static void wide_map(wide_strip* job, const uint8_t* rgba, size_t stride, int width, size_t start) {
  uint8_t* dst = job->index;
  const uint8_t* p = rgba + (start / width) * stride;
  int x = (int)(start % width);
  size_t left = job->count;
  while (left) {
    size_t count = width - x;
    if (count > left) count = left;
    for (size_t i = 0; i < count; i++) {
      int id = wide_id(&job->dict, load_rgba(p + 4 * (x + i)));
      if (id < 0) return;
      dst[i] = (uint8_t)id;
    }
    dst += count;
    left -= count;
    x = 0;
    if (left) p += stride;
  }
  wide_parse(job, width);
  job->ok = 1;
}

static inline void put_wide_code(fast_bw* out, const wll_prefix_code* pc, int off, uint32_t value) {
  int code, nb;
  uint32_t ext;
  wll_prefix_encode(value, &code, &nb, &ext);
  const int bits = pc->len[off + code];
  fbw_put(out, pc->code[off + code] | (uint64_t)ext << bits, bits + nb);
}

static void wide_emit(wide_strip* job, const code_group* g) {
  uint32_t table[256];
  for (unsigned i = 0; i < job->dict.count; ++i) {
    unsigned v = job->map[i];
    table[i] = g->green.code[v] | ((uint32_t)g->green.len[v] << 16);
  }
  fast_bw out = {job->target, 0, (int)(job->start & 7)};
  size_t i = 0;
  const uint8_t* s = job->index;
  for (size_t k = 0;; ++k) {
    const size_t end = k == job->used ? job->count : job->copies[k].pos;
    for (; i + 4 <= end; i += 4) {
      const uint32_t a = table[s[i]], b = table[s[i + 1]], c = table[s[i + 2]], d = table[s[i + 3]];
      const uint32_t ab = (a & 65535) | ((b & 65535) << (a >> 16));
      const uint32_t cd = (c & 65535) | ((d & 65535) << (c >> 16));
      const int bits = (a >> 16) + (b >> 16);
      fbw_put_long(&out, ab | ((uint64_t)cd << bits), bits + (c >> 16) + (d >> 16));
    }
    for (; i < end; i++) {
      const uint32_t v = table[s[i]];
      fbw_put(&out, v & 65535, v >> 16);
    }
    if (k == job->used) break;
    uint32_t cp = job->copies[k].token;
    put_wide_code(&out, &g->green, 256, cp & 4095);
    put_wide_code(&out, &g->dist, 0, 1 + (cp >> 12));
    i += cp & 4095;
  }
  size_t written = (size_t)(out.p - job->target) * 8 + out.nbits;
  job->ok = written == job->bits + (job->start & 7);
  job->tail = out.acc;
}

/* Place neighboring colors next to each other before delta coding the table. */
static void wide_order(const wide_palette* pal, uint32_t* colors, uint8_t* map) {
  uint16_t pos[257] = {0};
  uint8_t keys[256];
  for (unsigned i = 0; i < pal->count; i++) {
    uint32_t v = pal->colors[i];
    unsigned key = ((v & 255) + 2 * ((v >> 8) & 255) + ((v >> 16) & 255)) >> 2;
    keys[i] = (uint8_t)key;
    pos[key + 1]++;
  }
  for (int k = 1; k < 256; k++) pos[k] += pos[k - 1];
  for (unsigned i = 0; i < pal->count; i++) {
    unsigned j = pos[keys[i]]++;
    map[i] = (uint8_t)j;
    colors[j] = pal->colors[i];
  }
}

static void write_wide_table(wll_bw* bw, const uint32_t* colors, unsigned count, int* alpha_used) {
  wll_ref palette[256];
  uint32_t last = 0, and_alpha = ~0u;
  for (unsigned i = 0; i < count; i++) {
    const uint32_t color = bgr_swap(colors[i]);
    and_alpha &= color;
    uint32_t diff = 0;
    for (int j = 0; j < 32; j += 8) diff |= (((color >> j) - (last >> j)) & 255) << j;
    palette[i] = (wll_ref){diff, 1, WLL_REF_LITERAL};
    last = color;
  }
  *alpha_used = (and_alpha >> 24) != 255;
  wll_bw_put(bw, 7, 3); /* color indexing */
  wll_bw_put(bw, count - 1, 8);
  wll_refs refs = {palette, count, 256, NULL};
  put_small_refs(bw, &refs, count, 0);
  wll_bw_put(bw, 0, 1);
}

// The mask path already holds green bytes and includes the ALPH flags.
// Only a color-indexed VP8L file needs a remap and the RIFF prefix.
static int wide_stream(wll_bw* bw, wide_strip* jobs, int parts, int workers, const uint8_t* sorted,
                       size_t limit) {
  uint32_t green[280] = {0}, dist[40] = {0}, zero[256] = {1};
  for (int j = 0; j < parts; j++) {
    wide_strip* job = jobs + j;
    for (unsigned i = 0; i < job->dict.count; i++) {
      unsigned v = job->map[i] = sorted ? sorted[job->map[i]] : i;
      green[v] += job->green[i];
    }
    for (int i = 256; i < 280; i++) green[i] += job->green[i];
    for (int i = 0; i < 40; i++) dist[i] += job->dist[i];
  }
  wll_bw_put(bw, 0, 2); /* no cache or meta codes */
  code_group g;
  code_group_init(&g, 0);
  code_group_store(bw, green, zero, zero, zero, dist, &g);
  if (bw->error) return -1;
  size_t total = wll_bw_bits(bw);
  for (int j = 0; j < parts; j++) {
    wide_strip* job = jobs + j;
    size_t bits = job->extra;
    for (unsigned i = 0; i < job->dict.count; i++)
      bits += (size_t)job->green[i] * g.green.len[job->map[i]];
    for (int i = 256; i < 280; i++) bits += (size_t)job->green[i] * g.green.len[i];
    for (int i = 0; i < 40; i++) bits += (size_t)job->dist[i] * g.dist.len[i];
    job->start = total;
    job->bits = bits;
    total += bits;
  }
  /* Every emitter may write a whole word past its last complete byte.
   * Leave a private gap and combine boundary bits only after the join.
   * A backward move can never overwrite the next strip's source. */
  const size_t payload = (total + 7) >> 3;
  if (payload >= limit) return 0;
  const size_t prefix = sorted ? 20 : 0;
  bw->packet = malloc(prefix + payload + 8 * parts);
  if (!bw->packet) return -1;
  uint8_t* base = bw->packet + prefix;
  memcpy(base, bw->buf, bw->pos);
  for (int j = 0; j < parts; j++) jobs[j].target = base + (jobs[j].start >> 3) + 8 * j;
  const code_group* group = &g;
  run_jobs(parts, workers, ^(size_t j) {
    wide_emit(jobs + j, group);
  });
  uint64_t carry = bw->acc;
  for (int j = 0; j < parts; j++) {
    wide_strip* job = jobs + j;
    if (!job->ok) return -1;
    const size_t bytes = ((job->start & 7) + job->bits) >> 3;
    if (bytes) {
      uint8_t* dst = base + (job->start >> 3);
      if (j) memmove(dst, job->target, bytes);
      dst[0] |= (uint8_t)carry;
      carry = job->tail;
    } else
      carry |= job->tail;
  }
  if (total & 7) base[payload - 1] = (uint8_t)carry;
  bw->packet_size = payload;
  return 1;
}

static int wide_output(wll_bw* bw, wide_strip* jobs, int parts, int workers, int* alpha_used) {
  wide_palette* pal = &jobs[0].dict;
  const unsigned first_count = pal->count;
  for (int j = 0; j < parts; j++) {
    wide_strip* job = jobs + j;
    if (!job->ok) return 0;
    for (unsigned i = 0; i < job->dict.count; i++) {
      int v = j ? wide_id(pal, job->dict.colors[i]) : (int)i;
      if (v < 0) return 0;
      job->map[i] = (uint8_t)v;
    }
  }
  if (pal->count <= 16) return 0;
  uint8_t sorted[256];
  uint32_t colors[256];
  wide_order(pal, colors, sorted);
  write_wide_table(bw, colors, pal->count, alpha_used);
  jobs[0].dict.count = first_count;
  return wide_stream(bw, jobs, parts, workers, sorted, SIZE_MAX);
}

static int try_wide(wll_bw* bw, const uint8_t* rgba, size_t stride, int w, int h, int* alpha_used,
                    int workers) {
  const size_t n = (size_t)w * h;
  wide_palette seed = {0};
  if (!choose_wide(&seed, rgba, stride, w, n)) return 0;
  /* A long table costs too much on small antialiased graphics. */
  if (n < 8192 && seed.count > 16) {
    unsigned changes = 0;
    for (unsigned i = 1; i < seed.count; i++)
      changes += ((seed.colors[0] ^ seed.colors[i]) >> 24) != 0;
    if (changes > seed.count / 8) return 0;
  }
  int parts = (int)((n + 32767) / 32768);
  if (parts > 16) parts = 16;
  wide_strip* jobs = wll_mem_alloc(bw->mem, parts * sizeof(*jobs));
  uint8_t* index = wll_mem_alloc(bw->mem, n);
  wide_copy* copies = wll_mem_alloc(bw->mem, (n / 3 + parts) * sizeof(*copies));
  int status = -1;
  if (!jobs || !index || !copies) goto done;
  for (int j = 0; j < parts; j++) {
    size_t start = n * j / parts;
    memset(jobs + j, 0, offsetof(wide_strip, dict));
    jobs[j].count = n * (j + 1) / parts - start;
    jobs[j].dict = seed;
    jobs[j].index = index + start;
    jobs[j].copies = copies + start / 3 + j;
  }
  run_jobs(parts, workers, ^(size_t j) {
    wide_map(jobs + j, rgba, stride, w, n * j / parts);
  });
  status = wide_output(bw, jobs, parts, workers, alpha_used);
done:
  wll_mem_free(bw->mem, copies);
  wll_mem_free(bw->mem, index);
  wll_mem_free(bw->mem, jobs);
  return status;
}
