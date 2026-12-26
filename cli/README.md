# quickwebp CLI

```sh
quickwebp encode --lossless input.png image.webp
quickwebp encode -q 85 -e 1 photo.png photo.webp
quickwebp decode image.webp output.png
quickwebp info *.webp
```

`info` reads headers and reports dimensions, format, alpha and size. It does not validate the compressed pixels. Container checks match the core API and bindings, which are stricter than the [libwebp interface](../docs/libwebp.md#what-to-expect) about RIFF sizes and trailing or malformed chunks.

| Option | Meaning |
| --- | --- |
| `-l`, `--lossless` | Preserve all RGBA bytes, including RGB under zero alpha |
| `-e`, `--effort` | 0 fastest (default), 1 more compression, 2 extra lossless search |
| `-q`, `--quality` | Lossy color quality 0–100, default 75. Even 100 stays lossy without `--lossless` |
| `-r`, `--raw WxH` | Read exactly `4 × W × H` bytes of straight RGBA |
| `-o`, `--format` | Decode to `png`, `pam`, `ppm` or `rgba`. Defaults to the output extension |
| `-t`, `--threads` | 0 selects automatically, 1–16 sets a limit |
| `-p`, `--max-pixels` | Reject larger images. Default 32,000,000 |
| `-f`, `--force` | Replace an existing output |
| `-v`, `--verbose` | Report to stderr |

## Formats and pipes

Encode accepts binary PAM, PPM and PGM with 8-bit channels, raw RGBA and optional PNG. Run `quickwebp --version` to check PNG support. The CLI reduces 16-bit PNG to 8 bits and skips profiles, orientation and metadata. PPM output requires an opaque image.

Use `-` for stdin or stdout. Supply `--format` when decoding to stdout.

```sh
quickwebp decode picture.webp - --format pam | quickwebp encode --lossless -e 1 - smaller.webp
```

The tool holds the input in memory. Raising `--max-pixels` can also raise the allowed input size and decoder workspace. Use [trusted inputs](../SECURITY.md).

Exit codes are 0 for success, 1 for a file error and 2 for invalid arguments. `info` continues after a bad file.
