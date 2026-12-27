# QuickWebP for Windows x64

Extract the complete ZIP. Use [trusted images](../../SECURITY.md). Run these commands in PowerShell from the extracted directory.

```powershell
.\bin\quickwebp.exe --version
.\bin\quickwebp.exe encode -q 85 -e 1 picture.png image.webp
.\bin\quickwebp.exe decode image.webp result.png
```

See [CLI options](../../cli/README.md) and the [C API](../../docs/codec.md).
For MinGW, use the headers in `include`, link `lib/libwebp.dll.a` and deploy `bin/libwebp.dll`.
For animation, also link and deploy the corresponding `libwebpmux` and `libwebpdemux` libraries.
For MSVC, build with ClangCL.

## Rebuild from source

Set `MINGW_ROOT` to the extracted [LLVM-MinGW toolchain](https://github.com/mstorsjo/llvm-mingw/releases) and `SIMDE_ROOT` to a clean Git checkout of SIMDe 0.8.4. Install CMake 3.21+ and Ninja. Install NASM for JPEG SIMD. Use Python 3.12+ from the repository root.

```sh
python3 packaging/png_deps.py --windows --prefix .work/png-win
python3 packaging/windows/bundle.py --png-root .work/png-win
```

The ZIP in `.work/windows/release` works across x64 CPUs. For a native build, see [CMake](../../docs/build.md#windows-and-cross-builds).
