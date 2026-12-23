# Local checks

## Select the checks for your change

From the repository root, [build with CMake](../docs/build.md). `ctest --test-dir build -N` lists the checks in that build. Use `ctest --test-dir build -R 'codec_api|roundtrip'` for encoder defaults, resource limits and a generated-image check, or `-R quickwebp_cli` for the command-line interface. The full CMake suite also compiles a separate application and tests the installed targets after relocating the installation.

With the wheel installed, use the same interpreter for these checks. Isolated mode loads the installed modules even when your working directory contains the sources.

```sh
python3 -I tests/check_codec.py
python3 -I tests/check_buffers.py
python3 -I sprites/check.py --short --require-accelerator
```

[check_buffers.py](check_buffers.py) exercises direct encoding into caller storage, exact size reporting, contiguous read-only and writable views, overlapping input and output, released exports, partial files and small memory budgets. The optional NumPy case is skipped if the package is missing. [codec_api.c](native/codec_api.c) checks one-shot and reusable calls, defaults, unsupported animation, truncation and recovery after errors.

## Quick check for lossy changes

After changing the VP8 codec on Apple Silicon, rebuild just the codec with `./build-native.sh`. From the project root or an extracted Mac release, run the focused checks for color, transparency, worker consistency and output bounds.

```sh
python3 tests/check_codec.py --lossy-only
python3 sprites/check.py --lossy-only
```

The codec check covers both VP8 presets with five worker settings. The sprite check uses a padded, unaligned surface and eight atlas exports with trimming and rotation enabled or disabled. On Windows run `python check.py --lossy-only` and `python check_sprites.py --lossy-only` in the extracted ZIP.

## Full local suite

Run these commands from the project root on Apple Silicon. The first command builds both native libraries and needs Apple command line tools and Python 3.10 or later. It does not fetch packages or images.

```sh
PYTHON=python3 ./tests/run.sh
```

- [check_link.c](check_link.c) links a standalone C application with both libraries and checks a rotated WebP, including hidden colors.
- [check_codec.py](check_codec.py) exercises all four encoding modes, parallel calls, thread ownership, output padding and reuse across five worker settings.
- [The gradient mask test](native/gradient.c) compares the SIMD decoder with a scalar reference on 56,320 masks. The Python checks also build raw and compressed gradient masks inside complete WebP files.
- [The sprite checks](../sprites/check.py) compare native operations with independent pixel calculations, including every alpha pair. Pass `--short` to shorten the suite. Pass `--require-accelerator` to require the optional CPython extension and test both it and the fallback.
- [The demo](../sprites/demo.py) builds an atlas, writes it to `.work/example` and verifies all 12 extracted frames.

## Native checks

```sh
./tests/sanitize.sh
./tests/sanitize-vp8.sh --large
./tests/sanitize-sprites.sh
```

These scripts compile local test executables under `.work`. They run AddressSanitizer and UndefinedBehaviorSanitizer together and ThreadSanitizer separately. The [native tests](native/) cover vector masks, boundaries, thread configurations, ordered blending, rotations and filtering. The codec script also reads external reference streams if the [comparison build and fixtures](../docs/benchmarks.md#reproduce-the-checks) are present. Set `PYTHON` to the same interpreter used to prepare them.

The [VP8 interoperability tests](native/lossy.c) use a separately linked stock codec. They compare decoded pixels, check alpha, exercise padded rows and vary quality, dimensions and thread counts. The optional `--large` case stresses the high-resolution path.

| Area | Focused checks |
| --- | --- |
| Public integration | [embedding](native/embedding.c) checks callback ownership, errors, feature flags, exact alpha, quantization and strided input. [cutouts](native/cutouts.c) checks transparent borders and saturated hidden RGB. |
| VP8 encoding | [Import](native/convert.c), [analysis](native/analyze.c), [range writer](native/vp8_writer.c), [coefficients and quantization](native/vp8_symbols.c), [header retries](native/limits.c) and [alpha filters](native/opacity.c) |
| Decoding | [VP8 syntax and reconstruction](native/vp8_read.c), [handwritten VP8L streams](native/vp8l_read.c), [residual strips](native/band_checks.c) and [boundaries](native/boundaries.c) |
| VP8L encoding | [Worker determinism and round trips](native/vp8l_write.c), [repeating textures](../workbench/periods.py) and [forced fallbacks](../workbench/fallbacks.py) |
| Rust | `cargo test --release` and `cargo test --release --no-default-features --features alloc,lossy,x86-dispatch` test a full and an encoder-only archive. |

## Verification scope

Local development uses Apple Silicon. Linux containers, cross-compilation, CPU emulation and Wine exercise additional targets. Such runs test build and behavior only. They cannot establish speed on physical Intel or AMD machines. ClangCL checks using substitute headers also leave validation against the native Windows SDK open.

## Generated-image checks

[roundtrip.c](properties/roundtrip.c) turns small recipes into valid RGBA inputs. It varies dimensions, strides, alignment, color patterns, transparency, modes, quality and scheduling. The ordinary CMake test runs 256 deterministic recipes. The separate target below also checks every decoded pixel against a separately installed libwebp. The reference build needs its development headers and library.

```sh
cmake -S tests/properties -B build-props -DCMAKE_C_COMPILER=clang -DWITH_REFERENCE=ON
cmake --build build-props --parallel
build-props/roundtrip
```

With a Clang toolchain that provides libFuzzer, ASan and UBSan, add `-DGUIDED=ON` to that configure step and use a separate writable seed directory.

```sh
mkdir -p seeds
build-props/roundtrip -runs=30000 -max_len=32 -len_control=0 -seed=703017 seeds
```

This checks generated images through the encoder and decoder. Fixed malformed-input regressions are separate. See [SECURITY.md](../SECURITY.md) for reporting and scope.

## Comparisons

The [development run](../workbench/run.sh) adds [randomized dimensions](check_boundaries.py), [Python and Pillow interchange](check_api.py), independent compressed inputs, transform orders and tests with optimization paths disabled. It needs the comparison dependencies and runs benchmarks as well.

For Windows, see [the package checks](../workbench/windows/README.md#start-here).
