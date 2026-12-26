/* SPDX-License-Identifier: Apache-2.0 */
/* Time, size and PSNR of two libraries with the libwebp interface, on the same
 * pixels, with one thread each.
 *   cc -O2 -Iinclude benchmarks/compare_libwebp.c -o compare_libwebp -lm
 *   ./compare_libwebp [--exact] LIBRARY REFERENCE IMAGE.webp...
 * The images should be lossless WebP files. Runs alternate between the libraries and
 * the fastest of ROUNDS counts. Both libraries may change the RGB of fully transparent
 * pixels by default, and --exact makes them keep it. PSNR is over the RGBA samples of all
 * images. Without --exact it skips the RGB that nobody can see. SSIM is the mean over the
 * images of what the reference's WebPPictureDistortion() returns, in dB. */
#include <math.h>
#include <stdio.h>
#include <time.h>

#include "../tests/libwebp/api.h"

enum { ROUNDS = 7, ENC = WEBP_ENCODER_ABI_VERSION, DEC = WEBP_DECODER_ABI_VERSION };

typedef struct {
  const char *name;
  int lossless, method;
  float quality;
} Preset;

typedef struct {
  double encode, decode, bytes, error, samples, ssim;
} Total;

static double now(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return 1e3 * t.tv_sec + 1e-6 * t.tv_nsec;
}

static uint8_t *load_file(const char *path, size_t *size) {
  FILE *f = fopen(path, "rb");
  uint8_t *data = NULL;
  if (f && !fseek(f, 0, SEEK_END)) {
    *size = (size_t)ftell(f);
    rewind(f);
    data = malloc(*size + 1);
    if (data && fread(data, 1, *size, f) != *size) data = NULL;
  }
  if (f) fclose(f);
  if (!data) {
    fprintf(stderr, "cannot read %s\n", path);
    exit(1);
  }
  return data;
}

static double encode(const Api *api, const Preset *set, int exact, const uint8_t *rgba, int w, int h,
                     WebPMemoryWriter *file) {
  WebPConfig c;
  WebPPicture p;
  api->WebPConfigInitInternal(&c, 0, set->quality, ENC);
  c.lossless = set->lossless;
  c.method = set->method;
  c.exact = exact;
  api->WebPPictureInitInternal(&p, ENC);
  p.width = w;
  p.height = h;
  p.use_argb = set->lossless;
  api->WebPMemoryWriterInit(file);
  p.writer = api->WebPMemoryWrite;
  p.custom_ptr = file;
  const double start = now();
  const int ok = api->WebPPictureImportRGBA(&p, rgba, 4 * w) && api->WebPEncode(&c, &p);
  const double time = now() - start;
  api->WebPPictureFree(&p);
  if (!ok) {
    fprintf(stderr, "encoding failed: %d\n", (int)p.error_code);
    exit(1);
  }
  return time;
}

static double similarity(const Api *api, const uint8_t *a, const uint8_t *b, int w, int h) {
  WebPPicture p[2];
  float result[5] = {0};
  for (int i = 0; i < 2; ++i) {
    api->WebPPictureInitInternal(&p[i], ENC);
    p[i].use_argb = 1;
    p[i].width = w;
    p[i].height = h;
    if (!api->WebPPictureImportRGBA(&p[i], i ? b : a, 4 * w)) exit(1);
  }
  if (!api->WebPPictureDistortion(&p[0], &p[1], 1, result)) exit(1);
  api->WebPPictureFree(&p[0]);
  api->WebPPictureFree(&p[1]);
  return result[4];
}

