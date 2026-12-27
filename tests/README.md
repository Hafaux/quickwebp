# Tests

After [building](../docs/build.md), run the suite or select tests by name.

```sh
ctest --test-dir build --output-on-failure
ctest --test-dir build --output-on-failure -R 'embedding|codec_api|roundtrip'
```

[tests/all.sh](all.sh) downloads libwebp 1.6.0 once for comparison. Run from the repository root.

```sh
tests/all.sh          # Release and sanitizers
tests/all.sh full     # Adds bindings, reduced builds and Docker checks
tests/all.sh fuzz     # Runs libFuzzer in Docker
```

To compare with a local libwebp on Unix, configure CMake with
`-DWEBP_COMPAT_REFERENCE_HEADERS=/path/to/libwebp-1.6.0/src` and
`-DWEBP_COMPAT_REFERENCE=/path/to/libwebp.so`. Build libwebpmux and libwebpdemux in the same directory to compare frame metadata, timestamps and pixels in both directions.

To review changes in compression or quality, compare
`webp_efficiency tests/libwebp/images --print` with the [baselines](libwebp/efficiency.inc).

## Bindings

```sh
python3 -I bindings/python/check.py  # Uses the installed package
cargo test --locked
cargo test --locked --no-default-features --features alloc,lossy,x86-dispatch
```

See the [Node.js and Bun build instructions](../bindings/js/README.md#build-locally) for the JavaScript tests.
