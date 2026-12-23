# libwebp C interface

Build QuickWebP for programs that call the 73 public functions in libwebp 1.6's
`encode.h`, `decode.h` and `types.h`. The optional library uses QuickWebP for
encoding and decoding. Its [headers](NOTICE) reproduce the public interface.

Use trusted still images. Install into a separate directory to avoid overwriting
an existing libwebp installation.

## Build and use

```sh
cmake -S compat/libwebp -B build-webp -DCMAKE_BUILD_TYPE=Release
cmake --build build-webp --parallel
ctest --test-dir build-webp --output-on-failure
cmake --install build-webp --prefix "$PWD/install-webp"
```

On x86-64, set `SIMDE_ROOT` or pass `-DQUICKWEBP_FETCH_SIMDE=ON`.
Set `CMAKE_PREFIX_PATH` to your install directory to use either CMake target.

```cmake
find_package(WebP CONFIG REQUIRED)
target_link_libraries(app PRIVATE WebP::webp)  # or WebP::webp_static
```

For `pkg-config`, add the installed `lib/pkgconfig` directory to `PKG_CONFIG_PATH`
and use `pkg-config --cflags --libs libwebp`. The static archive contains the
codec. Link it once.

## What to expect

- Existing C and C++ programs can use the original libwebp 1.6 headers.
  Shared builds use the corresponding library names, including `libwebp.so.7`
  and `libwebp.7.dylib`.
- QuickWebP rounds quality to an integer. Lossy methods 0–1 select effort 0
  and 2–6 select effort 1. Lossless methods 0–1 select effort 0. Methods
  2–4 use effort 1 below quality 90 and effort 2 at 90 or higher.
  Methods 5–6 always use effort 2. File sizes and quality vary by encoder.
- Sharp YUV, near-lossless processing, dithering, alpha quantization, JPEG
  size emulation, and searches for target size or PSNR use QuickWebP algorithms.
  `image_hint` and `use_delta_palette` have no effect. `low_memory` limits threads.
- Progress callbacks run once per stage. Statistics describe the finished
  file. `extra_info_type` 7 reports the block's mean squared error.
- Decoder differences can include dithering noise, architecture-specific
  rounding during resizing, when incremental rows become available and how
  incomplete files are handled. Incremental VP8 decoding keeps full YUV planes.
- The separate mux, demux, decoder-only and SharpYUV libraries and private
  libwebp symbols are outside this interface. The original mux and demux
  libraries rely on private symbols. Keep them paired with the original codec.
  Targets must be little-endian and 64-bit.

To run the optional comparisons, pass `-DWEBP_COMPAT_REFERENCE_HEADERS=/path/to/libwebp-1.6.0/src`
and `-DWEBP_COMPAT_REFERENCE=/path/to/libwebp.so` when configuring on Unix.
