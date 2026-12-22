# QuickWebP

Encode and decode **lossy and lossless still WebP** and build sprite sheets from Python or C. All four modes preserve transparency exactly. Its lossless modes also preserve every color, including RGB under fully transparent pixels. QuickSprites packs, rotates, resizes and composites images in memory. The two libraries can also run independently.

[Downloads](https://github.com/Hafaux/quickwebp/releases/latest) · [Codec guide](docs/codec.md) · [Sprite guide](sprites/README.md) · [Lossy results](docs/presets.md) · [All benchmarks](docs/benchmarks.md) · [Tests](tests/README.md)

| Packed sheet | Frames restored from the sheet |
| :---: | :---: |
| ![Twelve pixel-art pickups packed with nine rotated](sprites/example/pickups.webp) | ![The same twelve pickups restored upright](sprites/example/upright.webp) |

The [demo](sprites/demo.py) generates these 12 sprites, stores nine sideways and checks every pixel after reloading the [frame map](sprites/example/pickups.json). Open [example.html](sprites/example.html) locally to inspect a sprite and see its draw call.

## Get started

Download and extract a [release](https://github.com/Hafaux/quickwebp/releases/latest). Run Python 3.10 or later in the extracted folder. Keep the two Python modules with their native libraries. No pip packages are required.

| Platform | Download | Notes |
| --- | --- | --- |
| Apple Silicon | [Mac arm64](https://github.com/Hafaux/quickwebp/releases/download/v0.3.0/QuickWebP-Mac-arm64.zip) | M1 target, macOS 11 or later. Keep the hidden `.cache` folder. |
| Apple M6 | [Mac M6](https://github.com/Hafaux/quickwebp/releases/download/v0.3.0/QuickWebP-Mac-M6.zip) | Optimized for the test machine, macOS 27.2 or later. |
| Windows x64 | [Windows x64](https://github.com/Hafaux/quickwebp/releases/download/v0.3.0/QuickWebP-Windows-x64.zip) | 64-bit x86 Python selects AVX2, SSSE3 or SSE2. Keep `_qw_cpu.dll` and the subfolders. |

These experimental builds are for trusted inputs. The Mac builds were tested on an M6 and have no Apple notarization. The unsigned Windows builds were tested under x86 emulation. See [Windows setup](workbench/windows/README.md) for the DLLs, rebuild steps and optional benchmark package.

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
| `lossy` | Every alpha byte | Fastest photo and texture saves |
| `lossy-compact` | Every alpha byte | Smaller photo and texture files with additional encoding work |

The codec takes straight, packed RGBA8. Decoding automatically recognizes VP8, VP8 with an alpha plane, and VP8L. Both lossy modes accept integer quality 0–100 and default to 75. Even quality 100 can change RGB. Animation, color management and metadata round trips are outside its scope.

## Build from source

On Apple Silicon, install the Apple command line tools and run the following from the repository root.

```sh
./build-native.sh
PYTHON=python3 ./build-sprites.sh
python3 tests/check_codec.py
python3 sprites/check.py --short
```

[Native codec](native/wll.h) · [Native compositor](sprites/quicksprites.h) · [C example](tests/check_link.c) · [Release packaging](docs/releases.md) · [Benchmark tools](workbench/README.md)

QuickWebP builds on [WLL](https://github.com/NovelAI/wll/tree/62546cf5a09a7da8af0c5e1b62905c63e504851f) and a [pinned subset of libwebp](third_party/libwebp/). See [LICENSE](LICENSE) and [NOTICE](NOTICE) for terms and attribution.
