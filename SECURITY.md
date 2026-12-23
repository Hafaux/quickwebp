# Reporting a problem privately

Use **Security → Report a vulnerability** on the repository if the button
is available. For a private checkout without that button, contact the
maintainer through the private channel used to arrange access. If neither
is available, ask for a private contact in a discussion without posting
technical details or files. Please keep reports and reproductions private
until a fix is available.

Include the release version or commit, operating system, CPU architecture,
build options, affected operation and the smallest reproduction you can
share safely. Remove private pixels, paths, credentials and other sensitive
information from files and logs. We investigate issues on the latest release
and the main branch. There is no maintenance commitment for older releases.

## Input and memory model

QuickWebP is experimental. Use trusted still images. Local regression checks
and comparisons with other decoders do not constitute an independent audit.
For uploads or other untrusted data, isolate the entire operation in a
low-privilege process and enforce input size, memory, CPU time, elapsed time
and concurrent request limits outside that process.

The default decoder limits are 32,000,000 pixels, 256 MiB of compressed input
and 512 MiB of codec workspace per decoder. The workspace includes cached
and active decoder scratch buffers, including VP8 reconstruction bands. Account
separately for caller memory, output pixels, stacks, the allocator, runtime
overhead, encoders, image format conversion and sprite surfaces. A 32 million
pixel RGBA output alone occupies 128 million bytes. Several concurrent
callers or sprite workers can each have an active decoder.

- The C header describes `wll_decoder_set_limits`. Set limits before allocating
  caller-owned output or use `wll_decoder_decode_alloc`. Header inspection
  alone does not validate the rest of the file.
- Python checks `max_pixels` per decode. `Codec(max_input_bytes=...,
  max_workspace_bytes=..., cache_limit=...)` controls compressed input,
  active workspace and reuse. A cache limit of zero disables retention.
- The CLI applies its own file and pixel bounds. Raising `--max-pixels`
  can increase the allowed workspace. `info` reads the file without decoding
  pixels. See the CLI guide for details.

Do not share a live encoder, decoder or mutable render context across
simultaneous calls. Keep input buffers unchanged and output buffers exclusive
until the native call completes. Treat output after a failed decode as
unspecified.
