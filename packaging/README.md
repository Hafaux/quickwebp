# Build release packages

Use a clean checkout for each build. The source ZIP reads committed files from Git. Cargo, Python and native builds read the working tree.

```sh
python3 packaging/source.py --revision HEAD --out dist/QuickWebP-source.zip
cargo package --locked
python3 -m build --sdist
```

The ZIP includes the commit ID and SHA-256 checksums.

## Node.js and Bun

Build each target from [bindings/js](../bindings/js/README.md) with the same installation prefix. Combine the `prebuilds` and `licenses` directories, then run `npm pack --ignore-scripts` in that prefix. Extract the archive and run `node bindings/js/test.cjs /path/to/package` and `bun bindings/js/test.cjs /path/to/package` on each supported target.

## Native archives

See [the build guide](../docs/build.md) for compiler and SIMDe requirements. Use Python 3.12+, Ninja and CMake for the release helpers. The [PNG dependency builder](png_deps.py) verifies the upstream archives before building static libpng 1.6.59 and zlib 1.4. Only the CLI links those libraries.

Use a clean Release install prefix. This example targets Apple Silicon on macOS 11 or later.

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
  -DPNG_PNG_INCLUDE_DIR="$png/include" -DPNG_LIBRARY="$png/lib/libpng16.a" \
  -DZLIB_INCLUDE_DIR="$png/include" -DZLIB_LIBRARY="$png/lib/libz.a" \
  -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_INSTALL_PREFIX="$prefix"
cmake --build "$build" --parallel
ctest --test-dir "$build" --output-on-failure
cmake --install "$build"
python3 packaging/package_unix.py --prefix "$prefix" --png-root "$png" --platform "$platform"
```

For Linux, omit the deployment target. Set `platform=Linux-arm64` and `cpu=generic` on Arm. On x86-64 use `platform=Linux-x64`, an empty `cpu`, `SIMDE_ROOT` and `-DQUICKWEBP_X86_HWCAPS=ON`. Build against the oldest glibc you intend to support.

For Windows, see [the cross-build guide](windows/README.md#rebuild-from-source). Pass `--compare` with `--png-root` to build the optional second ZIP.

## Python packages

Use Python with the `build` module in a clean checkout. The build backend and source allowlist are in [pyproject.toml](../pyproject.toml). Release is the default build type. On Apple Silicon, run

```sh
MACOSX_DEPLOYMENT_TARGET=11.0 python3 -m build --wheel -Ccmake.define.QUICKWEBP_CPU=apple-m1
```

For Linux, build on a distribution compatible with your target glibc, then run `auditwheel` to check compatibility and set the platform tag. The example uses Linux x86-64. On AArch64 omit the CPU variants and use `manylinux_2_34_aarch64`.

```sh
CC=clang python3 -m build --wheel -Ccmake.define.QUICKWEBP_X86_HWCAPS=ON
python3 -m auditwheel show dist/*linux_x86_64.whl
python3 -m auditwheel repair --plat manylinux_2_34_x86_64 dist/*linux_x86_64.whl
```

To package Windows from another host, extract the complete ZIP for this revision first. Supply that directory to the packaging build.

```sh
SKBUILD_WHEEL_TAGS=py3-none-win_amd64 python3 -m build --wheel \
  -Ccmake.define.QUICKWEBP_WINDOWS_BUNDLE="$PWD/QuickWebP-Windows-x64"
```

Install each package in a clean environment and run [the installed-package checks](../tests/README.md).
