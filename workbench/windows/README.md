# QuickWebP for Windows x64

QuickWebP saves and opens lossy and lossless still WebP images on 64-bit Windows for Intel and AMD. Fast and compact preserve all four channels of straight RGBA8, including hidden colors. For lossy WebP use `codec.encode(rgba, width, height, mode="lossy", quality=75)`. Use `mode="lossy-compact"` to spend additional time on smaller files. Both lossy modes preserve alpha by default. Quality accepts integers from 0 to 100 and defaults to 75. Even quality 100 can change RGB. The decoder recognizes VP8 and VP8L automatically. Use trusted files for evaluation. This unsigned experimental build does not handle animation, color management or metadata round trips.

## Start here

Extract the entire archive. Run the [command-line tool](../../cli/README.md) directly from the extracted directory in PowerShell. The release executable includes PNG support.

```powershell
.\quickwebp.exe --version
.\quickwebp.exe encode picture.png image.webp
.\quickwebp.exe decode image.webp result.png
```

Try the checks and the sprite example with 64-bit x86 Python 3.10 or later.

```powershell
.\masks.exe
.\boundaries.exe
.\check-link.exe
.\codec-api.exe
python .\check.py
python .\check_buffers.py
python .\check_cli.py .\quickwebp.exe
python .\check_sprites.py --short
python .\sprite_demo.py --out sprite-example
```

The mask test checks every 16-pixel comparison pattern at eight word offsets, then checks the beginning and end of partially filled rows. The boundaries test links to the adjacent DLL. It covers edge dimensions, strides, transparency, unusual widths, memory reuse, both lossless modes and multiple worker limits. The Python check uses the automatically selected DLL and also exercises lossy encoding and decoding, parallel callers, buffer sizes and thread ownership.

