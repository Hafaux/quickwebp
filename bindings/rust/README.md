# quickwebp-sys

Rust bindings and safe buffer APIs for QuickWebP. The crate builds the C codec as an optimized static library with CMake. Use Rust 1.81+, CMake 3.21+ and Clang or GCC. Windows MSVC targets need ClangCL and the Windows SDK.

For a sibling checkout, add this to `Cargo.toml`.

```toml
[dependencies]
quickwebp-sys = { path = "../quickwebp" }
```

On x86-64, set `SIMDE_ROOT` to a [SIMDe](https://github.com/simd-everywhere/simde/tree/v0.8.4) checkout or enable `fetch-simde` to allow a pinned download.

## Encode and decode

```rust
use quickwebp_sys::{Decoder, EncodeOptions, Encoder, WebpError};

fn round_trip(rgba: &[u8], w: u32, h: u32) -> Result<Vec<u8>, WebpError> {
    let mut file = Vec::new();
    let options = EncodeOptions { lossless: true, ..Default::default() };
    Encoder::new()?.encode_into(rgba, w, h, options, &mut file)?;
    let mut pixels = Vec::new();
    Decoder::new()?.decode_into(&file, &mut pixels)?;
    Ok(pixels)
}
```

Both methods append to the vector. Call `clear()` between images to reuse its capacity. Reuse an encoder or decoder per calling thread. For a subregion, pass the target stride in bytes and a slice starting at the first pixel to `decode_strided`.

## Lossy encoder only

If Rayon already schedules your images, disable internal threads and omit unused codecs.

```toml
[dependencies.quickwebp-sys]
path = "../quickwebp"
default-features = false
features = ["alloc", "lossy", "x86-dispatch"]
```

For photos, try `EncodeOptions { quality: 85, effort: 1, ..Default::default() }`. The default is lossy quality 75 with effort 0. Only `lossless: true` guarantees exact RGB. Alpha is exact by default. `set_alpha_lut(Some(&table))` copies a 256-byte mapping and keeps it until reset with `None`.

Default features are `alloc`, `decode`, `lossless`, `lossy`, `threads` and `x86-dispatch`. Enable at least one image format. Without `alloc`, use the raw C bindings and release native allocations with `qw_free`.

Decoder limits exclude output and encoder workspace. Use trusted still images.

See the [complete encoder](examples/encode.rs) for file input and error handling.
