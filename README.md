# QuickWebP

**Fast WebP for still images.** Encode and decode straight RGBA in your own buffers. Standalone C11, with a CLI and bindings for Node.js, Bun, Python and Rust. No libwebp dependency.

[**Download 0.5.1**](https://github.com/Hafaux/quickwebp/releases/tag/v0.5.1) · [Build from source](docs/build.md) · [Run benchmarks](benchmarks/README.md)

```sh
quickwebp encode -q 85 photo.png photo.webp
quickwebp encode --lossless -e 1 logo.png logo.webp
quickwebp decode logo.webp restored.png
```

- **Quality** controls lossy color from 0 to 100. The default is 75. Even 100 can change RGB.
- **Lossless** preserves every RGBA byte, including colors behind fully transparent pixels. Alpha stays exact by default in both formats.
- **Effort** trades time for smaller files. Start at 0 for speed, use 1 for more compression or 2 for extra lossless compression.

[CLI](cli/README.md) · [C](include/quickwebp/quickwebp.h) · [Node.js & Bun](bindings/js/README.md) · [Rust](bindings/rust/README.md) · [Python](bindings/python/README.md) · [Codec guide](docs/codec.md)

Already using libwebp? Build the optional [libwebp 1.6 C interface](compat/libwebp/README.md) from source.

Use [trusted images](SECURITY.md). Animation, color management and metadata round trips are outside the current scope.

[License](LICENSE) · [Notices](NOTICE)
