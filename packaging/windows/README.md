# QuickWebP for Windows x64

Extract the complete ZIP. Use [trusted still images](../../SECURITY.md). Run these commands in PowerShell from the extracted directory.

```powershell
.\quickwebp.exe --version
.\quickwebp.exe encode -q 85 -e 1 picture.png image.webp
.\quickwebp.exe decode image.webp result.png
```

See [CLI options](../../cli/README.md). For Python 3.10+, keep `ssse3` and `avx2` beside `_qw_cpu.dll`.

For MinGW, use the headers in `include`, link `lib/libwebp.dll.a` and deploy `bin/libwebp.dll`. For MSVC, build with ClangCL.

## Check the archive

```powershell
.\embedding.exe
python check.py
python check_cli.py .\quickwebp.exe
```

## Rebuild from source

Set `MINGW_ROOT` to the extracted [LLVM-MinGW toolchain](https://github.com/mstorsjo/llvm-mingw/releases) and `SIMDE_ROOT` to a clean Git checkout of SIMDe 0.8.4. Install CMake 3.21+ and Ninja. Use Python 3.12+ from the repository root.

```sh
python3 packaging/png_deps.py --windows --prefix .work/png-win
python3 packaging/windows/bundle.py --png-root .work/png-win
```

The packager writes the ZIP under `.work/windows/release`. For a single Windows archive with runtime SIMD dispatch, use [CMake](../../docs/build.md#windows-and-cross-builds).
