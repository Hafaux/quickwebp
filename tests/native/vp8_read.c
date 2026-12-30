/* Fixed VP8 key frames with odd dimensions and independent RGBA checks.
 * These are synthetic inputs, stored without the surrounding RIFF. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vp8/read.c"

/* Each run of unchanged flags must accept the last code inside its
 * interval and reject the first one outside it, for every input width. */
static void check_updates(void) {
  const uint8_t pad[64] = {0};
  for (int type = 0; type < 4; ++type) {
    const uint8_t *updates = (const uint8_t *)&qw_coeff_update[type];
    for (int pair = 0; pair < 4; ++pair) {
      for (unsigned w = 128; w < 256; ++w) {
        unsigned e = qw_unchanged[4 * type + pair][w - 128];
        unsigned length = e >> 8, shift = e & 255;
        assert(length >= 128 && shift < 56);
        uint64_t edge = (uint64_t)length << (56 - shift);
        for (unsigned inside = 0; inside < 2; ++inside) {
          Range r = {pad, pad + sizeof(pad), edge - inside, w, 56, 0};
          int changed = 0;
          for (int i = 0; i < 66; ++i)
            changed |= decision(&r, updates[66 * pair + i]);
          assert(changed == !inside);
          if (inside) {
            assert(r.range == length && r.bits == 56 - (int)shift);
            assert(r.value == (edge - 1) << shift);
          }
        }
      }
    }
  }
}

static void check_empty_groups(void) {
  uint16_t entries[128];
  for (int count = 8; count <= 16; count += 8) {
    for (unsigned p = 220; p <= 255; ++p) {
      empty_table(entries, p, count);
      for (unsigned w = 128; w < 256; ++w) {
        unsigned width = w, bits = 0;
        for (int i = 0; i < count; ++i) {
          width = 1 + (((width - 1) * p) >> 8);
          while (width < 128) {
            width *= 2;
            bits++;
          }
        }
        assert(entries[w - 128] == ((width << 8) | bits));
      }
    }
  }
}

/* Compare the packed coefficient tables to individual binary decisions.
 * Testing the final coefficient isolates one token. */
static void check_prefix(void) {
  const uint8_t pad[64] = {0};
  Format fmt = {0};
  Table tab;
  const Step q = {3, 7};
  fmt.fast[1][0] = fmt.fast[1][15] = &tab;
  for (int t = 0; t < 4; ++t) {
    for (int band = 0; band < 8; ++band) {
      memcpy(fmt.prob[1][15], qw_coeff_default[t][band], 33);
      prepare_table(&tab, fmt.prob[1][15], 0);
      for (int ctx = 0; ctx < 3; ++ctx) {
        for (unsigned w = 128; w < 256; ++w) {
          const Prefix *item = &tab.state[128 * ctx + w - 128];
          uint64_t edge[] = {
              (uint64_t)(item->end >> 24) << 56,
              (uint64_t)(item->zero >> 16) << 48,
              (uint64_t)(item->sign >> 8) << 40,
              (uint64_t)(item->unit >> 8) << 40,
              (uint64_t)w << 56,
          };
          for (int i = 0; i < 5; ++i) {
            for (int j = 0; j < 2; ++j) {
              uint64_t code = edge[i] - j;
              if ((code >> 56) >= w) continue;
              Range a = {pad, pad + sizeof(pad), code, w, 56, 0}, b = a;
              int16_t fast[16] = {0}, slow[16] = {0};
              int n = read_coeff(&a, &fmt, 1, fast, q, 15, ctx);
              int ref = read_slow(&b, fmt.prob[1], slow, q, 15, ctx, 0);
              assert(n == ref && !memcmp(fast, slow, sizeof(slow)));
              assert(a.range == b.range && a.value == b.value);
              assert(a.bits == b.bits && a.next == b.next && !a.error && !b.error);
              /* The final code inside EOB still works with only the
               * interval byte left and no refill available. */
              if (!i && j) {
                a = b = (Range){pad, pad, code, w, 0, 0};
                assert(read_coeff(&a, &fmt, 1, fast, q, 15, ctx) == 15);
                assert(read_slow(&b, fmt.prob[1], slow, q, 15, ctx, 0) == 15);
                assert(a.range == b.range && a.value == b.value && a.bits == b.bits);
                assert(a.next == pad && b.next == pad && !a.error && !b.error);
              }
            }
          }
        }
      }
    }
  }
}

