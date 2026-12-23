/* One Darwin process per operation and codec. Keep the validation buffer
 * outside the memory sample. This tool is only used on benchmark fixtures. */
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>

static void check(int ok, const char* message) {
  if (!ok) {
    fprintf(stderr, "%s\n", message);
    exit(1);
  }
}

static long peak(void) {
  struct rusage u;
  check(!getrusage(RUSAGE_SELF, &u), "getrusage failed");
  return u.ru_maxrss;  // Bytes on Darwin.
}

static uint8_t* load(const char* path, size_t bytes) {
  FILE* f = fopen(path, "rb");
  uint8_t* p = malloc(bytes);
  check(f && p && fread(p, 1, bytes, f) == bytes && fgetc(f) == EOF,
        "Couldn't read the whole fixture");
  fclose(f);
  return p;
}

int main(int argc, char** argv) {
  check(argc == 11,
        "footprint dylib encode|decode mode threads w h bytes input expected runs");
  const int writing = !strcmp(argv[2], "encode");
  const int mode = atoi(argv[3]), threads = atoi(argv[4]);
  const int w = atoi(argv[5]), h = atoi(argv[6]), runs = atoi(argv[10]);
  const size_t n = strtoull(argv[7], NULL, 10);
  check((writing || !strcmp(argv[2], "decode")) && w > 0 && h > 0 &&
            w <= 16383 && h <= 16383 && n && runs >= 2,
        "Invalid parameters");
  const size_t bytes = (size_t)w * h * 4;
  uint8_t* src = load(argv[8], writing ? bytes : n);
  uint8_t* out = NULL;
  if (!writing) {
    out = malloc(bytes);
    check(out != NULL, "Output allocation failed");
    memset(out, 0x5a, bytes);
  }
  long before = peak();
  void* lib = dlopen(argv[1], RTLD_LOCAL | RTLD_NOW);
  if (!lib) check(0, dlerror());
  const int quick = dlsym(lib, "qw_create") != NULL;
  void* (*create)(int) = dlsym(lib, quick ? "qw_create" : "create");
  void (*destroy)(void*) = dlsym(lib, quick ? "qw_destroy" : "destroy");
  size_t (*encode)(void*, int, const uint8_t*, int, int, uint8_t**) =
      dlsym(lib, quick ? "qw_encode_image" : "encode_image");
  void (*release)(int, uint8_t*) = dlsym(lib, quick ? "qw_release_image" : "release_image");
  int (*decode)(void*, int, const uint8_t*, size_t, int, int, uint8_t*) =
      dlsym(lib, quick ? "qw_decode_image" : "decode_image");
  check(create && destroy && encode && decode && release, "Adapter missing");
  void* ctx = create(threads);
  check(ctx != NULL, "Context allocation failed");
  const long init = peak();
  long first = 0;
  printf("{\"baseline\":%ld,\"init\":%ld,\"ns\":[", before, init);
  for (int i = 0; i < runs; ++i) {
    const uint64_t start = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    if (writing) {
      check(encode(ctx, mode, src, w, h, &out) == n && out, "Wrong file size");
      release(mode, out);
      out = NULL;
    } else {
      check(decode(ctx, mode, src, n, w, h, out), "Decode failed");
    }
    const uint64_t end = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    if (!i) first = peak();
    printf("%s%llu", i ? "," : "", (unsigned long long)(end - start));
  }
  printf("],\"first\":%ld,\"peak\":%ld}\n", first, peak());
  if (writing)
    check(encode(ctx, mode, src, w, h, &out) == n && out, "Final encode failed");
  const size_t wanted = writing ? n : bytes;
  uint8_t* reference = load(argv[9], wanted);
  check(!memcmp(out, reference, wanted), "Unexpected file or pixels");
  free(reference);
  if (writing) release(mode, out);
  destroy(ctx);  // Some adapters borrow both buffers until destruction.
  if (!writing) free(out);
  free(src);
  return 0;
}