int main(int argc, char **argv) {
  static const Preset presets[] = {
      {"lossy q75 m0", 0, 0, 75},    {"lossy q75 m4 (default)", 0, 4, 75},
      {"lossy q90 m4", 0, 4, 90},    {"lossless m0", 1, 0, 75},
      {"lossless m4 (default)", 1, 4, 75}, {"lossless m6", 1, 6, 75},
      {"lossless m6 q100", 1, 6, 100}};
  Api api[2];
  const int exact = argc > 1 && !strcmp(argv[1], "--exact");
  argc -= exact;
  argv += exact;
  if (argc < 4) {
    fprintf(stderr, "usage: compare_libwebp [--exact] LIBRARY REFERENCE IMAGE.webp...\n");
    return 1;
  }
  load_api(argv[1], &api[0]);
  load_api(argv[2], &api[1]);
  printf("%d images. Own library / reference. Decoding is of the reference's files.\n\n",
         argc - 3);
  printf("| Setting | Encode ms | Speedup | Decode ms | Speedup | Bytes | Size | PSNR dB | SSIM dB |\n");
  printf("| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |\n");
  for (size_t k = 0; k < sizeof(presets) / sizeof(*presets); ++k) {
    Total t[2] = {{0}, {0}};
    for (int i = 3; i < argc; ++i) {
      size_t size;
      int w, h;
      uint8_t *input = load_file(argv[i], &size);
      uint8_t *rgba = api[1].WebPDecodeRGBA(input, size, &w, &h);
      if (!rgba) {
        fprintf(stderr, "cannot decode %s\n", argv[i]);
        return 1;
      }
      WebPMemoryWriter file[2] = {{0}, {0}};
      double best[2] = {HUGE_VAL, HUGE_VAL}, read[2] = {HUGE_VAL, HUGE_VAL};
      const size_t row = 4 * (size_t)w, bytes = row * h;
      uint8_t *out = malloc(bytes);
      for (int r = 0; r < ROUNDS; ++r)
        for (int j = 0; j < 2; ++j) {
          const int a = (r + j) & 1;
          api[a].WebPMemoryWriterClear(&file[a]);
          best[a] = fmin(best[a], encode(&api[a], &presets[k], exact, rgba, w, h, &file[a]));
        }
      for (int r = 0; r < ROUNDS; ++r)
        for (int j = 0; j < 2; ++j) {
          const int a = (r + j) & 1;
          const double start = now();
          if (!api[a].WebPDecodeRGBAInto(file[1].mem, file[1].size, out, bytes, (int)row)) return 1;
          read[a] = fmin(read[a], now() - start);
        }
      for (int a = 0; a < 2; ++a) {
        if (!api[1].WebPDecodeRGBAInto(file[a].mem, file[a].size, out, bytes, (int)row)) return 1;
        for (size_t s = 0; s < bytes; ++s) {
          if (!exact && s % 4 < 3 && !rgba[s | 3]) continue;
          const double d = (double)out[s] - rgba[s];
          t[a].error += d * d;
          ++t[a].samples;
        }
        t[a].bytes += (double)file[a].size;
        for (size_t s = 0; !exact && s < bytes; s += 4)
          if (!rgba[s + 3] && !out[s + 3]) memcpy(out + s, rgba + s, 3);
        if (!presets[k].lossless) t[a].ssim += similarity(&api[1], rgba, out, w, h);
        t[a].encode += best[a];
        t[a].decode += read[a];
        api[a].WebPMemoryWriterClear(&file[a]);
      }
      free(out);
      free(input);
      api[1].WebPFree(rgba);
    }
    printf("| %s | %.1f / %.1f | %.1fx | %.1f / %.1f | %.2fx | %.0f / %.0f | %+.1f%% | ", presets[k].name,
           t[0].encode, t[1].encode, t[1].encode / t[0].encode, t[0].decode, t[1].decode,
           t[1].decode / t[0].decode, t[0].bytes, t[1].bytes, 100 * (t[0].bytes / t[1].bytes - 1));
    if (presets[k].lossless) printf("%s\n", t[0].error + t[1].error > 0 ? "NOT EXACT | |" : "exact | |");
    else
      printf("%.2f / %.2f | %.2f / %.2f |\n", 10 * log10(65025 * t[0].samples / t[0].error),
             10 * log10(65025 * t[1].samples / t[1].error), t[0].ssim / (argc - 3),
             t[1].ssim / (argc - 3));
    fflush(stdout);
  }
  return 0;
}
