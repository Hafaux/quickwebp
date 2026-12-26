/* A host can close the library while pool threads are idle, as with a plugin.
 * The worker threads must still have valid code to return to. */
#include "webp/quickwebp.h"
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
    qw_encoder *(*create)(void) = dlsym(lib, "qw_encoder_new");
    void (*destroy)(qw_encoder *) = dlsym(lib, "qw_encoder_free");
    qw_status (*encode)(qw_encoder *, const uint8_t *, int, int, size_t,
                        const qw_encode_options *, uint8_t **, size_t *) =
        dlsym(lib, "qw_encoder_encode");
    void (*release)(void *) = dlsym(lib, "qw_free");
    assert(create && destroy && encode && release);
    assert(!dlsym(lib, "qw_platform_apply_f") && !dlsym(lib, "_Block_copy"));
    qw_encoder *codec = create();
    uint8_t *out = NULL;
    size_t bytes = 0;
    assert(codec && !encode(codec, rgba, SIDE, SIDE, SIDE * 4, NULL, &out, &bytes));
    assert(bytes);
    release(out);
    destroy(codec);
    assert(!dlclose(lib));
    usleep(20000);
  }
  free(rgba);
  puts("Verified exports and unloading.");
  return 0;
}
