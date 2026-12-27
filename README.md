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

## Lossy encoding vs. libwebp

Both encoders processed the same 129 images in memory at quality 75.
Speed is based on the median of three runs per image.

![At effort 1, QuickWebP encoded the image set 16× as fast as libwebp at method 4.](benchmarks/lossy-speed.svg)

![QuickWebP files were 3.4% larger in total, ranging from 1.4% smaller for photos to 6.5% larger for web pages.](benchmarks/lossy-size.svg)

[More benchmarks, including lossless encoding](benchmarks/README.md)

## Documentation

[CLI](cli/README.md) · [C](docs/codec.md#c-api) · [Node.js and Bun](bindings/js/README.md) · [Python](bindings/python/README.md) · [Rust](bindings/rust/README.md)

[Tests](tests/README.md) · [License](LICENSE) · [Notices](NOTICE)
