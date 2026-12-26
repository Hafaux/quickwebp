# libwebp C interface

[Build from the repository root](build.md) and link `WebP::webp`. The project supplies [the public headers](../include/webp) and implements libwebp 1.6's 73 public codec functions. Use `-DBUILD_SHARED_LIBS=OFF` for a static archive. Keep QuickWebP and Google libwebp in separate install prefixes.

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
- Lossless files can be larger than libwebp's at every method. Drawn images with
  smooth shadows, small text or hundreds of small sprites were 20–30% larger at
  methods 2–4, which prefer speed, and some gradients more. Method 0 can take twice
  as much: its search only looks for smooth areas, few colors and patterns that repeat
  as a whole. Methods 5–6 were at most 30% larger, except for files of a few hundred bytes.
- Sharp YUV, near-lossless processing, dithering, alpha quantization, JPEG
  size emulation, and searches for target size or PSNR use QuickWebP algorithms.
  Near-lossless encoding skips color rounding when it saves no bytes.
  As in libwebp, `target_size` and `target_PSNR` need `pass` above its default of 1.
  `partition_limit` has an effect only at 100, where it avoids small prediction blocks.
  `image_hint` and `use_delta_palette` have no effect. `low_memory` limits threads.
- Progress callbacks run once per stage. Statistics describe the finished
  file. `extra_info_type` 7 reports the block's mean squared error.
- Decoder differences can include dithering noise, architecture-specific
  rounding during resizing, when incremental rows become available and how
  incomplete files are handled. Incremental VP8 decoding keeps full YUV planes.
- Some damaged files decode with only one of the two libraries. For example, ours
  also reports damage outside of a crop, and pixels that need bits after the end of
  their chunk. In 22,556 damaged files, 22 decoded only here and 87 only with libwebp.
- Resizing is limited to widths below 16.8 million, where libwebp's sums overflow.
- Five results differ on purpose. If a lossy file turns segments on without giving their
  settings, blocks use the quantizer of the frame, as RFC 6386 describes. libwebp uses zero.
  Resizing keeps the color where libwebp 1.6 overflows:
  when shrinking more than about 16 million pixels to a few, or enlarging an image or
  chroma plane one pixel wide. `MODE_YUV` never writes to a leftover alpha pointer.
  `WebPValidateDecoderConfig` accepts the crops that `WebPDecode` accepts.
  libwebp's cropped decode can differ from its own full decode of paletted, horizontally
  filtered compressed alpha; ours matches the full decode.
- This interface checks the container as leniently as libwebp. The core API, the command line
  tool and the bindings are stricter: the RIFF size has to be even and within the data, every
  chunk has to be complete, and the image, its alpha and VP8X can occur only once and in
  order. In a few cases they accept more, such as VP8X without RIFF.
- The separate mux, demux, decoder-only and SharpYUV libraries and private
  libwebp symbols are outside this interface. The original mux and demux
  libraries rely on private symbols. Keep them paired with the original codec.
  Targets must be little-endian and 64-bit.

To run the optional comparisons, pass `-DWEBP_COMPAT_REFERENCE_HEADERS=/path/to/libwebp-1.6.0/src`
and `-DWEBP_COMPAT_REFERENCE=/path/to/libwebp.so` when configuring on Unix.
