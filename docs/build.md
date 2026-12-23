# Build with CMake

QuickWebP builds a still-image codec, an optional sprite compositor and a [CLI](../cli/README.md). CMake exports both shared and static libraries. A default build needs no network access. The codec has no libwebp or Blocks runtime dependency.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
cmake --install build --prefix "$PWD/install"
```

With a multi-configuration generator add `--config Release` to the build and install commands and `-C Release` to CTest. A top-level single-configuration build defaults to Release.

## Requirements

- CMake 3.21 or later with an appropriate build tool such as Ninja or Make.
- A C11 compiler with vector extensions. Use Apple Clang on macOS, Clang or GCC on Linux, and ClangCL or MinGW on Windows x64. The public headers work with C and C++. Microsoft's `cl.exe` cannot compile the vector implementation.
- A 64-bit little-endian target. Linux supports AArch64 and x86-64, including musl. macOS targets Apple Silicon or Intel, one architecture per build. Windows targets x86-64. See [verification](../tests/README.md) for what has run on hardware.
- On x86-64, the [SIMDe headers](#simde). Arm uses the compiler's NEON header.
- Optional libpng 1.6 and zlib development files for the CLI. PAM, PGM input, PPM and raw RGBA work without them.
- Optional CPython 3.10+ headers for the sprite batch accelerator. See [release packaging](releases.md) for the wheel build.

### SIMDe

Set the environment variable or CMake cache entry `SIMDE_ROOT` to a directory containing `simde/arm/neon.h`. One checkout serves all x86 builds.

```sh
git clone --depth 1 --branch v0.8.4 https://github.com/simd-everywhere/simde.git simde-headers
export SIMDE_ROOT="$PWD/simde-headers"
```

CMake searches the system include path if no location is given. The tested [0.8.4 revision](https://github.com/simd-everywhere/simde/tree/2a00b791016f71a2f49e2a51553e53987ad28a58) is pinned in [QuickWebPSimde.cmake](../cmake/QuickWebPSimde.cmake). `-DQUICKWEBP_FETCH_SIMDE=ON` permits a download if no local copy is found. Binary distributors should include SIMDe's COPYING file.

## Static embedding

For a tool that already parallelizes across images and only needs lossy encoding, use

```sh
cmake -S . -B build-static -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_SHARED_LIBS=OFF -DQUICKWEBP_NO_THREADS=ON \
  -DQUICKWEBP_NO_DECODE=ON -DQUICKWEBP_NO_LOSSLESS=ON \
  -DQUICKWEBP_BUILD_TESTS=OFF
