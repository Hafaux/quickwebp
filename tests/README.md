# Local checks

| Folder | Contents |
| --- | --- |
| [native](native) | Core API, internal units and platform code |
| [libwebp](libwebp) | libwebp interface, and comparisons with the original |
| [fuzz](fuzz) | Entry points for damaged files, and seeds |
| [consumer](consumer) | A separate project that uses the installed package or the source tree |
| [docker](docker) | Images for the Linux and Windows jobs of `all.sh` |

The CLI and the bindings keep their tests beside their code.

After a [CMake build](../docs/build.md), list checks with `ctest --test-dir build -N`. Use `-R` to run just the affected tests.

```sh
ctest --test-dir build --output-on-failure -R 'embedding|codec_api|roundtrip'
```

| Change | CTest expression |
| --- | --- |
| C API, output ownership and limits | `embedding\|codec_api\|boundaries\|workspace` |
| Lossy encoding and transparency | `analyze\|convert\|opacity\|limits\|webp_efficiency` |
| Lossy decoding | `vp8_read\|opacity` |
| Lossless | `vp8l_read\|vp8l_write\|roundtrip` |
| Damaged and invalid files | `invalid\|malformed` |
| libwebp interface | `webp_\|compare_` |
| CLI | `quickwebp_cli` |
| Install and embedding | `embedding\|consumer-` |

[all.sh](all.sh) runs whole configurations side by side, keeps their builds and prints a line for each. It compares with a copy of libwebp 1.6.0 that it downloads once. `full` adds ThreadSanitizer, the bindings, builds with parts left out, portable SIMDe code, and Clang, GCC, musl, MemorySanitizer, fuzzing and MinGW with Wine in Linux containers.

```sh
tests/all.sh        # this computer: Release and sanitizers
tests/all.sh full
```

[efficiency.c](libwebp/efficiency.c) encodes generated images, such as drawings, gradients and tiles, and [five others](libwebp/images) and fails if files get larger or worse. `webp_efficiency tests/libwebp/images --print` writes new numbers for a change that is meant to. [allocations.c](libwebp/allocations.c) lets every allocation of an operation fail, one at a time. [invalid.c](native/invalid.c) breaks one format rule at a time. [malformed.c](native/malformed.c) damages files at random and takes a number of rounds and a seed. For coverage-guided fuzzing of the same [entry point](fuzz/decode.c), use a Clang that includes libFuzzer.

```sh
CC=clang CXX=clang++ cmake -S . -B build-fuzz -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DQUICKWEBP_FUZZ=ON
cmake --build build-fuzz --parallel
mkdir -p corpus
"$(find build-fuzz -name malformed -type f)" --save corpus
"$(find build-fuzz -name fuzz_decode -type f)" -max_len=65536 corpus
```

[fuzz/corpus](fuzz/corpus) has 28 tiny seed files (6 KB) that `WebPEncode` made from fixed patterns: every VP8L transform and alpha filter, bare streams, long headers, large metadata and invalid headers. The test `fuzz_corpus` runs both entry points on all of them. [options.c](fuzz/options.c) takes decoding options from the first twelve bytes and compares ways to decode the same file. For it, put twelve bytes in front of each seed, as `tests/all.sh fuzz` does. [roundtrip.c](native/roundtrip.c) turns its input into an image and checks that it survives.

The target `headers` compiles every internal header on its own.

There is no hosted CI, so run `tests/all.sh full` before a release. Not covered: ClangCL, real Windows and native x86-64 hardware.

For Python, `-I` loads the installed package.

```sh
python3 -I bindings/python/check.py
```

```sh
cargo test --locked
cargo test --locked --no-default-features --features alloc,lossy,x86-dispatch
```

`tests/all.sh portable` builds the core codec with SIMDe's portable vector fallbacks (`QUICKWEBP_SIMDE_PORTABLE=ON`).
