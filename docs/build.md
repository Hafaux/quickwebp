# Build QuickWebP

Use CMake 3.21+ and a C11 compiler with vector extensions. The codec builds without libwebp. Only the CLI uses libpng and zlib, and only when PNG support is enabled.

| Target | Compiler |
| --- | --- |
| macOS arm64 or x86-64 | Apple Clang, one architecture per build |
| Linux arm64 or x86-64, including musl | Clang or GCC |
| Windows x64 | ClangCL with the Windows SDK, or MinGW |

## Build and install

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DQUICKWEBP_FETCH_SIMDE=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
cmake --install build --prefix "$PWD/install"
```

On x86-64, set `SIMDE_ROOT` to the directory containing `simde/arm/neon.h` or install the headers system-wide. `QUICKWEBP_FETCH_SIMDE=ON` permits a Git download of [SIMDe 0.8.4](https://github.com/simd-everywhere/simde/tree/2a00b791016f71a2f49e2a51553e53987ad28a58) if missing. Omit the flag for offline builds. Arm builds use native NEON.

## Use from another project

Set `CMAKE_PREFIX_PATH` to the install prefix. The same targets are available through `add_subdirectory(path/to/quickwebp)`.

```cmake
find_package(QuickWebP 0.5 CONFIG REQUIRED)
target_link_libraries(app PRIVATE QuickWebP::quickwebp QuickWebP::quicksprites)
```

Include `<quickwebp/wll.h>` and, for sprites, `<quickwebp/quicksprites.h>`. The shorter `<wll.h>` and `<quicksprites.h>` also work through the CMake targets. Link only the libraries you use.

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

This retains compressed alpha and header inspection. For a self-contained Linux executable, build against musl and pass `-static` when linking the application. For a custom build, [src/sources.txt](../src/sources.txt) is the core compiler response file. [QuickWebPSources.cmake](../cmake/QuickWebPSources.cmake) handles feature exclusions and x86 dispatch.

## Options

| Option | Default | Effect |
| --- | --- | --- |
| `BUILD_SHARED_LIBS` | ON | OFF builds static archives |
| `QUICKWEBP_NO_THREADS` | OFF | Compile out the worker pool |
| `QUICKWEBP_NO_DECODE` | OFF | Omit decoding, sprites and CLI |
| `QUICKWEBP_NO_LOSSLESS`, `QUICKWEBP_NO_LOSSY` | OFF | Remove one image format |
| `QUICKWEBP_BUILD_SPRITES` | ON | Build the compositor |
| `QUICKWEBP_CPU` | Portable | `native` optimizes for the build machine |
| `QUICKWEBP_X86_DISPATCH` | Automatic | Select SSE2, SSE4.1 or AVX2 kernels at runtime |
| `QUICKWEBP_X86_HWCAPS` | OFF | Separate x86-64 Linux shared libraries for glibc |
| `QUICKWEBP_LTO` | ON | Try link-time optimization for shared libraries |
| `QUICKWEBP_CLI_PNG` | AUTO | ON requires libpng 1.6+, OFF omits PNG |
| `QUICKWEBP_PYTHON_ACCELERATOR` | AUTO | CPython batch extension for shared QuickSprites |
| `QUICKWEBP_BUILD_CLI`, `QUICKWEBP_BUILD_TESTS`, `QUICKWEBP_INSTALL` | Top level | Program, CTest checks and install rules |

Use separate build directories for fixed CPU, runtime dispatch and glibc variants. A fixed CPU build can require instructions missing on other machines.

## Windows and cross-builds

```powershell
cmake -S . -B build -A x64 -T ClangCL -DQUICKWEBP_FETCH_SIMDE=ON
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
```

The Visual Studio generator puts the executable in `build\bin\Release`. Use `--config Release` when installing. For cross-compilation and the Python DLL bundle, see [Windows packaging](../packaging/windows/README.md#rebuild-from-source).
