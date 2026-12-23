# libwebp C interface

[Build from the repository root](../../docs/build.md) and link `WebP::webp`. The project supplies [the public headers](../../include/webp) and implements libwebp 1.6's 73 public codec functions. Use `-DBUILD_SHARED_LIBS=OFF` for a static archive. Keep QuickWebP and Google libwebp in separate install prefixes.

## What to expect

- Existing C and C++ programs can use the original libwebp 1.6 headers.
  Shared builds use the corresponding library names, including `libwebp.so.7`
  and `libwebp.7.dylib`.
- The simple encoders use one worker and effort 1. The lossless calls preserve
  RGB behind zero alpha. When using `WebPEncode`, set `exact = 1` for that guarantee.
- QuickWebP rounds quality to an integer. Lossy methods 0–1 select effort 0
  and 2–6 select effort 1. Lossless methods 0–1 select effort 0. Methods
  2–4 use effort 1 below quality 90 and effort 2 at 90 or higher.
  Methods 5–6 always use effort 2. File sizes and quality vary by encoder.
- Sharp YUV, near-lossless processing, dithering, alpha quantization, JPEG
  size emulation, and searches for target size or PSNR use QuickWebP algorithms.
  Near-lossless encoding skips color rounding when it saves no bytes.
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
