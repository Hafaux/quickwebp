# Local checks

After a [CMake build](../docs/build.md), list checks with `ctest --test-dir build -N`. Use `-R` to run just the affected tests.

```sh
ctest --test-dir build --output-on-failure -R 'embedding|codec_api|roundtrip'
```

| Change | CTest expression |
| --- | --- |
| C API, output ownership and limits | `embedding\|codec_api\|boundaries` |
| Lossy encoding and transparency | `analyze\|convert\|vp8_writer\|vp8_symbols\|opacity\|cutouts\|limits` |
| Lossy decoding | `vp8_read\|gradient\|opacity` |
| Lossless | `vp8l_read\|vp8l_write\|roundtrip` |
| Sprites | `sprite_checks\|check-link` |
| CLI | `quickwebp_cli` |
| Install and embedding | `consumer-` |

For Python, `-I` loads the installed wheel. For local Apple Silicon builds, run `scripts/macos/build-native.sh` and `scripts/macos/build-sprites.sh` and omit `-I`.

```sh
python3 -I tests/check_buffers.py
python3 -I tests/check_codec.py
python3 -I tests/check_sprites.py --short
```

Use `--lossy-only` for focused codec or sprite checks. Add `--require-accelerator` to the sprite test to exercise both the CPython extension and fallback.

```sh
cargo test --locked
cargo test --locked --no-default-features --features alloc,lossy,x86-dispatch
```

Apple Silicon sanitizer runners cover [VP8](sanitize-vp8.sh), [VP8L](sanitize.sh) and [sprites](sanitize-sprites.sh). [benchmarks](../benchmarks/README.md) covers external codec comparisons.
