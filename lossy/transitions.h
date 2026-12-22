/* Copyright 2011 Google Inc. All Rights Reserved.
 * Adapted for QuickWebP. See third_party/libwebp/COPYING and PATENTS. */
// Fold common paths through the VP8 coefficient tree into one lookup.
// The cuts are cumulative upper bounds. Each r/s pair is the new interval
// width and how far to shift after subtracting its lower bound.
typedef struct {
  uint32_t cut_zero, cut_one, cut_two, cut_four, sign_one;
  uint8_t end, s_end, r_zero, s_zero, r_one, s_one, r_two, s_two, r_three,
      s_three, r_five, s_five;
} Transition;
typedef struct {
  Transition go[3 * 128];
} Group;
typedef struct {
  Group* pos[4][16];
  Group t[4][8];
  uint16_t empty[4][3][128];
} Lookup;

_Static_assert(sizeof(Transition) == 32, "packed lookup layout");
#include <arm_neon.h>
typedef uint16x8_t R8;
typedef struct {
  uint32x4_t a, b;
} Pair;
QI R8 qsn(R8 r) { return vsubq_u16(vclzq_u16(r), vdupq_n_u16(8)); }
QI R8 qsr(R8 r, uint16_t p) {
  return vaddq_u16(vshrq_n_u16(vmulq_n_u16(vsubq_u16(r, vdupq_n_u16(1)), p), 8),
                   vdupq_n_u16(1));
}
QI R8 qsh(R8 r, R8 s) { return vshlq_u16(r, vreinterpretq_s16_u16(s)); }
QI Pair qwiden(R8 r, R8 s) {
  return (Pair){
      vshlq_u32(vmovl_u16(vget_low_u16(r)),
                vmovl_s16(vreinterpret_s16_u16(vget_low_u16(s)))),
      vshlq_u32(vmovl_high_u16(r), vmovl_high_s16(vreinterpretq_s16_u16(s)))};
}
QI Pair plus(Pair x, Pair y) {
  return (Pair){vaddq_u32(x.a, y.a), vaddq_u32(x.b, y.b)};
}
QI Pair pack(R8 a, R8 b, R8 c, R8 d) {
  R8 lo = vorrq_u16(a, vshlq_n_u16(b, 8));
  R8 hi = vorrq_u16(c, vshlq_n_u16(d, 8));
  return (Pair){vreinterpretq_u32_u16(vzip1q_u16(lo, hi)),
                vreinterpretq_u32_u16(vzip2q_u16(lo, hi))};
}
QI void store4(uint32_t* dst, uint32x4_t a, uint32x4_t b, uint32x4_t c,
               uint32x4_t d, uint32x4_t e, uint32x4_t f, uint32x4_t g,
               uint32x4_t h) {
  const uint32x4x4_t first = {
      {vzip1q_u32(a, e), vzip1q_u32(b, f), vzip1q_u32(c, g), vzip1q_u32(d, h)}};
  const uint32x4x4_t last = {
      {vzip2q_u32(a, e), vzip2q_u32(b, f), vzip2q_u32(c, g), vzip2q_u32(d, h)}};
  vst4q_u32(dst, first);
  vst4q_u32(dst + 16, last);
}
// Evaluate eight initial widths together. Split over EOB, zero, one,
// magnitude <=4, and magnitude 2. A threshold uses the high 32 bits of
// the code, so mark entries needing more than 24 shifts for scalar decode.
static void create_list(Transition* dst, const uint8_t* p, int after_zero) {
  static const uint16_t start[8] = {128, 129, 130, 131, 132, 133, 134, 135};
  R8 r = vld1q_u16(start);
  const R8 k = vdupq_n_u16(24);
#pragma clang loop unroll(disable)
  for (int j = 0; j < 128; j += 8, r = vaddq_u16(r, vdupq_n_u16(8))) {
    R8 a = after_zero ? vdupq_n_u16(0) : qsr(r, p[0]);
    R8 bs = qsn(vsubq_u16(r, a));
    R8 br = qsh(vsubq_u16(r, a), bs);
    R8 z = qsr(br, p[1]);
    R8 ds = qsn(vsubq_u16(br, z));
    R8 dr = qsh(vsubq_u16(br, z), ds);
    R8 o = qsr(dr, p[2]);
    R8 l = vsubq_u16(dr, o);
    R8 zs = qsn(z), os = qsn(o), ls = qsn(l);
    Pair zero = plus(qwiden(a, k), qwiden(z, vsubq_u16(k, bs)));
    Pair one = plus(zero, qwiden(o, vsubq_u16(vsubq_u16(k, ds), bs)));
    R8 one_s = vaddq_u16(vaddq_u16(bs, ds), os);
    R8 big_s = vaddq_u16(vaddq_u16(bs, ds), ls);
    R8 big = qsh(l, ls);
    R8 low = qsr(big, p[3]);
    R8 above = vsubq_u16(big, low);
    R8 as = qsn(above), cs = qsn(low);
    R8 two = qsr(qsh(low, cs), p[4]);
    R8 band = vsubq_u16(qsh(low, cs), two);
    R8 u = qsn(two), w = qsn(band);
    R8 v = vaddq_u16(vmaxq_u16(vaddq_u16(vmaxq_u16(w, u), cs), as), big_s);
    R8 marker = vandq_u16(vcgtq_u16(v, k), vdupq_n_u16(255));
    Pair four = plus(one, qwiden(low, vsubq_u16(k, big_s)));
    Pair cut_two = plus(one, qwiden(two, vsubq_u16(vsubq_u16(k, big_s), cs)));
    Pair sign =
        plus(zero, qwiden(vrshrq_n_u16(qsh(o, os), 1), vsubq_u16(k, one_s)));
    Pair mask = pack(a, qsn(a), vsubq_u16(qsh(z, zs), vdupq_n_u16(128)),
                     vaddq_u16(zs, bs));
    // Include the sign bit in the shift for a magnitude of one.
    Pair val = pack(qsh(o, os), vaddq_u16(one_s, vdupq_n_u16(1)), qsh(two, u),
                    vaddq_u16(vaddq_u16(big_s, cs), u));
    Pair val2 = pack(qsh(band, w), vaddq_u16(vaddq_u16(big_s, cs), w),
                     qsh(above, as), vorrq_u16(vaddq_u16(big_s, as), marker));
    store4((uint32_t*)(dst + j), zero.a, one.a, cut_two.a, four.a, sign.a,
           mask.a, val.a, val2.a);
    store4((uint32_t*)(dst + j + 4), zero.b, one.b, cut_two.b, four.b, sign.b,
           mask.b, val.b, val2.b);
  }
}
// Shared immutable transitions cover all unchanged bands. The decoder
// builds private entries only for the probabilities updated in this frame.
static Group common[4][8];
static __attribute__((constructor)) void init_common(void) {
  for (int type = 0; type < 4; ++type)
    for (int b = (type == 0); b < 8; ++b)
      for (int c = 0; c < 3; ++c) {
        create_list(common[type][b].go + 128 * c, CoeffsProba0[type][b][c],
                    !c && b != (type == 0));
      }
}
// Store final width and total shift for each sequence of four empty blocks.
static void empty_run(uint16_t t[3][128], const VP8BandProbas* data) {
  for (int c = 0; c < 3; c++) {
    const unsigned p = data->probas[c][0], z = data->probas[0][0];
    static const uint16_t start[8] = {128, 129, 130, 131, 132, 133, 134, 135};
    R8 r = vld1q_u16(start);
    for (int i = 0; i < 128; i += 8, r = vaddq_u16(r, vdupq_n_u16(8))) {
      R8 w = r, s = vdupq_n_u16(0);
#pragma clang loop unroll(full)
      for (int k = 0; k < 4; k++) {
        w = qsr(w, k ? z : p);
        R8 l = qsn(w);
        w = qsh(w, l);
        s = vaddq_u16(s, l);
      }
      vst1q_u16(&t[c][i], vorrq_u16(w, vshlq_n_u16(s, 8)));
    }
  }
}
static void build_type(const VP8Decoder* d, Lookup* t, int type) {
  Group* group[8];
  if (type != 1) empty_run(t->empty[type], &d->proba.bands[type][type == 0]);
  for (int b = (type == 0); b < 8; ++b) {
    const VP8BandProbas* data = &d->proba.bands[type][b];
    if (!memcmp(data, CoeffsProba0[type][b], sizeof(*data)))
      group[b] = &common[type][b];
    else {
      group[b] = &t->t[type][b];
      for (int c = 0; c < 3; c++) {
        Transition* dst = group[b]->go + 128 * c;
        // Only the first five probabilities affect the transition.
        if (!memcmp(data->probas[c], CoeffsProba0[type][b][c], 5))
          memcpy(dst, common[type][b].go + 128 * c, 128 * sizeof(*dst));
        else
          create_list(dst, data->probas[c], !c && b != (type == 0));
      }
    }
  }
  for (int j = (type == 0); j < 16; j++) t->pos[type][j] = group[kBands[j]];
}
static void build_table(const VP8Decoder* d, Lookup* t) {
  for (int type = 0; type < 4; ++type) build_type(d, t, type);
}
