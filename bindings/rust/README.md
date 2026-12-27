# quickwebp-sys

Requires Rust 1.81+, CMake 3.21+ and Clang or GCC. MSVC targets need ClangCL and the Windows SDK.

For a sibling checkout, add this to `Cargo.toml`.

```toml
[dependencies]
quickwebp-sys = { path = "../quickwebp" }
```

On x86-64, set `SIMDE_ROOT` to a [SIMDe](https://github.com/simd-everywhere/simde/tree/v0.8.4) checkout or enable `fetch-simde` to allow a pinned download.

## Encode and decode

```rust
use quickwebp_sys::{decode, encode, EncodeOptions, WebpError};

fn round_trip(rgba: &[u8], w: u32, h: u32) -> Result<Vec<u8>, WebpError> {
    let options = EncodeOptions { lossless: true, ..Default::default() };
    let file = encode(rgba, w, h, options)?;
    let (_, _, pixels) = decode(&file)?;
    Ok(pixels)
}
```

`Encoder::encode_into` and `Decoder::decode_into` append to a caller-owned vector. Call `clear()` between images to reuse its capacity. Reuse an encoder or decoder per calling thread. For a subregion, pass the target stride in bytes and a slice starting at the first pixel to `decode_strided`.

## Animation

```rust
use quickwebp_sys::{Animation, AnimationEncoder, EncodeOptions, WebpError};

fn example() -> Result<(), WebpError> {
    let mut enc = AnimationEncoder::new(1, 1, 3, 0)?;
    let opts = EncodeOptions { lossless: true, ..Default::default() };
    enc.add(&[255, 0, 0, 255], 80, opts)?;
    enc.add(&[0, 0, 255, 0], 120, opts)?;
    let file = enc.assemble()?;
    let mut player = Animation::new(&file)?;
    while let Some((rgba, end_ms)) = player.next_frame()? {
        println!("{end_ms} ms: {rgba:?}");
    }
    Ok(())
}
```

`Animation` borrows the file. Copy each canvas before advancing if you need to keep it. Use `with_limits` to cap frame count and total pixels.

## Lossy encoder only

If Rayon already schedules your images, disable internal threads and omit unused codecs.

```toml
[dependencies.quickwebp-sys]
path = "../quickwebp"
default-features = false
features = ["alloc", "lossy", "x86-dispatch"]
```

Without `alloc`, use the raw bindings and free native allocations with `qw_free`.
See [encode.rs](examples/encode.rs) for file input and error handling.
