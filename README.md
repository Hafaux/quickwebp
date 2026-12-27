# QuickWebP

QuickWebP is a C11 encoder and decoder for still WebP images. It implements
the [libwebp 1.6 codec API](docs/libwebp.md) and comes with a command-line
tool and bindings for Node.js, Bun, Python and Rust.

Use QuickWebP with trusted still images. For user uploads, follow the
[decoder isolation guidelines](SECURITY.md). For animation, use libwebp.

[**Download 0.6.2**](https://github.com/Hafaux/quickwebp/releases/tag/v0.6.2) · [Build from source](docs/build.md) · [Benchmarks](benchmarks/README.md)

## Encoding speed and file size

These results compare QuickWebP 0.6.2 with libwebp 1.6.0 on an Apple M6, using one
thread, method 4 and quality 75 through the C API. Positive percentages
mean QuickWebP produced larger files.

| Images | Lossy speed | Lossy size | Lossless speed | Lossless size |
| --- | ---: | ---: | ---: | ---: |
| 24 Kodak photos | 10× | −1.5% | 56× | −1.1% |
| 37 cutouts | 9× | +1.5% | 40× | −2.2% |
| 13 web pages | 14× | +6.5% | 18× | +3.3% |
| 35 icons | 11× | +1.7% | 9× | +5.6% |

On the Kodak photos, QuickWebP decoded libwebp's files 1.4× faster for
lossy and 2× faster for lossless. Its lossy encodes scored slightly lower
on SSIM. For smaller lossless icons, try method 6. It was 4.1× faster than
libwebp at the same setting and produced 7% fewer bytes.
See the [full results and benchmark instructions](benchmarks/README.md).

## Command line

These examples need PNG support. Check with `quickwebp --version`. For a
source build, install libpng and pass `-DQUICKWEBP_CLI_PNG=ON` to CMake.

```sh
quickwebp encode -q 85 photo.png photo.webp
quickwebp encode --lossless logo.png logo.webp
quickwebp decode logo.webp restored.png
```

## C

Link `WebP::webp` or `-lwebp`. This example encodes an RGBA buffer with a
row stride in bytes.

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

[CLI](cli/README.md) · [C](docs/codec.md#c-api) · [Node.js and Bun](bindings/js/README.md) · [Python](bindings/python/README.md) · [Rust](bindings/rust/README.md) · [Tests](tests/README.md)

[License](LICENSE) · [Notices](NOTICE) · [Where the code comes from](docs/origins.md)