cmake --build build-static --parallel
cmake --install build-static --prefix "$PWD/install-static"
```

This produces a single codec archive. It retains compressed transparency, caller-owned output and header inspection. It omits the thread pool, full-image lossless encoder, decoders, CLI, Python bridge and sprites. For Rust use the corresponding [Cargo features](../rust/README.md).

The archive format and the linkage of the final executable are separate choices. To make a self-contained Linux executable, compile all objects against musl and link the application statically. On an x86-64 musl host use the native compiler. On a glibc host targeting musl, select a matching compiler, for example `-DCMAKE_C_COMPILER=musl-gcc` on x86-64 with the musl development headers installed. For other cross-builds pass a CMake toolchain file with the target compiler and sysroot. For a CMake-built application add `-static` to its executable link options. Check the resulting binary with

```sh
readelf -l ./app | grep INTERP
readelf -d ./app | grep NEEDED
```

Both searches should return no matches. A static PIE can have a dynamic section with no shared library dependencies. A minimum glibc version on a prebuilt wheel only applies to that wheel.

For a custom build, [native/sources.txt](../native/sources.txt) lists the ten core source files. It doubles as a GCC or Clang response file. [QuickWebPSources.cmake](../cmake/QuickWebPSources.cmake) applies feature exclusions. CMake also selects the platform runtime, CPU variants and optional shared-library bridge. There is no upstream source exclusion list.

## Use from another project

For an installed package, put its prefix in `CMAKE_PREFIX_PATH` and use

```cmake
find_package(QuickWebP 0.5 REQUIRED CONFIG)
target_link_libraries(app PRIVATE QuickWebP::quickwebp)
```

For a source checkout, use the same targets after `add_subdirectory`.

```cmake
set(BUILD_SHARED_LIBS OFF)
set(QUICKWEBP_NO_THREADS ON)
add_subdirectory(third_party/quickwebp)
target_link_libraries(app PRIVATE QuickWebP::quickwebp QuickWebP::quicksprites)
```

The targets propagate include paths, feature macros and platform libraries. Include `wll.h` for the codec and `quicksprites.h` for the compositor. QuickSprites can operate on raw surfaces alone. Link both libraries if you provide `QS_WEBP_API`. Direct Windows users of the static compositor define `QS_STATIC`. CMake does that automatically. Before 1.0, installed packages accept requests within the same minor version.

## Options

| Option | Default | Effect |
| --- | --- | --- |
| `BUILD_SHARED_LIBS` | `ON` | Set to `OFF` for static archives |
| `QUICKWEBP_NO_THREADS` | `OFF` | Compile out the runtime for both libraries and always use the calling thread |
| `QUICKWEBP_NO_DECODE` | `OFF` | Keep encoders and header inspection. Disable decoding, sprites and CLI |
| `QUICKWEBP_NO_LOSSLESS` | `OFF` | Omit standalone VP8L. Retain the VP8L subset used in ALPH |
| `QUICKWEBP_NO_LOSSY` | `OFF` | Omit VP8 and ALPH. At least one image codec must remain enabled |
| `QUICKWEBP_BUILD_SPRITES` | `ON` | Include the compositor |
| `QUICKWEBP_X86_DISPATCH` | Automatic | Select SSE2, SSE4.1 or AVX2 kernels within one x86-64 library |
| `QUICKWEBP_CPU` | Empty | Pass a fixed `-mcpu` on Arm or `-march` on x86-64. The value `native` targets the build machine |
| `QUICKWEBP_X86_HWCAPS` | `OFF` | Build separate SSSE3 and AVX2 shared libraries on glibc x86-64 |
| `QUICKWEBP_LTO` | `ON` | Try link-time optimization on shared builds with a compatible linker |
| `QUICKWEBP_FETCH_SIMDE` | `OFF` | Permit a pinned dependency download |
| `QUICKWEBP_PYTHON_ACCELERATOR` | `AUTO` | Optional CPython batch module for shared builds. Auto skips cross-builds and subprojects |
| `QUICKWEBP_BUILD_CLI` | Top level | Build the program in [cli](../cli/) |
| `QUICKWEBP_CLI_PNG` | `AUTO` | `ON` requires libpng. `OFF` omits PNG |
| `QUICKWEBP_BUILD_TESTS` | Top level | Build relevant tests for CTest |
| `QUICKWEBP_INSTALL` | `ON` | Generate install rules and package metadata |

### Processor targets

The portable x86-64 build checks CPUID and OS support for vector state once. Selected kernels cover RGB import, analysis, VP8 block transforms, decoded color output and lossless pixels. Unselected code stays on the baseline. This works in a single archive with no loader probe DLL. Turn off `QUICKWEBP_X86_DISPATCH` to minimize code size. Use a fresh build directory or explicitly disable dispatch when switching to a fixed CPU or glibc hardware variants.

On Linux AArch64 the baseline supports processors without the dot-product extension. Select an appropriate `QUICKWEBP_CPU` to use additional instructions. Preserve the default floating-point semantics. Fast math can change alpha-weighted colors.

### Library names

Unix shared libraries normally install versioned files and symlinks. Set `-DCMAKE_PLATFORM_NO_VERSIONED_SONAME=ON` for plain `.so` or `.dylib` files in wheels or ZIPs. Build packages against the oldest system libraries you intend to support.

## Windows and cross-builds

With the Visual Studio ClangCL toolset, Windows SDK and a SIMDe checkout, run this from a developer shell.

```powershell
cmake -S . -B build-win -A x64 -T ClangCL -DBUILD_SHARED_LIBS=OFF
cmake --build build-win --config Release --parallel
```

For Ninja use `-G Ninja -DCMAKE_C_COMPILER=clang-cl` instead of the architecture and toolset switches. Match the application's CRT. For static CRT on Release builds set `-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded`. The [Rust build](../rust/build.rs) follows the target's `crt-static` setting.

An LLVM-MinGW cross-build is also available.

```sh
cmake -G Ninja -S . -B build-windows -DCMAKE_SYSTEM_NAME=Windows \
  -DCMAKE_C_COMPILER="$MINGW_ROOT/bin/x86_64-w64-mingw32-clang" \
  -DCMAKE_RC_COMPILER="$MINGW_ROOT/bin/x86_64-w64-mingw32-windres"
cmake --build build-windows --parallel
```

See the [Windows scripts](../workbench/windows/README.md#rebuild-from-source) for the ZIP layout including separate DLLs and the Python accelerator.

## Tests

CTest selects tests for the active feature set. [The test guide](../tests/README.md) describes the external checks. For an instrumented Linux build use

```sh
cmake -S . -B build-asan -DCMAKE_C_COMPILER=clang -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DQUICKWEBP_LTO=OFF -DQUICKWEBP_PYTHON_ACCELERATOR=OFF \
  -DCMAKE_C_FLAGS="-fsanitize=address,undefined -fno-sanitize-recover=all"
cmake --build build-asan --parallel
ctest --test-dir build-asan --output-on-failure
```

## Other scripts

`build-native.sh` and `build-sprites.sh` build macOS development libraries in `.cache` for the local CPU. For Python, install with `python3 -m pip install .` in a virtual environment and import from outside the source checkout.
