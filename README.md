# QuickWebP

**Fast WebP for batch tools and game assets.** A standalone C11 codec with Rust and Python bindings and a CLI. Encode and decode directly into your own buffers. No libwebp dependency.

[QuickSprites](docs/sprites.md) packs, rotates and composites sprites. The [demo](examples/sprites/demo.py) stores nine of these twelve frames sideways and restores every pixel.

| Packed sheet | Restored frames |
| :---: | :---: |
| ![Twelve packed sprites](examples/sprites/assets/pickups.webp) | ![The same twelve sprites upright](examples/sprites/assets/upright.webp) |

## Try it

Build with CMake 3.21+ and Clang or GCC, then convert the sample sheet.

```sh
cmake -S . -B build -DQUICKWEBP_FETCH_SIMDE=ON
cmake --build build --parallel
build/bin/quickwebp decode examples/sprites/assets/pickups.webp build/sheet.pam
build/bin/quickwebp encode -m lossy-compact -q 85 build/sheet.pam build/sheet.webp
```

On x86-64 the build can fetch SIMDe. PNG support needs libpng. See [build options](docs/build.md) for Windows, offline builds and static linking.

## Pick a mode

| | Fastest | Smaller files |
| --- | --- | --- |
| Lossless · preserves every RGBA byte | `fast` (default) | `compact` |
| Lossy · preserves alpha by default | `lossy` | `lossy-compact` |

**0.5 preview** · [Trusted still images only](SECURITY.md). No animation, color management or metadata round trips.

[CLI](cli/README.md) · [C](include/quickwebp/wll.h) · [Rust](bindings/rust/README.md) · [Python](bindings/python/README.md) · [Codec guide](docs/codec.md) · [Benchmarks](benchmarks/README.md) · [License](LICENSE) · [Notices](NOTICE)
