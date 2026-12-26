# Build QuickWebP

Use CMake 3.21+ and a C11 compiler with vector extensions. The codec builds without libwebp. Only the CLI uses libpng and zlib, and only when PNG support is enabled.

| Target | Compiler |
| --- | --- |
| macOS arm64 or x86-64 | Apple Clang, one architecture per build |
| Linux arm64 or x86-64, including musl | Clang or GCC |
| Windows x64 | ClangCL with the Windows SDK, or MinGW |

The tests of the current sources ran on macOS arm64, on Linux arm64 and x86-64 with Clang and GCC, on Linux arm64 with musl, and on Windows x64 with MinGW GCC under Wine. x86-64 ran only under Rosetta, not on an Intel or AMD processor. These sources have not been tested with ClangCL, on real Windows or on macOS x86-64.

## Build and install

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DQUICKWEBP_FETCH_SIMDE=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
cmake --install build --prefix "$PWD/install"
```

On x86-64, set `SIMDE_ROOT` to the directory containing `simde/arm/neon.h` or install the headers system-wide. `QUICKWEBP_FETCH_SIMDE=ON` permits a Git download of [SIMDe 0.8.4](https://github.com/simd-everywhere/simde/tree/2a00b791016f71a2f49e2a51553e53987ad28a58) if missing. Omit the flag for offline builds. Arm builds use native NEON.

## Use from another project

Set `CMAKE_PREFIX_PATH` to the install prefix. The same target is available through `add_subdirectory(path/to/quickwebp)`.

```cmake
find_package(WebP 1.6 CONFIG REQUIRED)
target_link_libraries(app PRIVATE WebP::webp)
```

Include `<webp/encode.h>` or `<webp/decode.h>`. The same library provides [context extensions](../include/webp/quickwebp.h) in `<webp/quickwebp.h>`. Use a separate prefix to avoid replacing another libwebp installation.

With pkg-config, include the runtime search path so macOS or Linux can find the shared library in that prefix.

```sh
export PKG_CONFIG_PATH="$PWD/install/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
cc tests/native/embedding.c $(pkg-config --cflags --libs libwebp) \
  -Wl,-rpath,"$(pkg-config --variable=libdir libwebp)" -o embedding
./embedding
```

## Static embedding

For a tool that already parallelizes across images and only needs lossy encoding, use

```sh
cmake -S . -B build-static -DBUILD_SHARED_LIBS=OFF \
  -DQUICKWEBP_NO_THREADS=ON -DQUICKWEBP_NO_DECODE=ON \
  -DQUICKWEBP_NO_LOSSLESS=ON -DQUICKWEBP_BUILD_TESTS=OFF \
  -DQUICKWEBP_FETCH_SIMDE=ON
cmake --build build-static --parallel
cmake --install build-static --prefix "$PWD/install-static"
```

Reduced builds omit the standard interface and provide only the core codec as `QuickWebP::quickwebp`. Include `<webp/quickwebp.h>` for context functions. The example retains compressed alpha and header inspection. For a self-contained Linux executable, build against musl and pass `-static` when linking the application. For a custom build, [src/sources.txt](../src/sources.txt) is the core compiler response file. [QuickWebPSources.cmake](../cmake/QuickWebPSources.cmake) handles feature exclusions and x86 dispatch.

## Options

| Option | Default | Effect |
| --- | --- | --- |
| `BUILD_SHARED_LIBS` | ON | OFF builds static archives |
| `QUICKWEBP_CORE_ONLY` | OFF | Build the core for bindings. Automatic when a codec or decoder is omitted |
| `QUICKWEBP_NO_THREADS` | OFF | Compile out the worker pool |
| `QUICKWEBP_NO_DECODE` | OFF | Omit decoding and the CLI |
| `QUICKWEBP_NO_LOSSLESS`, `QUICKWEBP_NO_LOSSY` | OFF | Remove one image format |
| `QUICKWEBP_CPU` | Portable | `native` optimizes for the build machine |
| `QUICKWEBP_X86_DISPATCH` | Automatic | Select SSE2, SSE4.1 or AVX2 kernels at runtime |
| `QUICKWEBP_SIMDE_PORTABLE` | OFF | SIMDe portable vector fallbacks instead of native vectors |
| `QUICKWEBP_X86_HWCAPS` | OFF | Separate x86-64 Linux shared libraries for glibc |
| `QUICKWEBP_LTO` | ON | Try link-time optimization for shared libraries |
| `QUICKWEBP_CLI_PNG` | AUTO | ON requires libpng 1.6+, OFF omits PNG |
| `QUICKWEBP_FUZZ` | OFF | Build everything with AddressSanitizer and UndefinedBehaviorSanitizer, and add a libFuzzer target. Needs a Clang with libFuzzer, which Apple does not ship |
| `QUICKWEBP_BUILD_CLI`, `QUICKWEBP_BUILD_TESTS`, `QUICKWEBP_INSTALL` | Top level | Program, CTest checks and install rules |

Use separate build directories for fixed CPU, runtime dispatch and glibc variants. A fixed CPU build can require instructions missing on other machines.

## Windows and cross-builds

```powershell
cmake -S . -B build -A x64 -T ClangCL -DQUICKWEBP_FETCH_SIMDE=ON
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
```

The Visual Studio generator puts the executable in `build\bin\Release`. Use `--config Release` when installing. For cross-compilation and the Python DLL bundle, see [Windows packaging](../packaging/windows/README.md#rebuild-from-source).

## Source layout

| Folder | Contents |
| --- | --- |
| [include](../include) | Public headers |
| [src/core](../src/core) | C API, containers and memory |
| [src/vp8](../src/vp8), [src/vp8l](../src/vp8l) | Lossy and lossless codecs. `read*` decodes, other files mostly encode |
| [src/libwebp](../src/libwebp) | The [libwebp interface](libwebp.md) on top of the codecs |
| [src/platform](../src/platform) | Threads for Linux and Windows, CPU detection and SIMD headers |
| [cli](../cli), [bindings](../bindings) | Command-line tool, JavaScript, Python and Rust |
| [cmake](../cmake), [packaging](../packaging), [scripts](../scripts) | Build modules, release archives, VP8 table generator |
| [tests](../tests/README.md), [benchmarks](../benchmarks/README.md) | Checks and measurements |
