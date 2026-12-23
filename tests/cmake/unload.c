/* A host can close the library while pool threads are idle, as with a plugin.
 * The worker threads must still have valid code to return to. */
#include <assert.h>
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

int main(int argc, char** argv) {
  assert(argc == 2);
  enum { SIDE = 512 };
  uint8_t* rgba = calloc(SIDE * SIDE, 4);
  assert(rgba);
  for (int i = 0; i < SIDE * SIDE * 4; ++i) rgba[i] = (uint8_t)(i * 7 ^ i >> 9);
  for (int round = 0; round < 3; ++round) {
    void* lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!lib) fprintf(stderr, "%s\n", dlerror());
    assert(lib);
    void* (*create)(int) = (void* (*)(int))dlsym(lib, "qw_create");
    void (*destroy)(void*) = (void (*)(void*))dlsym(lib, "qw_destroy");
    size_t (*encode)(void*, int, const uint8_t*, int, int, uint8_t**) =
        (size_t(*)(void*, int, const uint8_t*, int, int, uint8_t**))dlsym(
            lib, "qw_encode_image");
    void (*release)(int, uint8_t*) =
        (void (*)(int, uint8_t*))dlsym(lib, "qw_release_image");
    assert(create && destroy && encode && release);
    /* Internal functions stay private. libwebp may be loaded as well. */
    assert(!dlsym(lib, "create") && !dlsym(lib, "destroy"));
    assert(!dlsym(lib, "WebPEncode") && !dlsym(lib, "qw_platform_apply_f") &&
           !dlsym(lib, "_Block_copy"));
    void* codec = create(8);
    uint8_t* out = NULL;
    assert(codec && encode(codec, 256 + 75, rgba, SIDE, SIDE, &out));
    release(256 + 75, out);
    destroy(codec);
    assert(!dlclose(lib));
    usleep(20000);
  }
  free(rgba);
  puts("Verified exports and unloading.");
  return 0;
}
