/* SPDX-License-Identifier: Apache-2.0 */
/* YUV 4:2:0 that looks right after decoding. Averaged chroma changes the
 * brightness next to color edges. This compares what a decoder with the usual
 * smooth upsampling will show with the source, and moves the errors back into the
 * planes: brightness into the luma of each pixel, color into the chroma cells. */
#include <math.h>
#include <stdlib.h>

#include "compat.h"

enum { ROUNDS = 5, LEVELS = 1024 };

typedef struct {
  int width, height, half, rows;
  const uint8_t *rgba;
  float *y, *u, *v; /* the planes with fractions */
  float *du, *dv, *weight;
  float light[256];         /* linear light of an 8-bit value */
  float tone[LEVELS + 1];   /* and back, with interpolation */
} Sharp;

static float to_light(const Sharp *s, float value) {
  const float v = value <= 0 ? 0 : value >= 255 ? 255 : value;
  const int i = v >= 255 ? 254 : (int)v;
  return s->light[i] + (v - (float)i) * (s->light[i + 1] - s->light[i]);
}

/* The table is indexed by the square root of the light, where it is smooth. */
static float to_tone(const Sharp *s, float light) {
  const float v = sqrtf(light <= 0 ? 0 : light >= 1 ? 1 : light) * LEVELS;
  const int i = v >= LEVELS ? LEVELS - 1 : (int)v;
  return s->tone[i] + (v - (float)i) * (s->tone[i + 1] - s->tone[i]);
}

/* The chroma that a decoder computes for a pixel. */
static float smooth(const float *plane, const Sharp *s, int x, int y) {
  const int cx = x / 2, cy = y / 2;
  const int nx = qwc_clamp(x & 1 ? cx + 1 : cx - 1, 0, s->half - 1);
  const int ny = qwc_clamp(y & 1 ? cy + 1 : cy - 1, 0, s->rows - 1);
  const float *near = plane + (size_t)cy * s->half, *far = plane + (size_t)ny * s->half;
  return (9 * near[cx] + 3 * (near[nx] + far[cx]) + far[nx]) * (1 / 16.f);
}

static float brightness(const Sharp *s, float r, float g, float b) {
  return to_tone(s, .2126f * to_light(s, r) + .7152f * to_light(s, g) + .0722f * to_light(s, b));
}

/* Returns the mean change of the luma. */
static double refine(Sharp *s) {
  const size_t cells = (size_t)s->half * s->rows;
  for (size_t i = 0; i < cells; ++i) s->du[i] = s->dv[i] = s->weight[i] = 0;
  double change = 0;
  for (int y = 0; y < s->height; ++y)
    for (int x = 0; x < s->width; ++x) {
      const uint8_t *in = s->rgba + 4 * ((size_t)y * s->width + x);
      /* Invisible pixels must not influence the others. */
      if (!in[3]) continue;
      float *luma = s->y + (size_t)y * s->width + x;
      const float l = 1.16438356f * (*luma - 16);
      const float u = smooth(s->u, s, x, y) - 128, v = smooth(s->v, s, x, y) - 128;
      float shown[3] = {l + 1.59602678f * v, l - .39176229f * u - .81296764f * v,
                        l + 2.01723214f * u};
      for (int c = 0; c < 3; ++c) shown[c] = shown[c] < 0 ? 0 : shown[c] > 255 ? 255 : shown[c];
      const float d = brightness(s, in[0], in[1], in[2]) -
                      brightness(s, shown[0], shown[1], shown[2]);
      const float step = d * (219 / 255.f), before = *luma;
      *luma = fminf(fmaxf(before + step, 0), 255);
      change += fabsf(*luma - before);
      const float r = in[0] - shown[0], g = in[1] - shown[1], b = in[2] - shown[2];
      const size_t cell = (size_t)(y / 2) * s->half + x / 2;
      s->du[cell] += (-.1482f * r - .2910f * g + .4392f * b) * in[3];
      s->dv[cell] += (.4392f * r - .3678f * g - .0714f * b) * in[3];
      s->weight[cell] += in[3];
    }
  for (size_t i = 0; i < cells; ++i) {
    if (!(s->weight[i] > 0)) continue;
    s->u[i] = fminf(fmaxf(s->u[i] + s->du[i] / s->weight[i], 0), 255);
    s->v[i] = fminf(fmaxf(s->v[i] + s->dv[i] / s->weight[i], 0), 255);
  }
  return change / ((double)s->width * s->height);
}

static void load(float *to, const uint8_t *from, int stride, int width, int height) {
  for (int y = 0; y < height; ++y)
    for (int x = 0; x < width; ++x) to[(size_t)y * width + x] = from[(ptrdiff_t)y * stride + x];
}

static void store(const float *from, uint8_t *to, int stride, int width, int height) {
  for (int y = 0; y < height; ++y)
    for (int x = 0; x < width; ++x)
      to[(ptrdiff_t)y * stride + x] = (uint8_t)(from[(size_t)y * width + x] + .5f);
}

int qwc_sharpen(const uint8_t *rgba, WebPPicture *p) {
  Sharp s = {.width = p->width, .height = p->height, .half = (p->width + 1) / 2,
             .rows = (p->height + 1) / 2, .rgba = rgba};
  const size_t pixels = (size_t)s.width * s.height, cells = (size_t)s.half * s.rows;
  float *memory = malloc((pixels + 5 * cells) * sizeof(float));
  if (!memory) return 0;
  s.y = memory;
  s.u = s.y + pixels;
  s.v = s.u + cells;
  s.du = s.v + cells;
  s.dv = s.du + cells;
  s.weight = s.dv + cells;
  for (int i = 0; i < 256; ++i) s.light[i] = (float)pow(i / 255., 2.2);
  for (int i = 0; i <= LEVELS; ++i)
    s.tone[i] = (float)(255 * pow((double)i / LEVELS, 2 / 2.2));
  load(s.y, p->y, p->y_stride, s.width, s.height);
  load(s.u, p->u, p->uv_stride, s.half, s.rows);
  load(s.v, p->v, p->uv_stride, s.half, s.rows);
  for (int i = 0; i < ROUNDS && refine(&s) > .02; ++i) {}
  store(s.y, p->y, p->y_stride, s.width, s.height);
  store(s.u, p->u, p->uv_stride, s.half, s.rows);
  store(s.v, p->v, p->uv_stride, s.half, s.rows);
  free(memory);
  return 1;
}
