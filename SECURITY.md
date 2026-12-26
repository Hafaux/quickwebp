# Security

QuickWebP is experimental. The decoders are tested with damaged files under sanitizers, but nobody has audited them. Use trusted still images. For untrusted uploads, isolate decoding in a low-privilege process and enforce input size, memory, CPU time, elapsed time and concurrency limits outside that process.

## Input and memory model

Standard `WebP*` functions do not enforce the QuickWebP context limits. For bounded decoding, use a `qw_decoder` from `<webp/quickwebp.h>`. Its defaults are 32 million pixels, 256 MiB compressed input and 512 MiB workspace. Workspace includes active and cached decoder scratch storage. Encoders have no workspace cap. Budget separately for input, output, encoder memory and thread stacks. An RGBA output uses four bytes per pixel.

- Set `qw_decoder_set_limits`, then call `qw_decoder_check` before allocating output, or use `qw_decoder_decode_alloc`, which does the same. Neither proves that the pixels are intact.
- Python exposes `max_pixels` per decode and `max_input_bytes`, `max_workspace_bytes` and `cache_limit` on `Codec`.
- Node.js and Bun accept `maxPixels`, `maxInputBytes`, `maxWorkspaceBytes` and `cacheLimit` on `Codec`.
- Raising `--max-pixels` in the CLI can increase the decode workspace limit. Compressed WebP input stays capped at 256 MiB.

Use one context per caller. Keep input stable and output exclusive until a call returns. Discard output after a failed decode.

## Report an issue

Use **Security → Report a vulnerability** on GitHub if available, or contact the maintainer privately. If you need contact details, ask without posting the reproduction. Include the revision, operating system, CPU, build options and a minimal example stripped of private data.