/* A gradient with a blue disk. Pillow 13, quality 71, method 6. */
static const uint8_t disk[] =
    "\x10\x09\x00\x9d\x01\x2a\x23\x00\x31\x00\x3e\x99\x40\x97\x48\x25"
    "\xbf\xa2\x21\x30\x15\x5d\x53\xf0\x13\x09\x40\x14\xe8\xeb\xe1\x16"
    "\x2b\x71\x5a\x94\x03\x79\x36\x07\xe8\xc6\x70\x46\x45\x95\x99\xa5"
    "\x39\xf5\x72\x6a\xd5\xfe\xf3\x63\xf9\x49\x0d\xaa\x87\x50\x84\x9c"
    "\x0a\xeb\x96\x54\xea\x1e\xcf\xf8\x6f\x33\x5b\x0f\xa9\xc2\x6f\xf1"
    "\xe0\x00\xfe\xfa\x89\x66\xfb\x3f\x2f\x44\xba\xb8\xc1\x36\x02\x66"
    "\xe5\x28\x71\x72\x08\xc0\xa1\xed\xaf\xed\x2f\x1c\x93\x7c\x0f\x8d"
    "\x1c\x66\x60\x5f\x97\x80\xa7\x8f\x36\x8a\x3e\x43\xf9\xdc\xc1\xa3"
    "\x5a\x2c\xc6\x14\x9d\x42\x02\xbc\x01\x82\x05\xaf\xce\xf0\x82\xa6"
    "\x12\xd1\x6c\x2f\xdc\x55\x45\xa1\xbf\xe8\x24\x8e\xdb\x88\xeb\x9a"
    "\xac\xce\x0e\x92\x8d\xcd\x8b\x7a\x45\x82\x14\x1c\x57\x95\x49\x8c"
    "\x31\x58\xf4\xb3\x37\x03\x77\x6a\xf2\x15\x90\x90\x6a\x65\xec\x38"
    "\x29\x82\x14\x13\x38\x66\x6c\xe7\x19\x88\x4b\xf0\xa6\xf8\xb5\x3d"
    "\x7b\x68\x05\xa0\x34\x23\x52\xcf\xd7\xc6\xa0\x80\x50\xb0\x7d\x55"
    "\xb6\x20\xac\x52\xc6\x99\x5b\x2c\x60\x00";

/* A tiled color ramp. QuickWebP 0.4.0, quality 72, four partitions. */
static const uint8_t tiles[] =
    "\xf0\x1c\x00\x9d\x01\x2a\xc1\x00\xf1\x00\x3e\x95\x46\x9e\x4c\x25"
    "\xa3\xa2\xa2\x21\x71\xcb\x38\xb0\x92\x89\x67\x6e\xdf\xf0\x2f\x40"
    "\xbc\x01\xfa\x01\x23\xef\x5b\x96\x3d\xf8\x8d\x8d\xff\x1b\xfc\xc3"
    "\x8b\x32\xbf\x06\xf0\x01\x74\xdb\xca\x97\x6d\x77\x3a\x75\x1e\xda"
    "\xb6\x92\x25\x9d\x97\x38\x95\x27\xcb\x96\x69\xee\xe6\x63\xf4\x72"
    "\x63\xf4\x72\x63\xf4\x72\x64\x6d\x47\x8e\x38\x47\x8e\x38\x44\x7c"
    "\x3b\xd7\x71\x18\x16\xc3\x8d\xd5\xea\x1c\x96\xbb\x88\xc0\xb8\x85"
    "\x0b\x01\x54\x97\xe4\x34\x97\xe3\xe7\x38\x1a\x36\xbb\xb6\xef\xc4"
    "\x69\x36\x54\x36\x4d\xd3\x81\x63\xfc\xaa\x2e\xa1\x3e\x38\xd9\x88"
    "\x52\x0e\xb8\x2e\xd1\x5f\x88\xd2\x6c\xc2\x69\x37\x9b\x8a\xfc\x46"
    "\x93\x64\xb1\xb7\x33\xc7\x81\xb2\x97\x49\x47\xf8\x19\x0b\x22\x9f"
    "\xef\xd6\xe5\x7f\x68\x11\xeb\x91\x63\x12\x2c\x7f\x81\x90\xb2\x25"
    "\xf1\x8d\x83\x26\xca\x86\xc9\xba\x70\x2c\x7f\x3a\x54\x36\x4d\xd3"
    "\x81\x71\x0a\x15\xa4\x92\x97\x49\x47\xf8\x19\x0b\x22\x9f\xef\xd6"
    "\xe6\x28\xd7\xc9\x28\xd7\xca\x8b\xf2\xa7\x8b\xf2\xa7\x8b\xe9\x40"
    "\x00\x74\x00\x00\x14\x00\x00\x1c\x00\x00\xfe\xf4\x2b\xdf\x9c\xc5"
    "\xf1\xe7\xcf\x9a\x81\x38\x94\x41\x6b\xd4\xc4\x56\x3e\x9d\xa1\xdc"
    "\xfa\x65\x45\x8e\xa8\x34\x99\x6a\x35\xa5\x8e\xd1\x30\xbc\xa1\xc1"
    "\xbe\x18\xe7\xdc\x8a\x54\x1d\x45\xf6\xbf\x9a\x3c\x75\x6c\xa2\x27"
    "\x73\x61\x6e\xc1\x75\x3a\x55\x8e\x29\x39\x84\x1a\x36\x02\xeb\xd8"
    "\x97\xc9\xed\xd7\x06\x4b\xa2\x94\x66\x53\x97\x34\xe3\x37\xff\x0c"
    "\x95\x8f\x02\x68\xac\x79\x9e\xe5\xa1\x1e\x9d\x30\x5a\x88\xdd\x37"
    "\xa0\x26\x62\x78\xd6\x04\x6d\x66\xbf\x5d\xc9\x2d\x60\x00\x23\x46"
    "\xf1\x25\x94\x2e\xb9\x78\x75\xee\xeb\x59\x28\x66\xf4\xf6\x11\xbb"
    "\x00\x00\x44\xea\x85\xe5\x68\x13\xd0\xff\x39\x05\x05\x9d\x7d\x31"
    "\x49\x75\xd6\xea\xd9\x12\x0a\x33\x7b\x93\xc2\xcc\xd0\x00\x0c\xe2"
    "\x65\x97\xbf\xea\x6e\x11\x1c\x03\x80\x00";

