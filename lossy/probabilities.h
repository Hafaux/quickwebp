/* Copyright 2011 Google Inc. All Rights Reserved.
 * Adapted for QuickWebP. See third_party/libwebp/COPYING and PATENTS. */
// Every frame carries 1,056 update flags. Most are zero. Precompute
// the range and normalization shift after eleven consecutive zero bits.
// The interval starts at zero, so a single threshold verifies the shortcut.
#define VP8ParseProba OriginalProba
#include "src/dec/tree_dec.c"
#undef VP8ParseProba

enum { LISTS = NUM_TYPES * NUM_BANDS * NUM_CTX };
static uint16_t jumps[LISTS][128], skip8[LISTS / 8][128];
static __attribute__((constructor)) void init_jumps(void) {
  const uint8_t* src = (const uint8_t*)CoeffsUpdateProba;
  for (int i = 0; i < LISTS; ++i, src += 11)
    for (unsigned j = 0; j < 128; ++j) {
      unsigned r = 128 + j, shift = 0;
      for (int k = 0; k < 11; k++) {
        unsigned a = 1 + (((r - 1) * src[k]) >> 8);
        unsigned n = __builtin_clz(a) - 24;
        r = a << n;
        shift += n;
      }
      jumps[i][j] = (shift << 8) | r;
    }
  for (int n = 0; n < LISTS; n += 8) {
    for (int j = 0; j < 128; j++) {
      int r = 128 + j, s = 0;
      for (int k = n; k < n + 8; k++) {
        unsigned jump = jumps[k][r - 128];
        r = jump & 255;
        s += jump >> 8;
      }
      skip8[n / 8][j] = r + (s << 8);
    }
  }
}
// Once a fair decision makes the width even, subsequent fair decisions
// retain that width. The high seven bits of the quotient are the literal.
static inline uint8_t literal8(VP8BitReader* br) {
  const unsigned head = VP8GetBit(br, 128, "global-header");
  if (br->bits >= 7) {
    const unsigned r = br->range + 1;
    const unsigned n = br->bits - 7;
    const unsigned v = (unsigned)(br->value >> n) / r;
    br->bits = n;
    br->value -= (uint64_t)(v * r) << n;
    return head * 128 + v;
  }
  return head * 128 + VP8GetValue(br, 7, "global-header");
}
void VP8ParseProba(VP8BitReader* const br, VP8Decoder* const d) {
  VP8Proba* proba = &d->proba;
  _Static_assert(sizeof(proba->bands) == sizeof(CoeffsProba0), "layout");
  memcpy(proba->bands, CoeffsProba0, sizeof(proba->bands));
  uint8_t* dst = (uint8_t*)proba->bands;
  const uint8_t* src = (const uint8_t*)CoeffsUpdateProba;
  for (int i = 0; i < LISTS; ++i, src += 11, dst += 11) {
    if (!(i & 7)) {
      unsigned code = skip8[i / 8][br->range - 127];
      int rem = br->bits - (int)(code >> 8);
      if (rem >= 0 && br->value >> rem < (code & 255u)) {
        br->range = (code & 255u) - 1;
        br->bits = rem;
        i += 7;
        src += 7 * 11;
        dst += 7 * 11;
        continue;
      }
    }
    unsigned skip = jumps[i][br->range - 127];
    int bits = br->bits - (int)(skip >> 8);
    if (bits >= 0 && br->value >> bits < (skip & 255u)) {
      br->range = (skip & 255u) - 1;
      br->bits = bits;
      continue;
    }
    for (int k = 0; k < 11; ++k)
      if (VP8GetBit(br, src[k], "global-header")) dst[k] = literal8(br);
  }
  for (int t = 0; t < 4; t++)
    for (int k = 0; k < 17; k++)
      proba->bands_ptr[t][k] = proba->bands[t] + kBands[k];
  d->use_skip_proba = VP8GetBit(br, 128, "global-header");
  if (d->use_skip_proba) d->skip_p = literal8(br);
}
