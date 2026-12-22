/* SPDX-License-Identifier: Apache-2.0
 * Included by sprite_checks.c. Walk the full destination, including
 * transparent corners. Never use the renderer's interval calculation,
 * vector filter, sample map, or packed-frame addressing. */
#ifndef QS_RESAMPLE_CHECKS_H
#define QS_RESAMPLE_CHECKS_H

static void reference_sample(qs_view image, double a, double b, int bilinear,
                             int clamp, uint8_t* result) {
  memset(result, 0, 4);
  if (!bilinear) {
    if (a >= 0 && b >= 0 && a < image.width && b < image.height)
      memcpy(result, at(image, (int)a, (int)b), 4);
    return;
  }
  a -= 0.5;
  b -= 0.5;
  int i = (int)floor(a), j = (int)floor(b);
  uint64_t fx = (uint64_t)((a - i) * 256. + .5);
  uint64_t fy = (uint64_t)((b - j) * 256. + .5);
  uint64_t sum = 0, rgb[3] = {0, 0, 0};
  for (int dy = 0; dy <= 1; dy++)
    for (int dx = 0; dx <= 1; dx++) {
      int x = i + dx, y = j + dy;
      if (clamp) {
        x = x < 0 ? 0 : x >= image.width ? image.width - 1 : x;
        y = y < 0 ? 0 : y >= image.height ? image.height - 1 : y;
      }
      if (x < 0 || y < 0 || x >= image.width || y >= image.height) continue;
      const uint8_t* p = at(image, x, y);
      uint64_t weight = p[3] * (dx ? fx : 256 - fx) * (dy ? fy : 256 - fy);
      sum += weight;
      for (int k = 0; k < 3; k++) rgb[k] += p[k] * weight;
    }
  result[3] = (uint8_t)((sum + 32768) / 65536);
  if (result[3])
    for (int k = 0; k < 3; k++)
      result[k] = (uint8_t)((2 * rgb[k] + sum) / (2 * sum));
}

static int resampling(qs_context* serial, qs_context* pool) {
  const int sizes[][2] = {{1, 1},   {1, 27},  {17, 1},  {2, 2},
                          {3, 5},   {5, 3},   {7, 8},   {16, 17},
                          {37, 19}, {19, 52}, {59, 41}, {93, 7}};
  const double angles[] = {0,
                           1.e-200,
                           1.e-12,
                           0.03125,
                           16.,
                           45.,
                           89.99999999999999,
                           90.,
                           90.00000000000001,
                           92.5,
                           135.,
                           179.999999999998,
                           180.,
                           194.25,
                           225.,
                           269.99999999999,
                           270.,
                           270.00000000001,
                           298.,
                           314.75,
                           339.,
                           359.99999999999994};
  int calls = 0;
  size_t points = 0;
  for (size_t t = 0; t < sizeof(sizes) / sizeof(*sizes); ++t) {
    const int w = sizes[t][0], h = sizes[t][1];
    for (int storage = 0; storage < 3; ++storage) {
      const int turn = storage == 2;
      const int x0 = storage ? (int)(t % 4) : 0,
                y0 = storage ? (int)((t + 1) % 5) : 0;
      const int sw = w + x0 + (storage ? (int)(t % 3) : 0);
      const int sh = h + y0 + (storage ? (int)(t % 2) : 0);
      qs_view original = buffer(sw, sh, 7),
              packed = buffer(turn ? h : w, turn ? w : h, 3);
      memset(original.data, 0, original.length);
      populate(packed);
      for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
          memcpy(at(original, x + x0, y + y0),
                 at(packed, turn ? h - 1 - y : x, turn ? x : y), 4);
      for (size_t a = 0; a < sizeof(angles) / sizeof(*angles); a++) {
        const double angle = angles[a];
        const int right =
            angle == 0 || angle == 90 || angle == 180 || angle == 270;
        double c = cos(angle * (3.14159265358979323846 / 180.));
        double s = sin(angle * (3.14159265358979323846 / 180.));
        if (right) {
          c = round(c);
          s = round(s);
        }
        for (int variant = 0; variant < 8; variant++) {
          const int fx = (variant & 2) != 0, fy = (variant & 4) != 0;
          const int over = (a + variant + t + storage) & 1;
          int tw = 1 + (int)(random_u() % 79), th = 1 + (int)(random_u() % 73);
          if ((a + variant) % 5 == 0) {
            tw = sw;
            th = sh;
          }
          if (variant == 1 && t % 2 == 0) tw = 1;
          if (variant == 5 && t % 2 == 1) th = 1;
          int ow = (int)ceil(fabs(c) * tw + fabs(s) * th);
          int oh = (int)ceil(fabs(c) * th + fabs(s) * tw);
          int dx = (int)(random_u() % 9) - 5, dy = (int)(random_u() % 7) - 4;
          int dw = ow + 1, dh = oh + 1;
          int filter = variant & 1;
          qs_command op = draw(packed, dx, dy, 0);
          op.angle = angle;
          op.sw = sw;
          op.sh = sh;
          op.width = tw;
          op.height = th;
          op.sx = x0;
          op.sy = y0;
          op.flags = (storage ? QS_FRAME : 0) | (turn ? QS_STORED_90 : 0) |
                     (filter ? QS_LINEAR : 0) | (over ? QS_OVER : 0) |
                     (fx ? QS_FLIP_X : 0) | (fy ? QS_FLIP_Y : 0);
          op.opacity = variant == 3 ? 124 : variant == 4 ? 0 : 255;
          qs_view expected = buffer(dw, dh, 5), out = buffer(dw, dh, 5);
          populate(expected);
          uint8_t* before = malloc(out.length);
          assert(before);
          memcpy(before, expected.data, out.length);
          const int smooth = filter && !(right && tw == sw && th == sh);
          for (int y = 0; y < dh; y++)
            for (int x = 0; x < dw; x++) {
              if (x < dx || y < dy || x >= dx + ow || y >= dy + oh) continue;
              double u = (x - dx) + .5 - ow / 2., v = (y - dy) + .5 - oh / 2.;
              double ax =
                  (u * c + v * s) * ((double)sw / tw) * (fx ? -1 : 1) + sw / 2.;
              double ay =
                  (v * c - u * s) * ((double)sh / th) * (fy ? -1 : 1) + sh / 2.;
              uint8_t sample[4];
              reference_sample(original, ax, ay, smooth, right, sample);
              pixel(at(expected, x, y), sample, over, op.opacity);
              ++points;
            }
          qs_plan* plan = NULL;
          assert(qs_compile(serial, dw, dh, &op, 1, &plan) == QS_OK);
          for (int pass = 0; pass < 2; pass++) {
            if (pass) qs_cache_samples(plan, 1u << 20);
            memcpy(out.data, before, out.length);
            assert(qs_render(pass ? pool : serial, plan, &out, QS_KEEP, 0) ==
                   QS_OK);
            if (memcmp(expected.data, out.data, out.length)) {
              fprintf(
                  stderr,
                  "resampling storage %d, original %dx%d, packed %dx%d, resize "
                  "%dx%d, angle %.17g, offset (%d,%d), flags %d, pass %d\n",
                  storage, sw, sh, w, h, tw, th, angle, dx, dy, op.flags, pass);
              same(expected, out);
            }
            calls++;
          }
          qs_free(plan);
          free(before);
          drop(expected);
          drop(out);
        }
      }
      drop(original);
      drop(packed);
    }
  }
  printf("Passed %d resampled draws over %zu reference points\n", calls,
         points);
  return calls;
}
#endif
