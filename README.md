# QuickWebP

QuickWebP encodes and decodes still and animated WebP images in C11. It supports the
[libwebp 1.6 codec, mux and demux APIs](docs/codec.md#libwebp-compatibility) and includes
a CLI and bindings for Node.js, Bun, Python and Rust.

[**Download 0.6.2**](https://github.com/Hafaux/quickwebp/releases/tag/v0.6.2) · [Build from source](docs/build.md) · [Benchmarks](benchmarks/README.md)

```sh
quickwebp -q85 photo.jpg
quickwebp --lossless logo.png
quickwebp decode logo.webp restored.png
quickwebp animate --duration 80,120 --loop 0 first.png second.png clip.webp
quickwebp decode --frame 2 clip.webp frame.png
```

Build from source for shortcuts, JPEG, batch encoding and animation. Check available formats with `quickwebp --version`. For user uploads, [isolate the decoder](SECURITY.md).

## QuickWebP vs. libwebp

![QuickWebP vs. libwebp across 129 images. Lossy encoding was 16× as fast with 3.4% larger files, and decoding was 1.6× as fast. Lossless encoding was 26× as fast with 0.8% smaller files.](benchmarks/comparison.svg)

QuickWebP used effort 1 and libwebp used method 4. Both used quality 75 for
lossy encoding. [See speeds, file sizes and test settings](benchmarks/README.md).

## Documentation

[CLI](cli/README.md) · [C](docs/codec.md#c-api) · [Node.js and Bun](bindings/js/README.md) · [Python](bindings/python/README.md) · [Rust](bindings/rust/README.md)

[Tests](tests/README.md) · [License](LICENSE) · [Notices](NOTICE)
