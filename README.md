# QuickWebP

QuickWebP encodes and decodes still and animated WebP images in C11. It supports the
[libwebp 1.6 codec, mux and demux APIs](docs/codec.md#libwebp-compatibility) and includes
a CLI and bindings for Node.js, Bun, Python and Rust.

[**Download 0.7.0**](https://github.com/Hafaux/quickwebp/releases/tag/v0.7.0) · [Build from source](docs/build.md) · [Benchmarks](benchmarks/README.md)

```sh
quickwebp -q85 photo.jpg
quickwebp --lossless logo.png
quickwebp decode logo.webp restored.png
quickwebp animate --duration 80,120 --loop 0 first.png second.png clip.webp
quickwebp decode --frame 2 clip.webp frame.png
```

The downloads include PNG and JPEG support. For user uploads, [isolate the decoder](SECURITY.md).

## QuickWebP vs. libwebp

![With threading enabled across 129 images, QuickWebP encoded lossy WebP 46.6× as fast as libwebp and decoded it 2.2× as fast. Lossy files were 3.4% larger overall. Lossless encoding was 74.8× as fast with 0.8% smaller files.](benchmarks/comparison-threaded.svg)

QuickWebP used automatic threading and libwebp ran with threading enabled.
[Single-threaded results and test settings](benchmarks/README.md)

## Documentation

[CLI](cli/README.md) · [C](docs/codec.md#c-api) · [Node.js and Bun](bindings/js/README.md) · [Python](bindings/python/README.md) · [Rust](bindings/rust/README.md)

[Tests](tests/README.md) · [License](LICENSE) · [Notices](NOTICE)
