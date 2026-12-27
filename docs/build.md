# Build QuickWebP

Use CMake 3.21+ and Clang or GCC on Arm64 or x86-64. For PNG support in the CLI, install libpng 1.6+ and zlib and add `-DQUICKWEBP_CLI_PNG=ON` to the first command. For JPEG input, install libjpeg-turbo 3 with the TurboJPEG API and add `-DQUICKWEBP_CLI_JPEG=ON`. Both formats are detected automatically by default.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DQUICKWEBP_FETCH_SIMDE=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
cmake --install build --prefix "$PWD/install"
```

On x86-64, the first command downloads [SIMDe](https://github.com/simd-everywhere/simde/tree/v0.8.4) if needed. For offline builds, omit the fetch flag and set `SIMDE_ROOT` to the directory containing `simde/arm/neon.h`.

For a static library, add `-DBUILD_SHARED_LIBS=OFF`. To list all build options, run `cmake -LAH -N build`.

## Link your application

Keep QuickWebP and libwebp in separate prefixes. Configure your application with `-DCMAKE_PREFIX_PATH=/path/to/install` and add these lines to its `CMakeLists.txt`.

```cmake
find_package(WebP 1.6 CONFIG REQUIRED)
target_link_libraries(app PRIVATE WebP::webp)
```

To build from a checkout, replace `find_package` with `add_subdirectory(path/to/quickwebp)`. See the [C API](codec.md#c-api).

## Windows and cross-builds

Use Visual Studio with ClangCL and the Windows SDK for Windows x64.

```powershell
cmake -S . -B build -A x64 -T ClangCL -DQUICKWEBP_FETCH_SIMDE=ON
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
```

Run `build\bin\Release\quickwebp.exe`. To cross-compile with LLVM-MinGW, see [Windows packaging](../packaging/windows/README.md#rebuild-from-source).
