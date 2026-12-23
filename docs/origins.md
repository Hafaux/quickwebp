# Engineering origins

QuickWebP builds a still-image codec from two sources. Its lossless codec began as [NovelAI WLL](https://github.com/NovelAI/wll/tree/62546cf5a09a7da8af0c5e1b62905c63e504851f). Its lossy codec builds on [Google libwebp 1.6.0](https://github.com/webmproject/libwebp/tree/v1.6.0). QuickSprites is a separate compositing library developed here. For redistribution terms see [LICENSE](../LICENSE), [NOTICE](../NOTICE) and the component notices below.

| Part | Upstream starting point | Local work |
| --- | --- | --- |
| [Lossless WebP](../native/) | WLL's encoder, decoder and buffer cache, including libwebp-derived code | Parallel Fast, Compact, parallel decoding, alpha handling, limits and scheduling |
| [Lossy WebP](../lossy/) | libwebp VP8 syntax, transforms, prediction, filters and pixel conversion | Parallel encoding, two prediction and quantization strategies, staged decoding and integration with lossless alpha |
| [QuickSprites](../sprites/) | Uses the codec through an optional function table | Packing, frame maps, transforms, compositing and reusable draw lists |
| Interfaces | WLL's public C API and memory ownership conventions | [C extensions](../native/wll.h), [Python codec](../quickwebp.py), [Python sprites](../quicksprites.py), [CLI](../cli/) and [CMake package](build.md) |

## Lossless WebP

WLL already preserved all four RGBA channels, including colors behind fully transparent pixels. Its Fast encoder used subtract-green, the Select predictor and equality masks for repeated pixels. It also supplied the high-effort lossless encoder, histogram clustering, backward references, combined prefix-code tables in the decoder and reusable scratch buffers.

In the 0.4.0 source, 10 of the 21 files from WLL's `src/` directory are byte-identical and 11 are modified. The seven additional files in [native](../native/) include helpers split from the original encoder. A new filename does not imply that all of its contents originated here.

- [Fast encoding](../native/fast.c) processes strips in parallel. [Job planning](../native/encode_jobs.h) keeps copies from crossing unsafe cuts and assigns bit offsets so independent writers can produce WLL Fast bytes.
- [Compact encoding](../native/compact.c) adds a separate search for predictors, color transforms and cache sizes. The [indexed path](../native/indexed.h) checks palette membership and repeated rows against the actual pixels.
- [Decoding](../native/dec.c) can overlap row reconstruction and symbol reading. Independent work is used only after its starting bit offset and references have been verified. A serial path handles other cases.
- [Scratch storage](../native/mem.c) distinguishes reusable buffers from a decoder's total working budget. The [C guide](codec.md#upgrading-c-applications) explains how to select WLL's older high-effort algorithm.

## Lossy WebP

[third_party/libwebp](../third_party/libwebp/) contains a source subset from the upstream 1.6.0 release, including [COPYING](../third_party/libwebp/COPYING), [AUTHORS](../third_party/libwebp/AUTHORS) and [PATENTS](../third_party/libwebp/PATENTS). [vendor.py](../workbench/vp8/vendor.py) records how to extract it. The source subset is compiled into the codec. The binaries have no runtime dependency on a separately installed libwebp.

Some private upstream functions are available only inside their C translation units. [sources.py](../lossy/sources.py) lists the units included directly by QuickWebP and omits them from the separate compilation list. See also the [CMake source selection](../cmake/QuickWebPSources.cmake). Upstream and local code execute together in these paths.

| Stage | What QuickWebP changes |
| --- | --- |
| [Color import](../lossy/color.c) | Splits RGBA conversion into parallel work while retaining upstream gamma tables and transparency weighting |
| [Encoding](../lossy/encode.c) | Schedules dependent macroblock rows, reconstructs blocks and writes multiple token partitions |
| [Compact preset](../lossy/dense.h) | Compares predictors and estimates the compression cost of retaining quantized coefficients |
| [Alpha](../lossy/alpha.c) | Chooses a reversible filter or raw storage, using the [lossless encoder](../native/alpha_encode.h) and [mask decoder](../native/alpha_mask.h) |
| [Decoding](../lossy/decode.c) | Separates mode reading, coefficients, reconstruction and output into a [pipeline](../lossy/pipeline.h) with [partition workers](../lossy/partitions.h) |

For a comparison with upstream encoders, see [lossy presets](presets.md). A speed ratio for complete programs depends on presets, caller count, hardware and output size. It cannot isolate the cost of one implementation detail.

## QuickSprites and platform support

[QuickSprites](../sprites/README.md) packs frames in [pack.c](../sprites/pack.c), samples pixels in [raster.c](../sprites/raster.c) and renders ordered layers in [render.c](../sprites/render.c). It can run on raw surfaces alone. The optional [WebP callback table](../sprites/quicksprites.h) connects a decoder when needed. The [CPython extension](../sprites/python/collect.c) accelerates preparing and replaying batches. The Python wrapper has a fallback for installations without that extension.

The implementation uses C11 with Clang blocks and vector intrinsics. Apple builds use the system dispatch runtime. [Linux](../platform/linux/threads.c) uses POSIX threads and [Windows](../workbench/windows/threads.c) uses the system thread pool. Linux and Windows compile the included [Swift Blocks runtime](../platform/linux/blocks/) at [revision 20b4c8b](https://github.com/swiftlang/swift-corelibs-libdispatch/tree/20b4c8b2e168a20a661edf8ce9c2bcc6dc79793b/src/BlocksRuntime), with its [license](../platform/linux/blocks/LICENSE). The x86-64 packages translate NEON operations with [SIMDe 0.8.4](https://github.com/simd-everywhere/simde/tree/v0.8.4), alongside platform-specific vector paths.

The [optional PNG interface](../cli/png.c) links libpng and zlib into the CLI in the native downloads. Their notices ship alongside the program. Comparison libraries and benchmark corpora are separate from the runtime.
