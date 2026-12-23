# Engineering origins

The 0.5 source tree implements still WebP in [VP8](../vp8/), [VP8L](../vp8l/) and [the container reader](../native/frame.c). No production target compiles, links or loads Google libwebp. The same applies to the CLI, QuickSprites, Python package and Rust crate. Several optional interoperability tests and benchmark controls still use independent builds of libwebp or Pillow.

## What came from where

| Component | Origin and implementation |
| --- | --- |
| [Public C interface](../native/wll.h) and [buffer cache](../native/mem.c) | Adapted from [NovelAI WLL](https://github.com/NovelAI/wll/tree/62546cf5a09a7da8af0c5e1b62905c63e504851f). These three files, including [mem.h](../native/mem.h), retain the Anlatan copyright. The shared API preserves the `wll_` prefix for compatibility. |
| [Container](../native/frame.c) and [API implementation](../native/api.c) | QuickWebP parses RIFF, VP8X, ALPH and the two image headers, enforces resource limits, manages encoder and decoder contexts and writes to caller-owned storage. |
| [VP8 reader](../vp8/read.c) | Key-frame syntax, coefficient partitions, prediction, integer reconstruction and loop filtering follow [RFC 6386](https://www.rfc-editor.org/rfc/rfc6386). The [color stage](../vp8/read_rgba.c) upsamples and converts to straight RGBA8. |
| [VP8 writer](../vp8/write.c) | QuickWebP implements [RGB import](../vp8/convert.c), [analysis](../vp8/analyze.c), [block decisions](../vp8/write_blocks.h), [compact quantization](../vp8/write_compact.h), [token coding](../vp8/write_symbols.h) and [range coding](../vp8/write_bool.h). The fast mode targets the decoded appearance of libwebp method 0, including behavior inferred from reference encodes. |
| [Transparency](../vp8/opacity.c) | Raw and compressed alpha, all four filters and optional caller mapping. The compressed form shares the VP8L image grammar. |
| [VP8L writer](../vp8l/write.c) and [reader](../vp8l/read.c) | New implementations of the lossless format in [RFC 9649](https://www.rfc-editor.org/rfc/rfc9649). The encoder plans predictors, palettes, backward references and prefix codes. The reader decodes a stream with optional parallel slices, applies inverse transforms and preserves all RGBA bytes. |
| [QuickSprites](../sprites/README.md) | Separate compositor developed here. It accepts a callback table for decoding WebP. Packing, rasterization, sampling and ordered blending also work on raw RGBA alone. |
| Front ends | [C](../native/wll.h), [Rust](../rust/README.md), [Python codec](../quickwebp.py), [Python sprites](../quicksprites.py) and [CLI](../cli/README.md). |

The [VP8 tables](../vp8/tables.h) contain numerical constants from sections 11, 13 and 14 of RFC 6386. To reproduce them from the [plain-text RFC](https://www.rfc-editor.org/rfc/rfc6386.txt), use

```sh
python3 workbench/vp8/spec.py rfc6386.txt | cmp - vp8/tables.h
```

The build uses the checked-in header. It does not download the specification.

## History and verification

[Version 0.4.0](https://github.com/Hafaux/quickwebp/tree/v0.4.0) used a modified WLL codec, including libwebp-derived files, and vendored part of libwebp 1.6.0. The [0.4.0 origins guide](https://github.com/Hafaux/quickwebp/blob/v0.4.0/docs/origins.md) describes that version. Its downloads and performance reports concern that implementation.

The replacement kept existing API contracts, test cases and optimization ideas. Development used the published formats, observations of external codecs and comparisons with older QuickWebP releases. Prior familiarity with earlier implementations informed the work. We make no formal clean-room claim. A matching decoded image does not imply identical bitstreams. [Tests](../tests/README.md) cover both interoperability directions and details such as padding, transparency, thread determinism and resource limits.

## Platform code and optional dependencies

C11 callbacks use system dispatch on Apple platforms, a [POSIX pool](../platform/linux/threads.c) on Linux and the [system thread pool](../platform/windows/threads.c) on Windows. The [thread-free build](build.md#static-embedding) omits this runtime. Neither configuration needs Clang Blocks or the Swift Blocks runtime.

Arm uses NEON intrinsics. On x86-64, [SIMDe 0.8.4](https://github.com/simd-everywhere/simde/tree/v0.8.4) translates NEON operations alongside native SIMD kernels. [CPU selection](../platform/x86/dispatch.c) checks instruction-set and operating-system support. Optional CLI PNG support uses libpng and zlib. The Python batch accelerator uses the CPython stable ABI. See [LICENSE](../LICENSE) and [NOTICE](../NOTICE) for attribution.
