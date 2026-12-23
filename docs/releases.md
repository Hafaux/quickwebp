# Release downloads

## Version 0.5 preview

The [development build](build.md) uses the new codecs and includes a [Rust crate](../rust/README.md). The preview remains a private draft. Existing published downloads retain their original code and dependencies.

The preview bundle for [04394d2](https://github.com/Hafaux/quickwebp/tree/04394d21b971543b59d173ac85d6c6df2466dfe3) includes the four desktop distributions, the M6 build, four CPython wheels, Python and Rust source packages, and four static packages. Check `SHA256SUMS.txt` after unpacking. The [benchmark notes](benchmarks.md#version-05-preview) describe the separate archive of timing records.

For static linking on Windows x64 and Linux musl x64, choose the full library or the [lossy encoder only](build.md#static-embedding). Both archives select SIMD kernels at runtime. The Windows archives target LLVM-MinGW. Use clang-cl to build for the MSVC ABI. The x64 verification used emulation and Wine. Native Windows SDK testing and physical x64 timings are outstanding. These builds are unsigned or ad hoc signed, without notarization. Use [trusted inputs](../SECURITY.md).

## Version 0.4.0

Get the [v0.4.0 release](https://github.com/Hafaux/quickwebp/releases/tag/v0.4.0) while signed in to GitHub. All packages are experimental. Use [trusted still images](../SECURITY.md). The [download table](../README.md#get-started) links to the binaries for each platform.

## Choosing a package

| Asset | Contents |
| --- | --- |
| `QuickWebP-Mac-arm64.tar.gz` | Native Apple Silicon build targeting M1 and macOS 11 |
| `QuickWebP-Mac-M6.tar.gz` | Native build targeting M6 and macOS 27.2 |
| `QuickWebP-Linux-arm64.tar.gz` | AArch64 build with a dot product fallback, glibc 2.34+ |
| `QuickWebP-Linux-x64.tar.gz` | SSE2, SSSE3 and AVX2 builds, glibc 2.34+ |
| `QuickWebP-Windows-x64.zip` | SSE2, SSSE3 and AVX2 DLLs and executables with MinGW import libraries |
| `QuickWebP-Windows-x64-benchmark.zip` | Windows archive plus the optional WLL, WPD and libwebp comparison DLLs and timing script |
| `quickwebp-0.4.0-cp310-abi3-*.whl` | QuickWebP and QuickSprites for standard 64-bit CPython 3.10+ on the four platform families above. The Mac wheel targets M1 |
| `quickwebp-0.4.0.tar.gz` | Python source distribution with the native sources for building the wheel |
| `QuickSprites-demo.html` | Offline sprite sheet and restored frame inspector |
| `QuickWebP-results.html` | Offline guide to the 0.4.0 measurements |
| `QuickWebP-benchmarks.zip` | Measurement records, runner and reproduction instructions |
| `SHA256SUMS.txt` | SHA-256 digests of the release assets |

The Python packages are available from the release. For the CLI, headers or a CMake project, use a native archive. For the complete source including tests and the CLI, use the Git tag.

## Installation

Compare the archive hash with `SHA256SUMS.txt` before extracting. On macOS use `shasum -a 256 FILE`, on Linux use `sha256sum FILE`, and on Windows use `Get-FileHash FILE -Algorithm SHA256`. Checksums can catch a damaged download. They are distributed alongside the binaries. The Windows builds are unsigned and the Mac builds have no Apple notarization.

For macOS or Linux, extract with `tar -xzf` and preserve relative symbolic links. The extracted directory is a relocatable CMake prefix. Here is an example for Linux x86-64.

```sh
tar -xzf QuickWebP-Linux-x64.tar.gz
cd QuickWebP-Linux-x64
sha256sum -c SHA256SUMS.txt
bin/quickwebp --version
python3 tests/check_codec.py
python3 tests/check_buffers.py
python3 sprites/check.py --short
python3 cli/tests/check_cli.py bin/quickwebp
```

On macOS use `shasum -a 256 -c SHA256SUMS.txt` inside the extracted folder. For Windows, extract the whole ZIP and follow [the Windows instructions](../workbench/windows/README.md#start-here). Keep the CPU-specific folders and the probe library alongside the Python modules.

For Python, use a virtual environment and the wheel that matches your platform. On Linux ARM64, for example, run

```sh
python3 -m venv .venv
.venv/bin/python -m pip install ./quickwebp-0.4.0-cp310-abi3-manylinux_2_34_aarch64.whl
.venv/bin/python -I -c "print(__import__('quickwebp').__version__)"
```

The Python modules use the adjacent native libraries. No Pillow or NumPy dependency is required. The optional batch accelerator uses the CPython limited API. Free-threaded Python wheels and musl binary packages are outside this release.

## What changed in 0.4

- The [C defaults](codec.md#upgrading-c-applications) now match the Python Fast preset and use automatic scheduling. The old high-effort lossless encoder is available explicitly. File sizes can change.
- Python can read contiguous byte views and write directly into caller-owned storage. Decoder input, pixels and workspace have separate [limits](codec.md#resource-limits).
- Linux, CMake packages, [CLI](../cli/README.md), wheels and a [portable benchmark](../workbench/portable_bench/README.md) are available. Mac VP8 decoding accounts for simultaneous callers when selecting parallel work.
- See [measurements](benchmarks.md), [checks](../tests/README.md), [project origins](origins.md) and the [reporting policy](../SECURITY.md).

## Verification scope

Native and Python tests ran on one Apple M6. Both Mac CPU targets ran there. The Mac wheel was installed with CPython 3.10, 3.12 and 3.14. A fresh build from the Python source distribution also passed on this Mac.

The Linux packages ran in a local Linux virtual machine, with x86-64 emulation for the x64 build. Both Linux wheels were checked with auditwheel and installed with CPython 3.11. The x64 wheel selected the expected SSE2, SSSE3 and AVX2 libraries with emulated CPU feature sets. The Windows build was cross-compiled with LLVM-MinGW. The three CPU variants ran under Wine with CPU emulation, and the wheel ran there with CPython 3.14. Emulation checks compatibility only. We have no measurements from physical Windows, x86-64 or earlier Apple hardware.

## Rebuild native archives

Start from a clean checkout of the tag. See [the build guide](build.md) for compiler and SIMDe requirements. Use Python 3.12+, Ninja and CMake for the release helpers. The [PNG dependency builder](../workbench/png_deps.py) verifies the upstream archives before building static libpng 1.6.59 and zlib 1.4. Only the CLI links those libraries.

For the baseline Mac package use the following settings. For M6 on the test host use `MACOSX_DEPLOYMENT_TARGET=27.2`, `cpu=native` and `platform=Mac-M6`. For native Linux ARM64 omit the deployment target and use `cpu=generic` and `platform=Linux-arm64`. For Linux x86-64 omit the deployment target, set `cpu=` and `platform=Linux-x64`, provide `SIMDE_ROOT`, and add `-DQUICKWEBP_X86_HWCAPS=ON` to configure. Use separate clean directories per target.

```sh
export MACOSX_DEPLOYMENT_TARGET=11.0
cpu=apple-m1
platform=Mac-arm64
png="$PWD/.work/png-$platform"
prefix="$PWD/.work/install-$platform"
build="$PWD/.work/build-$platform"
python3 workbench/png_deps.py --prefix "$png"
cmake -S . -B "$build" -G Ninja -DCMAKE_C_COMPILER=clang -DCMAKE_BUILD_TYPE=Release \
  -DQUICKWEBP_CPU="$cpu" -DQUICKWEBP_CLI_PNG=ON -DQUICKWEBP_PYTHON_ACCELERATOR=ON \
  -DPNG_PNG_INCLUDE_DIR="$png/include" -DPNG_LIBRARY="$png/lib/libpng16.a" \
  -DZLIB_INCLUDE_DIR="$png/include" -DZLIB_LIBRARY="$png/lib/libz.a" \
  -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_INSTALL_PREFIX="$prefix"
cmake --build "$build" --parallel
ctest --test-dir "$build" --output-on-failure
cmake --install "$build"
python3 workbench/package_unix.py --prefix "$prefix" --png-root "$png" --platform "$platform"
```

For Windows, see [the cross-build guide](../workbench/windows/README.md#rebuild-from-source). Pass `--compare` with `--png-root` to build the optional second ZIP. The 0.4.0 benchmark archive reuses the unchanged comparison DLLs and notices from 0.3.0 with the new runtime.

## Rebuild Python packages

Use Python with the `build` module in a clean checkout. The build backend and source allowlist are in [pyproject.toml](../pyproject.toml). The packaging project defaults to Release. Build the Mac wheel and Python source archive with

```sh
MACOSX_DEPLOYMENT_TARGET=11.0 python3 -m build --wheel -Ccmake.define.QUICKWEBP_CPU=apple-m1
python3 -m build --sdist
```

For Linux, build on a distribution compatible with your target glibc, then inspect and repair the wheel with auditwheel. The example uses Linux x86-64. On AArch64 omit the CPU variants and use `manylinux_2_34_aarch64`.

```sh
CC=clang python3 -m build --wheel -Ccmake.define.QUICKWEBP_X86_HWCAPS=ON
python3 -m auditwheel show dist/*linux_x86_64.whl
python3 -m auditwheel repair --plat manylinux_2_34_x86_64 dist/*linux_x86_64.whl
```

To package Windows from another host, extract the complete ZIP for this revision first. Supply that directory to the packaging build.

```sh
SKBUILD_WHEEL_TAGS=cp310-abi3-win_amd64 python3 -m build --wheel \
  -Ccmake.define.QUICKWEBP_WINDOWS_BUNDLE="$PWD/QuickWebP-Windows-x64"
```

Install each wheel into a clean environment and run [the installed-package checks](../tests/README.md#select-the-checks-for-your-change).

## Package v0.3.0 lossy measurements

Run the [preset comparison](../workbench/vp8/README.md#compare-the-lossy-presets) from the measured checkout. Keep its three compressed records in `.work/vp8/presets` and use

```sh
python3.12 workbench/vp8/preset_report.py .work/vp8/presets \
  .work/release/QuickWebP-results.html
python3.12 workbench/distribute.py --record presets=.work/vp8/presets \
  --out .work/release/QuickWebP-benchmarks.zip
```

The archive holds the sources and raw samples under `records/presets`. From the extracted root, run `python3.12 workbench/vp8/preset_report.py records/presets results.html` to check the totals and regenerate the comparison offline.

## Package v0.2.0 lossy measurements

The [VP8 workbench](../workbench/vp8/README.md) describes the runs and [the results](lossy.md) list the exact settings. From the measured checkout, collect the completed records in `.work/vp8/evidence` and run

```sh
python3.12 workbench/vp8/report.py .work/vp8/evidence \
  .work/release/QuickWebP-results.html --summary .work/vp8/evidence/summary.json
python3.12 workbench/distribute.py --record vp8=.work/vp8/evidence \
  --out .work/release/QuickWebP-benchmarks.zip
```

The ZIP includes the source tree and `records/vp8`. The summaries can be checked offline with `python3.12 workbench/vp8/summarize.py records/vp8/core-*.jsonl.gz` after extracting the archive. The [v0.1.0 release](https://github.com/Hafaux/quickwebp/releases/tag/v0.1.0) retains the lossless and sprite benchmark records.

## Package lossless and sprite measurements

The [benchmark guide](benchmarks.md) explains the required runs. The following commands assume a completed codec run in `.work/replay` and a complete sprite run in `.work/sprites/results`. The example uses the current sources. The v0.1.0 benchmark archive retains its original source layout so the hashes recorded at measurement time can be checked.

```sh
python3.12 workbench/distribute.py --main .work/replay \
  --record sprites=.work/sprites/results --out .work/release/QuickWebP-benchmarks.zip
python3.12 workbench/chart.py --dest .work/replay
python3.12 workbench/sprite_report.py --demo sprites/example \
  --results .work/sprites/results --codec .work/replay
```

Use additional `--record label=directory` arguments only for completed runs. The packager checks the source hashes for a lossless `--main` run. For lossy runs, `report.py` checks that all suites used the same build. Downloaded images, build trees, machine settings and dependency caches stay local.
