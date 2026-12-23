/* Single-thread diagnostic. No asset downloads or third-party controls are
 * needed. Times are caller CPU nanoseconds and must not be mixed with elapsed
 * time from the separate end-to-end harness. Mac only. */
#include <assert.h>
#include <stdio.h>
#include <time.h>

#include "quicksprites.h"
#define QS_CALLER_CPU 1
#include "sprite_controls.c"

enum { DIRECT, TURN, TRANSPARENT, STACK, ONE, QUICK, APPLE_CPU, MEMCPY_CPU };
enum { PASSES = 3, ROUNDS = 7 };

typedef struct {
  qs_context* context;
  qs_plan* plan;
  qs_view target;
  int method, side, count, dim, blend;
  placement* ops;
  uint8_t* scratch;
} scene;

static uint32_t mix_seed(uint32_t* k) {
  *k ^= *k << 13;
  *k ^= *k >> 17;
  *k ^= *k << 5;
  return *k;
}

static void* allocate(size_t n) {
  void* p = calloc(n, 1);
  if (!p) abort();
  return p;
}

static void reference_pixel(uint8_t* d, const uint8_t* s, int over) {
  if (!over) {
    memcpy(d, s, 4);
    return;
  }
  if (!s[3]) return;
  const unsigned a = s[3] * 255u, b = d[3] * (255u - s[3]), den = a + b;
  for (int c = 0; c < 3; c++)
    d[c] = (uint8_t)((2 * (s[c] * a + d[c] * b) + den) / (2 * den));
  d[3] = (uint8_t)((den + 127) / 255);
}

static void draw(scene* s) {
  int status = s->method == QUICK
                   ? qs_render(s->context, s->plan, &s->target,
                               s->blend ? QS_CLEAR : QS_KEEP, 0)
                   : measure_draw(s->method == APPLE_CPU ? APPLE : ROWS, 1,
                                  s->blend, s->ops, s->count, s->side,
                                  s->target.data, s->dim, s->dim, s->scratch);
  if (status) abort();
}

static int check(scene* s, const uint8_t* ref) {
  memset(s->target.data, 0x97, s->target.length);
  draw(s);
  int changed = 0;
  for (size_t p = 0; p < s->target.length; p += 4) {
    const uint8_t* actual = s->target.data + p;
    uint8_t rgba[4];
    if (s->method == APPLE_CPU && s->blend) {
      memcpy(rgba, actual + 1, 3);
      rgba[3] = actual[0];
      actual = rgba;
    }
    changed += memcmp(actual, ref + p, 4) != 0;
  }
  if (changed && (s->method != APPLE_CPU || !s->blend)) abort();
  return changed;
}

