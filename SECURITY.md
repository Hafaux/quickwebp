# Security

The decoder has not had a security audit. For untrusted uploads, isolate decoding in a low-privilege process. Enforce file size, memory, CPU time, elapsed time and concurrency limits outside that process.

## Input and memory model

QuickWebP contexts default to 32 million pixels, 256 MiB of compressed input and 512 MiB of decoder workspace. Budget separately for input, output (4 bytes per RGBA pixel) and encoder memory. Idle encoders and decoders each retain up to 64 MiB by default. Standard `WebP*` functions have no configurable context limits. `WebPAnimDecoder` accepts up to 32 million canvas pixels and cumulative times that fit a signed 32-bit millisecond timestamp.

Native animation defaults also limit playback to 10,000 frames and 256 million pixels summed over full canvases. Set `qw_anim_limits` before opening or encoding. The decoder workspace includes a frame buffer. Budget separately for the canvas and index. Python and JavaScript return all frames in memory. Lower `max_total_pixels` or `maxTotalPixels` to cap their combined RGBA size at four bytes per pixel.

- **C** — Use `qw_decoder_set_limits` and call `qw_decoder_check` before allocating output, or use `qw_decoder_decode_alloc`.
- **Python** — Set `max_pixels` per decode and `max_input_bytes` and `max_workspace_bytes` on `Codec`.
- **Node.js and Bun** — Set `maxPixels`, `maxInputBytes` and `maxWorkspaceBytes` on `Codec`.
- **CLI** — Raising `--max-pixels` can increase the workspace limit. Compressed WebP input stays capped at 256 MiB. Animations are limited to 10,000 frames, with no cap on total pixels.

Use one context per concurrent caller. Keep input stable, give the decoder exclusive access to output and discard partial output on failure.

## Report an issue

Use **Security → Report a vulnerability** on GitHub or contact the maintainer privately. Include the revision, operating system, CPU, build options and a minimal example without private data.
