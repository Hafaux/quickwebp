# quickwebp CLI

```sh
quickwebp -q85 photo.jpg
quickwebp --lossless logo.png
quickwebp decode logo.webp restored.png
quickwebp encode --out-dir converted *.png
quickwebp animate --duration 80,120 first.png second.png clip.webp
quickwebp decode --frame 2 clip.webp second-frame.png
quickwebp info --json *.webp
```

A single filename writes a sibling `.webp`, or a `.png` for WebP input. To choose another name, use `encode INPUT OUTPUT` or `decode INPUT OUTPUT`.

For batches, create the output directory first. Duplicate output names stop the batch before writing. Other errors skip that file. In PowerShell, use `quickwebp encode --out-dir converted (Get-ChildItem -File *.png).FullName`.

`info` reads headers without decoding pixels. `--json` returns an array in input order. Each entry has a `path` and either image details or an `error` code. Animation details include `frame_count`, `loop_count` and `duration_ms`.

`animate` reads equal-sized frames in the same formats as `encode`, plus still WebP. Supply one duration for all frames or one per input. `decode --frame` returns the full displayed canvas.

| Option | Meaning |
| --- | --- |
| `-l`, `--lossless` | Preserve all RGBA bytes, including RGB under zero alpha |
| `-e`, `--effort` | 0 (default), 1 or 2 (lossless only) |
| `-q`, `--quality` | Lossy color quality 0–100, default 75. Even 100 stays lossy without `--lossless` |
| `-r`, `--raw WxH` | Read exactly `4 × W × H` bytes of straight RGBA |
| `-o`, `--format` | Decode to `png`, `pam`, `ppm` or `rgba`. Defaults to the output extension |
| `-d`, `--duration` | Milliseconds per frame (default 100) or a comma-separated list |
| `-L`, `--loop` | Loop count 0–65535 (default 0, repeat forever) |
| `-n`, `--frame` | Frame to decode, starting at 1 |
| `-t`, `--threads` | 0 selects automatically, 1–16 sets a limit |
| `-p`, `--max-pixels` | Reject larger images. Default 32,000,000 |
| `-f`, `--force` | Replace an existing output. Encoding never replaces a PNG, JPEG, PAM, PPM or PGM path |
| `-v`, `--verbose` | Report to stderr |

## Formats and pipes

Encode accepts 8-bit binary PAM, PPM and PGM, raw RGBA, PNG and 8-bit grayscale or RGB JPEG. Run `quickwebp --version` to check PNG and JPEG support. JPEG input follows EXIF orientation. The CLI reduces 16-bit PNG to 8 bits and discards metadata and color profiles. PPM output requires an opaque image.

Use `-` for stdin or stdout. Supply `--format` when decoding to stdout.

```sh
quickwebp decode picture.webp - --format pam | quickwebp encode --lossless -e 1 - smaller.webp
```

The CLI reads the entire file into memory. See [decoder limits](../SECURITY.md#input-and-memory-model).

Exit codes are 0 for success, 1 for a file error and 2 for invalid arguments. `info` continues after a bad file.