/* A hand-coded simple-filter frame with segment deltas and eight
 * partitions. Only the first partition has a macroblock row. */
static const uint8_t short_row[] =
    "\x36\x04\x00\x9d\x01\x2a\x25\x00\x03\x00\x3a\x09\x04\x81\xc2\xa1"
    "\xe3\xe4\x23\xb0\x18\x0c\x04\x5b\xc6\xa2\x61\xa0\xc8\x5d\x25\x93"
    "\x4e\xac\x00\x09\x13\xb9\xd4\x17\x18\x00\x00\x63\x00\x00\x00\x00"
    "\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00"
    "\xdd\x3c\x65\x47\xff\xef\xa7\xd2\xfb\xfb\xfc\x1a\x5f\xfe\xc6\xda"
    "\x10\x0d\x91\x5c\xad\x81\x48\x2b\xdc\xe3\x63\x4b\xfd\x76\xaa\xf7"
    "\xa7\xff\xb5\x39\xc7\xfe\x22\x2b\x7f\xfd\xf2\x3b\xff\x3a\x17\xfd"
    "\xe4\xc2\x22\x2f\xfa\xac\x21\x7f\xff\xfa\x7d\xe2\x97\xf1\x7f\xff"
    "\xfa\x06\xed\x35\xa5\xd5\x47\xe6\xfe\xf9\x79\x76\x2b\x56\x70\x0c"
    "\xa0\xeb\xff\x0b\x3b\xfd\x0e\xe3\xfc\x39\xbd\x7b\xc4\xff\xe5\x8b"
    "\x94\x00\x00";

/* Two small corner swatches and long runs of empty luma and chroma
 * blocks, without explicit skip flags. Pillow 13, quality 75, method 4. */
static const uint8_t sparse[] =
    "\xf0\x08\x00\x9d\x01\x2a\x81\x00\x81\x00\x3e\x91\x48\xa0\x4c\xa5"
    "\xa4\xa3\x22\x22\x19\x98\x00\xb0\x12\x09\x69\x6e\xe1\x75\x51\x03"
    "\x80\x90\xba\x5f\xc5\xd4\xd3\xc8\xb8\x49\xc1\x11\x3b\xe0\x8b\x6d"
    "\x33\xba\x9a\x80\x2b\xc4\x2e\x30\x0b\xa9\xa8\x02\xbc\x42\xe3\x00"
    "\xba\x9a\x80\x2b\xc3\xf8\xee\xb2\x7c\xb2\x4b\x00\x0e\xdb\xe0\x00"
    "\x00\x9d\xe3\x2f\xf0\x7d\x5a\x44\x17\xab\xff\x9d\x2b\xd8\xc0\xe1"
    "\x12\x86\x4d\xc0\xd6\x70\x4c\x57\x2b\xfd\x01\xda\x20\xfb\x1b\x69"
    "\xe1\xa0\xdb\x6a\xdd\xd4\x94\x6a\x31\x01\x27\x9d\xc4\xc8\x73\x5e"
    "\x37\x52\x72\x89\x9d\x23\x53\xc5\xf0\x01\xe9\x5e\x3f\xae\x50\xff"
    "\xc9\xc6\xeb\xe9\xc9\x58\xf5\xc3\x1d\xdf\x5c\x35\x52\x82\x00\x00";

