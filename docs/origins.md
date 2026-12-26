# Origins

QuickWebP includes no libwebp source files and does not link libwebp. It is not a clean-room implementation.

- **Before 0.5** the lossless codec was a modified [NovelAI WLL](https://github.com/NovelAI/wll/tree/62546cf5a09a7da8af0c5e1b62905c63e504851f), which contains files derived from libwebp. The lossy codec compiled part of [libwebp 1.6.0](https://github.com/webmproject/libwebp/tree/v1.6.0). Those revisions remain in the Git history under their original notices.
- **Version 0.5** replaced both engines. The new implementations follow [RFC 6386](https://www.rfc-editor.org/rfc/rfc6386) and [RFC 9649](https://www.rfc-editor.org/rfc/rfc9649). The authors were familiar with the earlier code, reused tests and optimization ideas from previous releases, and compared the results with libwebp.

## Intentional matches with libwebp

| Part | What matches |
| --- | --- |
| [analyze.c](../src/vp8/analyze.c), [convert.c](../src/vp8/convert.c) | Segments, quantizers, filter levels, mode choices and the gamma curve for chroma of method 0 |
| [write_blocks.h](../src/vp8/write_blocks.h) | Diffusion of chroma rounding errors |
| [distortion.c](../src/libwebp/distortion.c), [rescale.c](../src/libwebp/rescale.c) | Windows, constants and rounding |
| [include/webp](../include/webp) | Names, types and constants of the public interface |

## Tables and dependencies

[vp8_tables.py](../scripts/vp8_tables.py) generates [tables.h](../src/vp8/tables.h) from the VP8 tables in RFC 6386. x86-64 builds use SIMDe. The CLI uses libpng and zlib for optional PNG support. See [NOTICE](../NOTICE).
