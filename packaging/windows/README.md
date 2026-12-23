# QuickWebP for Windows x64

Extract the complete ZIP. Use [trusted still images](../../SECURITY.md). Run these commands in PowerShell from the extracted directory.

```powershell
.\quickwebp.exe --version
.\quickwebp.exe encode -q 85 -e 1 picture.png image.webp
.\quickwebp.exe decode image.webp result.png
```

The [CLI](../../cli/README.md) lists all formats.

Python 3.10+ uses `_qw_cpu.dll` to select a compatible DLL from the root, `ssse3` or `avx2`. Keep the three folders together. The root executables use the baseline build. For C, include `<webp/encode.h>` or `<webp/decode.h>` from `include`, link `lib/libwebp.dll.a` with MinGW and deploy `bin/libwebp.dll`. The C DLL selects SIMD kernels at runtime. For MSVC applications, build with ClangCL.

## Check the archive

```powershell
.\embedding.exe
.\check-link.exe
python check.py
python check_buffers.py
python check_cli.py .\quickwebp.exe
```

## Rebuild from source

Set `MINGW_ROOT` to the extracted [LLVM-MinGW toolchain](https://github.com/mstorsjo/llvm-mingw/releases) and `SIMDE_ROOT` to a clean Git checkout of SIMDe 0.8.4. Install CMake 3.21+ and Ninja. Use Python 3.12+ from the repository root.

```sh
python3 packaging/png_deps.py --windows --prefix .work/png-win
python3 packaging/windows/bundle.py --png-root .work/png-win
```

The packager writes the ZIP under `.work/windows/release`. Use `--compare` to also build the optional benchmark archive. For a single Windows archive with runtime SIMD dispatch, use [CMake](../../docs/build.md#windows-and-cross-builds).
