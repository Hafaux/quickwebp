# Build release packages

Build from a clean checkout. The source ZIP uses committed files only.

```sh
python3 packaging/source.py --revision HEAD --out dist/QuickWebP-source.zip
cargo package --locked
python3 -m build --sdist
```

## Node.js and Bun

Combine the [native builds](../bindings/js/README.md#build-locally) under one installation prefix, merging `prebuilds` and `licenses`. Run `npm pack --ignore-scripts` there and test the unpacked package on each target.

## Native archives

Use Python 3.12+, Ninja and the [build dependencies](../docs/build.md). For macOS 11+ on Apple Silicon, run

```sh
export MACOSX_DEPLOYMENT_TARGET=11.0
cpu=apple-m1
platform=Mac-arm64
png="$PWD/.work/png-$platform"
prefix="$PWD/.work/install-$platform"
build="$PWD/.work/build-$platform"
python3 packaging/png_deps.py --prefix "$png"
cmake -S . -B "$build" -G Ninja -DCMAKE_C_COMPILER=clang -DCMAKE_BUILD_TYPE=Release \
  -DQUICKWEBP_CPU="$cpu" -DQUICKWEBP_CLI_PNG=ON \
  -DQUICKWEBP_CLI_JPEG=ON -Dlibjpeg-turbo_DIR="$png/lib/cmake/libjpeg-turbo" \
  -DPNG_PNG_INCLUDE_DIR="$png/include" -DPNG_LIBRARY="$png/lib/libpng16.a" \
  -DZLIB_INCLUDE_DIR="$png/include" -DZLIB_LIBRARY="$png/lib/libz.a" \
  -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_INSTALL_PREFIX="$prefix"
cmake --build "$build" --parallel
ctest --test-dir "$build" --output-on-failure
cmake --install "$build"
python3 packaging/package_unix.py --prefix "$prefix" --png-root "$png" --platform "$platform"
```

Install NASM for x86-64 JPEG SIMD. For Linux, omit the deployment target. Set `platform=Linux-arm64` and `cpu=generic` on Arm. On x86-64 set `platform=Linux-x64`, leave `cpu` empty and set `SIMDE_ROOT`. The default build selects SSE2, SSE4.1 or AVX2 at runtime in one library. Build against the oldest glibc you intend to support.

For Windows, see [the cross-build guide](windows/README.md#rebuild-from-source).

## Python packages

Install Python’s `build` module. On Apple Silicon, run

```sh
MACOSX_DEPLOYMENT_TARGET=11.0 python3 -m build --wheel -Ccmake.define.QUICKWEBP_CPU=apple-m1
```

For Linux, build on a distribution compatible with your target glibc, then run `auditwheel` to check compatibility and set the platform tag. The example uses Linux x86-64. On AArch64 use `manylinux_2_34_aarch64`.

```sh
CC=clang python3 -m build --wheel
python3 -m auditwheel show dist/*linux_x86_64.whl
python3 -m auditwheel repair --plat manylinux_2_34_x86_64 dist/*linux_x86_64.whl
```

To cross-compile the Windows wheel, set `MINGW_ROOT` and `SIMDE_ROOT` as in the
[Windows guide](windows/README.md#rebuild-from-source).

```sh
SKBUILD_WHEEL_TAGS=py3-none-win_amd64 python3 -m build --wheel \
  -Ccmake.define.CMAKE_TOOLCHAIN_FILE="$PWD/packaging/windows/llvm-mingw.cmake"
```

Install in a clean environment and [test the bindings](../tests/README.md#bindings).
