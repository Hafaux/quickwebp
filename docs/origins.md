# Origins

QuickWebP includes no libwebp source files and does not link libwebp. It is not a clean-room implementation.

- **Before 0.5** the lossless codec was a modified [NovelAI WLL](https://github.com/NovelAI/wll/tree/62546cf5a09a7da8af0c5e1b62905c63e504851f), which contains files derived from libwebp. The lossy codec compiled part of [libwebp 1.6.0](https://github.com/webmproject/libwebp/tree/v1.6.0). Those revisions remain in the Git history under their original notices.
- **Version 0.5** replaced both engines. The authors knew the earlier code. They worked from [RFC 6386](https://www.rfc-editor.org/rfc/rfc6386), [RFC 9649](https://www.rfc-editor.org/rfc/rfc9649), the behavior of libwebp and the older QuickWebP releases, whose tests and optimization ideas carried over.

## Where libwebp's behavior is reproduced on purpose

| Part | What matches |
| --- | --- |
| [analyze.c](../src/vp8/analyze.c), [convert.c](../src/vp8/convert.c) | Segments, quantizers, filter levels, mode choices and the gamma curve for chroma of method 0 |
| [write_blocks.h](../src/vp8/write_blocks.h) | Diffusion of chroma rounding errors |
| [distortion.c](../src/libwebp/distortion.c), [rescale.c](../src/libwebp/rescale.c) | Windows, constants and rounding |
| [include/webp](../include/webp) | Names, types and constants of the public interface |

## Tables and dependencies

[vp8_tables.py](../scripts/vp8_tables.py) generates [tables.h](../src/vp8/tables.h) from RFC 6386. Its numbers are the same in every VP8 codec. x86-64 builds use SIMDe, and the optional PNG support of the CLI uses libpng and zlib. See [NOTICE](../NOTICE).
