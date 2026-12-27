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

## Encoding speed and file size

QuickWebP 0.6.2 vs. libwebp 1.6.0 on Apple M6, one thread, method 4, quality 75.
Positive percentages mean larger files.

| Images | Lossy speed | Lossy size | Lossless speed | Lossless size |
| --- | ---: | ---: | ---: | ---: |
| 24 Kodak photos | 10× | −1.5% | 56× | −1.1% |
| 37 cutouts | 9× | +1.5% | 40× | −2.2% |
| 13 web pages | 14× | +6.5% | 18× | +3.3% |
| 35 icons | 11× | +1.7% | 9× | +5.6% |

On Kodak photos, lossy SSIM was slightly lower. For smaller lossless icons,
try method 6. It was 4.1× faster than libwebp and produced 7% fewer bytes.
[Full results and methodology](benchmarks/README.md)

## Documentation

[CLI](cli/README.md) · [C](docs/codec.md#c-api) · [Node.js and Bun](bindings/js/README.md) · [Python](bindings/python/README.md) · [Rust](bindings/rust/README.md)

[Tests](tests/README.md) · [License](LICENSE) · [Notices](NOTICE)
