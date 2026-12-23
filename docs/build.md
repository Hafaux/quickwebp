# Build with CMake

The CMake build produces the QuickWebP and QuickSprites shared libraries, their headers and a CMake package, plus the [CLI](../cli/README.md) by default. It supports Linux on x86-64 and AArch64, macOS on Apple Silicon, and Windows x64 with LLVM-MinGW.

```sh
cmake -S . -B build -DCMAKE_C_COMPILER=clang -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
cmake --install build --prefix "$HOME/.local"
```

The default is an optimized build for the portable baseline of the target. The default CMake configuration does not fetch dependencies. Use the [release guide](releases.md) for installing wheels and packaging native downloads.

## Requirements

| | Needed for | Notes |
| --- | --- | --- |
| Clang | All builds | The sources use C blocks, which GCC does not have. Tested with Clang 14, 19 and 20, Apple Clang 21 and LLVM-MinGW 20261215 |
| CMake 3.21 or later | All builds | With Ninja or Make |
| [SIMDe 0.8.4](https://github.com/simd-everywhere/simde/tree/v0.8.4) | x86-64 only | Headers only, commit `2a00b791016f71a2f49e2a51553e53987ad28a58` |
| LLD | Recommended on Linux | Used for link-time optimization if the default linker cannot read LLVM bitcode |
| libpng 1.6 and zlib with headers | Optional | Enable PNG in the CLI. PAM, PGM input, PPM and raw RGBA work without it |
| CPython 3.10 or later with headers | Optional | Builds the batch accelerator for `quicksprites.py` |

On Debian or Ubuntu, install `clang lld cmake ninja-build`, plus `python3-dev` for the accelerator and `libpng-dev` for PNG.

Applications which use the installed libraries can be compiled with GCC or any other C or C++ compiler.

### SIMDe

Set `SIMDE_ROOT` to a checkout, either in the environment or with `-DSIMDE_ROOT=...`. One checkout can serve any number of builds, including [the Windows cross-build](../workbench/windows/README.md#rebuild-from-source).

```sh
git clone --depth 1 --branch v0.8.4 https://github.com/simd-everywhere/simde.git ~/src/simde
SIMDE_ROOT=~/src/simde cmake -S . -B build -DCMAKE_C_COMPILER=clang
```

If `SIMDE_ROOT` is not set, CMake looks in the system include path. It prints a warning for any version other than 0.8.4. Pass `-DQUICKWEBP_FETCH_SIMDE=ON` to let CMake clone the pinned commit if there is no other copy.

### Threads and blocks on Linux

[platform/linux](../platform/linux) contains everything else the Linux build needs.

- `threads.c` runs parallel loops and the ordered decoder queue on POSIX threads. Threads start on first use, up to one fewer than the CPUs available to the process. Codecs keep working in child processes after `fork`.
- `blocks` holds the unmodified Blocks runtime from [swift-corelibs-libdispatch](https://github.com/swiftlang/swift-corelibs-libdispatch/tree/20b4c8b2e168a20a661edf8ce9c2bcc6dc79793b/src/BlocksRuntime) with its license. It is the revision used by the Windows build.
- `simde/arm_neon.h` maps NEON to SIMDe on x86-64. `arm/arm_neon.h` supplies dot products for AArch64 processors without those instructions.

The libraries depend only on the system C library and libm. All of these internals are private to each library.

## Use from another project

```cmake
find_package(QuickWebP 0.4 REQUIRED CONFIG)
target_link_libraries(app PRIVATE QuickWebP::quickwebp QuickWebP::quicksprites)
```

Add the install prefix to `CMAKE_PREFIX_PATH` if it is not a system location. The targets provide the include path for `wll.h` and `quicksprites.h`. QuickSprites does not link to the codec, so link both if you draw WebP files with `QS_WEBP_API`.

The same target names work without installing.

```cmake
add_subdirectory(third_party/quickwebp)
target_link_libraries(app PRIVATE QuickWebP::quickwebp)
```

As a subproject, QuickWebP does not build its tests, command-line tool or Python accelerator, and it needs Clang for the parent project's C compiler. Before version 1.0 a package only satisfies requests for the same minor version.

## Options

| Option | Default | Meaning |
| --- | --- | --- |
| `QUICKWEBP_CPU` | empty | Value for `-mcpu` on Arm or `-march` on x86-64. `native` targets the build machine |
| `QUICKWEBP_X86_HWCAPS` | `OFF` | Also build SSSE3 and AVX2 libraries for x86-64 Linux |
| `QUICKWEBP_LTO` | `ON` | Link-time optimization, if the toolchain supports it |
| `QUICKWEBP_FETCH_SIMDE` | `OFF` | Allow CMake to clone the pinned SIMDe |
| `QUICKWEBP_PYTHON_ACCELERATOR` | `AUTO` | `ON` requires Python headers. `AUTO` skips cross-builds |
| `QUICKWEBP_BUILD_CLI` | `ON` at top level | Build the command-line tool in `cli` |
| `QUICKWEBP_CLI_PNG` | `AUTO` | `ON` requires libpng. `OFF` removes PNG support |
| `QUICKWEBP_BUILD_TESTS` | `ON` at top level | Build the tests for `ctest` |
| `QUICKWEBP_INSTALL` | `ON` | Generate the install rules and package |

### Processor targets

The Linux AArch64 baseline uses NEON with a fallback for CPUs without the dot product extension. The compiler can use dot product instructions if the target allows it. Set `QUICKWEBP_CPU` to a specific model such as `neoverse-n1`, or to `generic+dotprod`.

The x86-64 baseline needs only SSE2. For packages which run on different machines, `QUICKWEBP_X86_HWCAPS=ON` adds two more builds of both libraries.

```text
lib/libquickwebp.so.0.4                              SSE2
lib/glibc-hwcaps/x86-64-v2/libquickwebp.so.0.4       SSSE3
lib/glibc-hwcaps/x86-64-v3/libquickwebp.so.0.4       AVX2
lib/_qw_cpu.so
```

With glibc 2.33 or later the dynamic loader picks the best one for a linked application. This does not apply to `dlopen` with a full path. `_qw_cpu.so` exports `int qw_cpu_level(void)` for such loaders, and returns 0, 1 or 2 for the three builds. The Python modules use it. On a host with a known CPU feature set, run `python3 -I tests/check_codec.py --expect-isa avx2` with the installed wheel to verify selection. The other accepted values are `ssse3` and `sse2`.

### Library names

Linux libraries have a versioned file and soname with the usual symbolic links. Wheels and ZIP files do not preserve these links. Pass `-DCMAKE_PLATFORM_NO_VERSIONED_SONAME=ON` to build plain `libquickwebp.so` and `libquicksprites.so` files, or the `.dylib` equivalents.

Build on the oldest distribution you want to support. Libraries built on Ubuntu 22.04 need glibc 2.34 or later.

## Cross-builds

From another Linux architecture, set the target and install its C library headers, for example `libc6-dev-amd64-cross` and `libgcc-14-dev-amd64-cross` on Debian.

```sh
cmake -S . -B build-x64 -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=x86_64 \
  -DCMAKE_C_COMPILER=clang -DCMAKE_C_COMPILER_TARGET=x86_64-linux-gnu \
  -DSIMDE_ROOT="$SIMDE_ROOT" -DQUICKWEBP_X86_HWCAPS=ON
```

For Windows, point `MINGW_ROOT` at an unpacked LLVM-MinGW release.

```sh
cmake -G Ninja -S . -B build-windows -DCMAKE_SYSTEM_NAME=Windows \
  -DCMAKE_C_COMPILER="$MINGW_ROOT/bin/x86_64-w64-mingw32-clang" \
  -DCMAKE_RC_COMPILER="$MINGW_ROOT/bin/x86_64-w64-mingw32-windres"
```

This builds `quickwebp.dll`, `quicksprites.dll` and their import libraries. [The Windows scripts](../workbench/windows/README.md#rebuild-from-source) remain the way to build the release archive with its CPU variants and Python accelerator.

## Tests

`ctest` runs the C tests which need no downloads. They cover the public libraries, vector code, entropy coding, color conversion and sprite rendering. On Linux they also check the thread pool, `fork` and unloading. Two tests build [a separate project](../tests/cmake/consumer), once from a relocated install and once from the source tree.

For sanitizers, disable link-time optimization and pass the flags to all targets. `QUICK_POOL_WORKERS` replaces the CPU count, which helps to find races on small machines.

```sh
cmake -S . -B build-asan -DCMAKE_C_COMPILER=clang -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DQUICKWEBP_LTO=OFF -DQUICKWEBP_PYTHON_ACCELERATOR=OFF \
  -DCMAKE_C_FLAGS="-fsanitize=address,undefined -fno-sanitize-recover=all -DQUICK_POOL_WORKERS=11"
```

## Other scripts

`build-native.sh` and `build-sprites.sh` still build the macOS libraries in `.cache` for development and the legacy ZIP packager. They target the local CPU by default. The CMake build does not use or change `.cache`. For Python development, install the [wheel](releases.md) or build with `python3 -m pip install .` in a virtual environment using Clang. Use a SIMDe checkout with `COPYING` on x86-64. Run installed imports from outside the repository to avoid shadowing them with source files.
