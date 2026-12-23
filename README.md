# QuickWebP

**Fast WebP for still images.** An independent C11 codec with the libwebp 1.6 C interface, a CLI and bindings for Node.js, Bun, Python and Rust.

[**Download 0.6.0**](https://github.com/Hafaux/quickwebp/releases/tag/v0.6.0) · [Build from source](docs/build.md) · [Run benchmarks](benchmarks/README.md)

## C and C++

[Build from source](docs/build.md) and link `WebP::webp` or `-lwebp`. The library implements the 73 public functions in [encode.h](include/webp/encode.h), [decode.h](include/webp/decode.h) and [types.h](include/webp/types.h). Install it in a separate prefix.

```c
#include <webp/encode.h>

uint8_t *file = NULL;
size_t bytes = WebPEncodeRGBA(rgba, width, height, stride, 85, &file);
if (bytes) {
    /* Use the encoded file. */
    WebPFree(file);
}
```

[Reusable contexts](include/webp/quickwebp.h) add thread controls, memory limits and direct output to caller-owned buffers. See [API differences](compat/libwebp/README.md) for encoder settings and supported libraries.

## CLI and bindings

```sh
quickwebp encode -q 85 photo.png photo.webp
quickwebp encode --lossless -e 1 logo.png logo.webp
quickwebp decode logo.webp restored.png
```

- **Quality** controls lossy color from 0 to 100. The default is 75. Even 100 can change RGB.
- **Lossless** preserves every RGBA byte, including colors behind fully transparent pixels. Alpha stays exact by default in both formats.
- **Effort** trades time for smaller files. Start at 0 for speed, use 1 for more compression or 2 for extra lossless compression.

[CLI](cli/README.md) · [C](docs/codec.md#c-api) · [Node.js & Bun](bindings/js/README.md) · [Rust](bindings/rust/README.md) · [Python](bindings/python/README.md) · [Codec guide](docs/codec.md)

Use [trusted images](SECURITY.md). Animation, color management and metadata round trips are outside the current scope.

[License](LICENSE) · [Notices](NOTICE)
