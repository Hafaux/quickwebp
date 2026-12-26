# QuickWebP

**Fast WebP for still images.** A C11 codec that works in place of libwebp 1.6, with a CLI and bindings for Node.js, Bun, Python and Rust.

[**Download 0.6.1**](https://github.com/Hafaux/quickwebp/releases/tag/v0.6.1) · [Build from source](docs/build.md) · [Benchmarks](benchmarks/README.md)

## Compared with libwebp

Encoding with default settings on one thread. Decoding is 1.4–2× faster.

| Images | Lossy speed | Lossy size | Lossless speed | Lossless size |
| --- | ---: | ---: | ---: | ---: |
| Photos | **10×** | −1.5% | **56×** | −1.1% |
| Cutouts | **9×** | +1.5% | **40×** | −2.2% |
| Web pages | **14×** | +6.5% | **18×** | +3.3% |
| Icons | **11×** | +1.7% | **9×** | +5.6% |

Measured with the `main` branch on an Apple M6. See [quality, other settings and how to run it on your images](benchmarks/README.md#against-libwebp).

Keep libwebp for animation and [untrusted files](SECURITY.md).

## Command line

```sh
quickwebp encode -q 85 photo.png photo.webp
quickwebp encode --lossless logo.png logo.webp
quickwebp decode logo.webp restored.png
```

## C

The usual libwebp functions work unchanged. Link `WebP::webp` or `-lwebp`.

```c
#include <webp/encode.h>

uint8_t *file = NULL;
size_t bytes = WebPEncodeRGBA(rgba, width, height, stride, 85, &file);
if (bytes) {
    /* Use the encoded file. */
    WebPFree(file);
}
```

## Documentation

[CLI](cli/README.md) · [C](docs/codec.md#c-api) · [Node.js and Bun](bindings/js/README.md) · [Python](bindings/python/README.md) · [Rust](bindings/rust/README.md) · [Differences from libwebp](docs/libwebp.md)

[License](LICENSE) · [Notices](NOTICE) · [Where the code comes from](docs/origins.md)