static void run_scene(int kind, int k, int across) {
  if (kind == ONE) across = 1;
  int n = across * across;
  const int width = kind == STACK ? k * (1 + across / 2) : k * across;
  const int over = kind == TRANSPARENT || kind == STACK;
  const size_t size = (size_t)width * width * 4;
  const size_t tile = (size_t)k * k * 4;
  uint8_t* src = allocate(n * tile);
  uint8_t* argb = allocate(n * tile);
  uint8_t* ref = allocate(size);
  qs_command* ops = allocate(sizeof(*ops) * n);
  placement* jobs = allocate(sizeof(*jobs) * n);
  scene s = {.context = qs_create(1, NULL),
             .side = k,
             .count = n,
             .dim = width,
             .blend = over,
             .ops = jobs,
             .scratch = allocate(tile),
             .target = {allocate(size), size, (size_t)width * 4, width, width}};
  if (!s.context) abort();
  uint32_t seed = 440381 + k;
  for (int i = 0; i < n; ++i) {
    const int step = kind == STACK ? k / 2 : k;
    int x0 = i % across * step, y0 = i / across * step;
    int q = kind == ONE                     ? 1
            : kind == TURN || kind == STACK ? (int)(mix_seed(&seed) % 4)
                                            : 0;
    uint8_t *a = src + i * tile, *b = argb + i * tile;
    for (int y = 0; y < k; y++)
      for (int x = 0; x < k; x++) {
        int dx = 2 * x - k, dy = 2 * y - k, r = dx * dx + dy * dy;
        uint32_t color = mix_seed(&seed);
        int opacity = 3 * k * k / 4 - r;
        uint8_t* t = a + 4 * (y * k + x);
        for (int c = 0; c < 3; c++) t[c] = (uint8_t)(color >> (8 * c));
        t[3] = (uint8_t)(opacity <= 0          ? 0
                         : opacity > k * k / 4 ? 255
                                               : opacity * 1020 / (k * k));
        if (i % 4 == 0) t[3] = (uint8_t)(t[3] * 3 / 5);
        uint8_t* u = b + 4 * (y * k + x);
        *u = t[3];
        memcpy(u + 1, t, 3);
        int tx = x, ty = y;
        for (int j = 0; j < q; j++) {
          int z = k - 1 - ty;
          ty = tx;
          tx = z;
        }
        reference_pixel(ref + 4 * ((y0 + ty) * width + x0 + tx), t, over);
      }
    ops[i] = (qs_command){.src = {a, tile, (size_t)4 * k, k, k},
                          .x = x0,
                          .y = y0,
                          .sw = k,
                          .sh = k,
                          .width = k,
                          .height = k,
                          .flags = over ? QS_OVER : 0,
                          .opacity = 255,
                          .angle = q * 90};
    jobs[i] = (placement){over ? b : a, x0, y0, q};
  }
  if (qs_compile(s.context, width, width, ops, n, &s.plan)) abort();
  const int methods = kind == DIRECT ? 3 : 2;
  const char* labels[] = {"copy", "turn", "over", "layers", "single"};
  int changed[3];
  for (int j = 0; j < methods; j++) {
    s.method = j + QUICK;
    changed[j] = check(&s, ref);
  }
  int loops = 1 + 720000 / (n * k * k);
  for (int pass = 0; pass < PASSES; pass++) {
    uint64_t samples[3][ROUNDS];
    for (int r = 0; r < ROUNDS; r++) {
      int offset = (int)(mix_seed(&seed) % methods);
      for (int j = 0; j < methods; j++) {
        int id = (offset + j) % methods;
        s.method = id + QUICK;
        const uint64_t start = clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID);
        for (int repeat = 0; repeat < loops; repeat++) draw(&s);
        samples[id][r] = clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID) - start;
      }
    }
    for (int r = 0; r < ROUNDS; r++) {
      printf("%s,%d,%d,%d,%d,%d,%d", labels[kind], k, n, changed[1], pass + 1,
             r + 1, loops);
      for (int j = 0; j < methods; j++)
        printf(",%llu", (unsigned long long)samples[j][r]);
      puts(methods == 3 ? "" : ",");
    }
  }
  fflush(stdout);
  for (int j = 0; j < methods; j++) {
    s.method = j + QUICK;
    if (check(&s, ref) != changed[j]) abort();
  }
  qs_destroy(s.context);
  qs_free(s.plan);
  free(s.target.data);
  free(s.scratch);
  free(ops);
  free(jobs);
  free(ref);
  free(src);
  free(argb);
}
int main(void) {
  puts(
      "kind,side,count,differing_apple_pixels,pass,round,loops,"
      "quick_cpu_ns,vimage_cpu_ns,memcpy_cpu_ns");
  static const int sizes[] = {8, 16, 17, 24, 32, 48, 63, 64, 96, 128, 256, 512};
  for (size_t i = 0; i < sizeof(sizes) / sizeof(*sizes); i++) {
    int k = sizes[i];
    int across = k < 32 ? 256 / k : 512 / k;
    if (across < 2) across = 2;
    for (int t = DIRECT; t <= ONE; t++) run_scene(t, k, across);
  }
  return 0;
}