/* The expected FNV-1a checksums were computed over the RGBA bytes from
 * Pillow 13. Check opaque alpha and row boundaries separately. */
static void verify(const qw_frame *frame, int jobs, size_t budget, int skip_optional,
                   uint32_t expected) {
  const size_t stride = frame->width * 4 + 13;
  const size_t size = stride * frame->height + 2;
  uint8_t *pixels = malloc(size);
  assert(pixels);
  memset(pixels, 0x37, size);
  qw_workspace mem;
  qw_workspace_init(&mem, QW_DEFAULT_CACHE_LIMIT);
  mem.budget = budget;
  mem.skip_optional = skip_optional;
  for (int pass = 0; pass < 2; ++pass) {
    assert(qw_vp8_read(&mem, jobs, frame, pixels + 1, stride, NULL) == QW_OK);
    assert(mem.allocated <= budget);
    assert(pixels[0] == 0x37 && pixels[size - 1] == 0x37);
    uint32_t hash = UINT32_C(2166136261);
    for (int y = 0; y < frame->height; ++y) {
      const uint8_t *p = pixels + 1 + y * stride;
      size_t x = 0;
      for (; x < (size_t)frame->width * 4; ++x) {
        if ((x & 3) == 3) assert(p[x] == 255);
        hash = (hash ^ p[x]) * UINT32_C(16777619);
      }
      for (; x < stride; ++x) assert(p[x] == 0x37);
    }
    assert(hash == expected);
  }
  qw_workspace_clear(&mem);
  assert(mem.allocated == 0);
  free(pixels);
}

static void check(const uint8_t *src, size_t size, int w, int h, uint32_t expected) {
  qw_frame frame = {.image = src, .size = size, .width = w, .height = h};
  verify(&frame, 1, QW_DEFAULT_MAX_WORKSPACE_BYTES, 0, expected);
  verify(&frame, 12, QW_DEFAULT_MAX_WORKSPACE_BYTES, 0, expected);
  /* Force the tiled image to retain only one row of macroblocks. */
  verify(&frame, 8, 18 << 10, 1, expected);

  /* Leave additional zero bytes in the last arithmetic partition to
   * exercise fast lookahead and its small-memory counterpart. */
  uint8_t padded[8192] = {0};
  assert(size < sizeof(padded));
  memcpy(padded, src, size);
  frame.image = padded;
  frame.size = sizeof(padded);
  verify(&frame, 6, QW_DEFAULT_MAX_WORKSPACE_BYTES, 0, expected);
  verify(&frame, 6, QW_DEFAULT_MAX_WORKSPACE_BYTES, 1, expected);

  uint8_t *out = malloc((size_t)w * h * 4);
  assert(out);
  qw_workspace mem;
  qw_workspace_init(&mem, 0);
  mem.budget = 1;
  assert(qw_vp8_read(&mem, 12, &frame, out, w * 4, NULL) == QW_ERR_LIMIT);
  assert(!mem.allocated);
  mem.budget = QW_DEFAULT_MAX_WORKSPACE_BYTES;
  mem.exceeded = 0;
  frame.image = src;
  const size_t cuts[] = {0, 9, 10, size / 2, size - 12};
  for (size_t i = 0; i < sizeof(cuts) / sizeof(*cuts); ++i) {
    frame.size = cuts[i];
    assert(qw_vp8_read(&mem, 12, &frame, out, w * 4, NULL) == QW_ERR_INVALID_DATA);
    assert(!mem.allocated);
  }
  frame.size = size;
  assert(qw_vp8_read(&mem, 12, &frame, out, w * 4, NULL) == QW_OK);
  assert(!mem.allocated);
  free(out);
}

int main(void) {
  check_updates();
  check_empty_groups();
  check_prefix();
  check(sparse, sizeof(sparse) - 1, 129, 129, UINT32_C(0x3d4428c2));
  check(disk, sizeof(disk) - 1, 35, 49, UINT32_C(0xd727bd64));
  check(tiles, sizeof(tiles) - 1, 193, 241, UINT32_C(0xd30d84aa));
  check(short_row, sizeof(short_row) - 1, 37, 3, UINT32_C(0x1c7b05b4));
  puts("Verified VP8 probability tables, color, partitions, row boundaries and limits.");
  return 0;
}