The universal archive contains a baseline SSE2 build in the main folder. Python uses `_qw_cpu.dll` to check [processor features](https://clang.llvm.org/doxygen/cpuid_8h.html) and [OS vector state](https://clang.llvm.org/doxygen/xsaveintrin_8h.html) before loading a specialized library. Keep the probe and the `avx2` and `ssse3` folders next to `quickwebp.py`. If the probe is absent, Python uses the baseline.

On a test machine with a known CPU configuration, `python check.py --expect-isa sse2` verifies the loader's decision before running the pixel checks. The other accepted values are `ssse3` and `avx2`. Only use this option with the combined archive.

## Use from Python

The Python wrapper has no package dependencies.

```python
from quickwebp import Codec

rgba = bytes(range(256)) * 4
with Codec() as codec:
    data = codec.encode(rgba, 16, 16, mode="fast")
    width, height, pixels = codec.decode(data)
    assert (width, height, pixels) == (16, 16, rgba)
```

Use `mode="compact"` for more compression effort. Keep one codec per calling thread and reuse it between images. `Codec(threads=1)` disables parallel work. The default chooses up to 16 tasks per operation. The decoder defaults to 32 million pixels, 256 MiB of input and 512 MiB of workspace. Pass `max_pixels` to a decode call or set `max_input_bytes` and `max_workspace_bytes` on `Codec`. `decode_into(data, storage)` accepts a caller-owned `bytearray` and returns the dimensions.

The top-level executable always uses SSE2. Use `avx2\quickwebp.exe` or `ssse3\quickwebp.exe` only when the CPU and operating system support that instruction set.

C applications can include `wll.h` and link to `libquickwebp.dll.a` with MinGW. Load the DLL from the desired directory. CPU selection happens in the Python wrapper. C applications must check compatibility before using a specialized binary.

`check-link.exe` encodes an image, reads it back through the compositor, rotates it by 90 degrees and checks all four channels. Rebuild this example from the archive directory with LLVM-MinGW on PATH.

```powershell
x86_64-w64-mingw32-clang -std=c11 -I. check_link.c libquickwebp.dll.a libquicksprites.dll.a -o example.exe
.\example.exe
```

## Sprite sheets and compositing

Open [the interactive sample](../../sprites/example.html) locally to see the packed and restored sprites. Choose an item for its Python draw call.

The archive also includes QuickSprites. See [the sprite guide](../../sprites/README.md) for packing rotated frames, transparency, padding and reusable draw lists. Keep the two Python modules together. The compositor uses the same CPU variant as QuickWebP. C applications can include `quicksprites.h` and link to `libquicksprites.dll.a`.

```python
from quicksprites import Surface, pack

red = Surface(6, 12).clear((237, 74, 91, 255))
blue = Surface(18, 8).clear((29, 100, 235, 175))
atlas = pack({"red": red, "blue": blue})
webp, frame_map = atlas.export(mode="compact")
assert atlas.extract("blue").rgba() == blue.rgba()
```

## Run a comparison

The benchmark archive includes a separate `compare.dll` with WLL, WPD and libwebp. The codec alone has no dependency on this DLL. Check the installation, then measure several of your own images. PNG input needs Pillow. The lossy comparison also accepts both kinds of still WebP. Use lossless WebPs or PNGs for lossless testing.

```powershell
python .\speed.py --check-only --z6
python .\speed.py --check-only --lossy
python .\speed.py --rounds 7 --z6 --json timings.json image1.webp image2.webp
python .\speed.py --rounds 7 --lossy --quality 75 --json vp8.json image1.webp image2.webp
```

The first two commands validate synthetic inputs. The other commands report in-memory time, the number of bytes each encoder produces and separate results for each source of compressed files. Choose a new JSON filename for each run. The report records the loaded binaries, environment, file and pixel hashes and individual timings.

For lossless testing, Fast and Compact must each be identical across worker settings. WLL Fast is a separate control. Every decoder must return the original RGBA bytes on each stream.

For lossy testing, both presets must produce the same file with automatic and single-worker settings. The fast preset must match the decoded RGBA of libwebp method 0 exactly. Compact and libwebp method 4 each have their own reference pixels. Every file must preserve the original alpha values. Every decoder is checked against an independent libwebp decode of each file, including the original if supplied. A very large image that forces an encoder to change predictions to fit a VP8 partition can fail this strict comparison.

Timings use warmed, reusable contexts. They include encoding and releasing the output or decoding into a caller-owned buffer. The timer excludes disk access, Python overhead, PNG loading and pixel comparisons. Each table sums the median times for its images. The one-worker and automatic results show the effect of parallelism on latency. Test a representative set of real files on an idle machine.

## Rebuild from source

Use [LLVM-MinGW](https://github.com/mstorsjo/llvm-mingw/releases/tag/20261215) for this cross-build. For a single static library with runtime CPU selection and the Windows MSVC ABI, see [the CMake guide](../../docs/build.md#windows-and-cross-builds). Extract the UCRT package for the build host and point `MINGW_ROOT` at its root. With Git and Python installed, run the following from the QuickWebP source tree.

```powershell
python workbench/windows/build.py
python workbench/windows/bundle.py
```

The first command builds the SSE2 variant in `.work/windows/bin`. Pass `--isa ssse3` or `--isa avx2` and a fresh `--dest` directory to build another variant. The second builds all three and writes the universal archive to `.work/windows/release`. The builds fetch pinned [SIMDe](https://github.com/simd-everywhere/simde/tree/v0.8.4) headers and verify the included [Swift Blocks runtime](https://github.com/swiftlang/swift-corelibs-libdispatch/tree/20b4c8b2e168a20a661edf8ce9c2bcc6dc79793b/src/BlocksRuntime). SIMDe converts the ARM vector operations to x86 operations. A Windows thread pool handles parallel work and the ordered decoder queue.

The default build omits PNG. To reproduce the CLI with PNG, install CMake and Ninja, then use Python 3.12 or later.

```powershell
python workbench/png_deps.py --windows --prefix .work/png-win
python workbench/windows/bundle.py --png-root .work/png-win
```

The batch accelerator is built against the limited CPython 3.10 API with the headers and import library from the pinned [Python 3.12.10 NuGet package](https://www.nuget.org/packages/python/3.12.10). The unsigned archive includes its license. The Python wrapper can also collect batches without the accelerator.

To build the comparison tools too, use Python 3.12 or later, CMake, Ninja, Cargo and Rust with the LLVM-MinGW Windows target.

```powershell
rustup target add x86_64-pc-windows-gnullvm
python workbench/windows/bundle.py --compare
```

The comparison build fetches pinned, checksum-verified releases of [WLL](https://github.com/NovelAI/wll/tree/62546cf5a09a7da8af0c5e1b62905c63e504851f), [WPD](https://github.com/halidecx/wpd/tree/32db2ea1759d2ebf05b6c38bc0d99d84b5876c17) and [libwebp 1.6.0](https://storage.googleapis.com/downloads.webmproject.org/releases/webp/libwebp-1.6.0.tar.gz). The archive includes the corresponding licenses.

The supplied binaries were cross-compiled on an Apple Silicon Mac. Tests under Wine with CPU emulation check correctness. They cannot establish speed or replace testing on Windows hardware.
