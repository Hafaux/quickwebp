# quickwebp-sys

The crate builds the [QuickWebP](https://github.com/Hafaux/quickwebp) C11 codec in Release mode with CMake and links a static archive. It exposes the [C API](../native/wll.h) and, with the default `alloc` feature, safe Rust wrappers for encoding and decoding straight RGBA8.

For a batch tool that schedules whole images with Rayon, use this configuration. It includes lossy encoding and compressed transparency. Each encoder uses one thread and the build omits the decoder and standalone lossless encoder.

```toml
[dependencies]
quickwebp-sys = { git = "https://github.com/Hafaux/quickwebp", branch = "independent-codec", default-features = false, features = ["alloc", "lossy", "x86-dispatch"] }
```

With a local checkout, replace the `git` and `branch` keys with `path = "../quickwebp"`. To enable all codecs, remove `default-features = false` and the feature list. Commit your application's `Cargo.lock` to pin the revision.

## Encode into a vector

```rust
use quickwebp_sys::{Encoder, Format, WebpError};

fn write_sheet(encoder: &mut Encoder, rgba: &[u8], w: u32, h: u32,
               quality: u8, map: Option<&[u8; 256]>, out: &mut Vec<u8>)
               -> Result<usize, WebpError> {
    encoder.set_alpha_lut(map)?;
    encoder.encode_into(rgba, w, h, Format::LossyCompact { quality }, out)
}
```

Create one `Encoder::new()?` per worker and reuse it. With internal threads enabled, call `encoder.set_threads(1)?` to keep a single worker per image. The cache limit controls the idle workspace retained by each encoder.

- Supply exactly `w * h * 4` bytes of straight RGBA. The encoder borrows this buffer for the call.
- Lossy encodes preserve alpha by default. A table maps the 256 possible alpha values before chroma weighting and mask compression. The encoder copies the table and keeps it until you pass `None` or change the settings. Pass `None` at quality 100 if your application requires exact alpha there. Lossless modes always preserve all four channels.
- The output is appended to the vector. Call `out.clear()` first to reuse its capacity for a new file. The codec asks for the final file size once, then writes into the spare capacity. A failed encode preserves the vector's existing contents.
- The C callback and the raw Rust functions remain available for other allocators. Free native buffers returned by allocating functions with `wll_free`. The caller owns callback storage.

Run the [example](examples/encode.rs) from the repo root.

```sh
magick input.png -depth 8 input.rgba
cargo run --release --example encode -- input.rgba 640 480 output.webp 80
```

## Decode into caller storage

Enable both `alloc` and `decode` for the safe decoder. A build tool can enable this just for tests by adding the same dependency under `[dev-dependencies]` with the `decode` feature. Keep the same path or Git revision in both entries.

```rust
use quickwebp_sys::{Decoder, WebpError};

fn load_sheet(data: &[u8]) -> Result<(u32, u32, Vec<u8>), WebpError> {
    let mut decoder = Decoder::new()?;
    let mut rgba = Vec::new();
    let (width, height) = decoder.decode_into(data, &mut rgba)?;
    Ok((width, height, rgba))
}
```

Reuse the decoder for a batch. `decode_into` appends pixels directly to the vector and leaves existing contents intact on failure. `dimensions` checks the header and the input and pixel limits before reservation. Set positive per-image limits with `set_limits(max_pixels, max_input_bytes, max_workspace_bytes)`.

For a subregion of an existing atlas, pass the slice starting at its top-left pixel to `decode_strided(data, width, height, atlas_stride, &mut pixels[offset..])`. The stride is in bytes. Check that the region fits inside the atlas before calling. The final row needs only the requested pixel bytes. If decoding fails, discard the region.

## Building

Use Rust 1.81 or later and CMake 3.21 or later with Clang or GCC. The x86-64 build needs [SIMDe 0.8.4](https://github.com/simd-everywhere/simde/tree/v0.8.4). Set `SIMDE_ROOT` to the directory containing `simde/arm/neon.h`, or enable `fetch-simde` when a network download is acceptable.

- **Windows x64** uses the standard `x86_64-pc-windows-msvc` Rust target. Install the Windows SDK and the ClangCL toolset for Visual Studio. With Ninja, put `clang-cl` on `PATH`. The build matches Rust's `crt-static` setting. The C sources need Clang's vector extensions.
- **Linux musl** needs a C compiler and sysroot for the same target as Rust. A native musl system can run `cargo build --release --target x86_64-unknown-linux-musl`. When cross-compiling, set the target-specific C compiler and CMake toolchain file. See [building QuickWebP](../docs/build.md).
- **Apple Silicon** builds with the Command Line Tools and CMake.

## Features

| Feature | Default | Effect |
| --- | --- | --- |
| `alloc` | On | Safe `Encoder`, `Format` and `WebpError` on top of the raw bindings |
| `decode` | On | Decode functions for enabled formats and a safe `Decoder` with `alloc` |
| `lossless` | On | Standalone VP8L images |
| `lossy` | On | VP8 images, including alpha |
| `threads` | On | Parallel image processing |
| `x86-dispatch` | On | Select SSE2, SSE4.1 or AVX2 kernels at runtime on x86-64 |
| `fetch-simde` | Off | Allow CMake to fetch pinned headers if missing |

Enable at least one of `lossy` and `lossless`. Unsupported formats return `WLL_ERR_UNSUPPORTED`. Cargo unifies features, so inspect `cargo tree -e features` if another dependency appears to enable extra code. A dev dependency with `features = ["decode"]` can enable round-trip tests while keeping normal release builds small. Read the [decoding limits](../SECURITY.md) before processing untrusted files.
