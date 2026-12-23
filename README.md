# QuickWebP

**Fast, standalone WebP encoding and decoding.** A C11 codec with a CLI and bindings for Rust and Python. Read and write RGBA directly in your own buffers. No libwebp dependency.

## Try it

Build with CMake 3.21+ and Clang or GCC. Install libpng for the PNG example below.

```sh
cmake -S . -B build -DQUICKWEBP_FETCH_SIMDE=ON
cmake --build build --parallel
build/bin/quickwebp encode -m lossy-compact -q 85 input.png photo.webp
build/bin/quickwebp decode photo.webp output.png
```

The flag lets x86-64 builds fetch SIMDe. See [build options](docs/build.md) for Windows, offline builds and static linking.

## Pick a mode

| | Fastest | Smaller files |
| --- | --- | --- |
| Lossless · preserves every RGBA byte | `fast` (default) | `compact` |
| Lossy · preserves alpha by default | `lossy` | `lossy-compact` |

**0.5 preview** · [Trusted still images only](SECURITY.md). No animation, color management or metadata round trips.

[CLI](cli/README.md) · [C](include/quickwebp/wll.h) · [Rust](bindings/rust/README.md) · [Python](bindings/python/README.md) · [Codec guide](docs/codec.md) · [Benchmarks](benchmarks/README.md) · [License](LICENSE) · [Notices](NOTICE)
