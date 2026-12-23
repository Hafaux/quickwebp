# QuickWebP

Encode and decode **lossy and lossless still WebP** in C, Rust, Python or the command line. QuickSprites packs, rotates, resizes and composites images in memory. All four encoding modes preserve transparency by default. Both lossless modes also preserve RGB under fully transparent pixels.

**0.5 development branch.** This tree includes new VP8 and VP8L codecs and builds without libwebp or the Swift Blocks runtime. It supports static linking, one-file x86-64 CPU dispatch, optional internal threading and direct output to caller-owned storage. The [origins guide](docs/origins.md) describes the retained WLL interface and memory cache. Use [trusted inputs](SECURITY.md).

[Downloads](https://github.com/Hafaux/quickwebp/releases/latest) · [CLI](cli/README.md) · [Codec](docs/codec.md) · [Rust](rust/README.md) · [Sprites](sprites/README.md) · [Build](docs/build.md) · [Benchmarks](docs/benchmarks.md) · [Tests](tests/README.md) · [Origins](docs/origins.md)

| Packed sheet | Frames restored from the sheet |
| :---: | :---: |
| ![Twelve pixel-art pickups packed with nine rotated](sprites/example/pickups.webp) | ![The same twelve pickups restored upright](sprites/example/upright.webp) |

The [demo](sprites/demo.py) generates these 12 sprites, stores nine sideways and checks every pixel after reloading the [frame map](sprites/example/pickups.json). Open [example.html](sprites/example.html) locally to inspect a sprite and see its draw call.

## Get started

For this branch, follow the [build guide](docs/build.md) or the [Rust crate guide](rust/README.md). The [static example](docs/build.md#static-embedding) builds just the lossy encoder for applications that already have a worker pool.

On one Apple M6 at quality 75, the median encode times for 2,565 images added up to 0.88 seconds for Fast and 10.20 seconds for libwebp method 0. Fast produced 8% fewer bytes with identical decoded pixels. Both implementations had threading enabled. See the [0.5 measurements](docs/benchmarks.md#version-05-preview) for single-worker results, lossless comparisons and cases where small files took longer to decode.

### Previous release

The [v0.4.0 downloads](https://github.com/Hafaux/quickwebp/releases/tag/v0.4.0) use the earlier implementation. The native archive includes a PNG-capable command-line program, headers, libraries, Python modules and checks. The wheel installs the Python modules and their libraries without a compiler or extra Python packages.

| Platform | Native archive | CPython 3.10+ wheel |
| --- | --- | --- |
| Apple Silicon, macOS 11+ | [Mac arm64](https://github.com/Hafaux/quickwebp/releases/download/v0.4.0/QuickWebP-Mac-arm64.tar.gz) | [arm64](https://github.com/Hafaux/quickwebp/releases/download/v0.4.0/quickwebp-0.4.0-cp310-abi3-macosx_11_0_arm64.whl) |
| Linux ARM64, glibc 2.34+ | [Linux arm64](https://github.com/Hafaux/quickwebp/releases/download/v0.4.0/QuickWebP-Linux-arm64.tar.gz) | [aarch64](https://github.com/Hafaux/quickwebp/releases/download/v0.4.0/quickwebp-0.4.0-cp310-abi3-manylinux_2_34_aarch64.whl) |
| Linux x86-64, glibc 2.34+ | [Linux x64](https://github.com/Hafaux/quickwebp/releases/download/v0.4.0/QuickWebP-Linux-x64.tar.gz) | [x86-64](https://github.com/Hafaux/quickwebp/releases/download/v0.4.0/quickwebp-0.4.0-cp310-abi3-manylinux_2_34_x86_64.whl) |
| Windows x64 | [Windows x64](https://github.com/Hafaux/quickwebp/releases/download/v0.4.0/QuickWebP-Windows-x64.zip) | [win_amd64](https://github.com/Hafaux/quickwebp/releases/download/v0.4.0/quickwebp-0.4.0-cp310-abi3-win_amd64.whl) |

The [M6 archive](https://github.com/Hafaux/quickwebp/releases/download/v0.4.0/QuickWebP-Mac-M6.tar.gz) targets Apple M6 and macOS 27.2+. Use Mac arm64 for other Apple Silicon machines. See [release notes and checksums](docs/releases.md) for what was tested. These experimental builds are for [trusted images](SECURITY.md).

### Command line

Extract the full native archive, preserving symbolic links. From the extracted folder on macOS or Linux, run

```sh
bin/quickwebp encode input.png image.webp
bin/quickwebp encode -m lossy-compact -q 85 input.png photo.webp
bin/quickwebp info image.webp
bin/quickwebp decode image.webp output.png
```

On Windows use `.\quickwebp.exe` in place of `bin/quickwebp`. See [all options and formats](cli/README.md).

### Python

Download the wheel for your platform and install it in your virtual environment. For example, on Apple Silicon use

```sh
python3 -m pip install ./quickwebp-0.4.0-cp310-abi3-macosx_11_0_arm64.whl
```

Run the examples outside a source checkout so the interpreter loads the installed package. The native archives can also run the examples directly from the extracted folder.

## Build a sprite sheet

```python
from pathlib import Path
from quicksprites import Atlas, Surface, pack

spark = Surface(15, 41).clear((248, 179, 28, 173))
gem = Surface(24, 21).clear((27, 194, 193, 221))
atlas = pack({"spark": spark, "gem": gem}, allow_rotate=True, extrude=1)
webp, frame_map = atlas.export(mode="compact")
Path("sheet.webp").write_bytes(webp)
Path("sheet.json").write_bytes(frame_map)

loaded = Atlas.from_metadata(webp, frame_map)
scene = Surface(160, 96)
loaded.draw(scene, "gem", 60, 10, rotate=90)
loaded.draw(scene, "spark", 55, 11, rotate=27.5, filter="bilinear")
Path("scene.webp").write_bytes(scene.to_webp())
```

`pack` also accepts lossy and lossless WebP bytes. For photographs or painted backgrounds, try `atlas.export(mode="lossy", quality=85)`. For pixel art and sharp colored edges use lossless. See the [sprite API](sprites/README.md) for ordered layers, reusable layouts, patching and trimming.

## Use the codec alone

```python
from quickwebp import Codec

rgba = bytes(range(256)) * 4
with Codec() as codec:
    data = codec.encode(rgba, 16, 16, mode="fast")
    width, height, pixels = codec.decode(data)
    assert (width, height, pixels) == (16, 16, rgba)
    for preset in ("lossy", "lossy-compact"):
        photo = codec.encode(rgba, 16, 16, mode=preset, quality=75)
        width, height, pixels = codec.decode(photo)
        assert pixels[3::4] == rgba[3::4]
```

| Mode | What it preserves | Typical use |
| --- | --- | --- |
| `fast` (default) | Every RGBA byte | Fast lossless saves |
| `compact` | Every RGBA byte | Smaller lossless files |
| `lossy` | Every alpha byte | Fast photo and texture saves |
| `lossy-compact` | Every alpha byte | Smaller photo and texture files with additional encoding work |

The codec takes straight, packed RGBA8. Decoding automatically recognizes VP8, VP8 with an alpha plane, and VP8L. Both lossy modes accept integer quality 0–100 and default to 75. Even quality 100 can change RGB. Animation, color management and metadata round trips are outside its scope.

## Embed in a batch tool

For Rust, enable the `alloc`, `lossy` and `x86-dispatch` features with defaults disabled. Keep one encoder per worker. The [crate guide](rust/README.md) shows the dependency declaration and an example that appends to a `Vec<u8>`.

In C, [wll_encoder_encode_to](native/wll.h) reserves the exact file size through a callback and writes directly into your buffer. [Alpha mapping](docs/codec.md#alpha-mapping) lets you quantize a mask while reading a borrowed surface. The original pixels stay intact.

## Build from source

See the [build guide](docs/build.md) for GCC, Clang, the Windows MSVC ABI with ClangCL, SIMDe on x86-64, optional PNG support and Windows cross-compilation. On Apple Silicon and Linux with the prerequisites installed, use

```sh
cmake -S . -B build -DCMAKE_C_COMPILER=clang -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
cmake --install build --prefix "$PWD/install"
```

CMake consumers can link `QuickWebP::quickwebp` and `QuickWebP::quicksprites`. **Upgrading from 0.3** changes the C defaults for lossless encoding to Fast and enables automatic scheduling. For applications that need the old settings, see the [migration guide](docs/codec.md#upgrading-c-applications).

[Native codec](native/wll.h) · [Native compositor](sprites/quicksprites.h) · [C example](tests/check_link.c) · [Release packaging](docs/releases.md) · [Benchmark tools](workbench/README.md)

See [LICENSE](LICENSE), [NOTICE](NOTICE) and [origins](docs/origins.md) for attribution and implementation history.
