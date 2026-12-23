# quickwebp command-line tool

`quickwebp` encodes, decodes and inspects still WebP files. It is a small C11 program on top of the [public C API](../native/wll.h) and does not use Python.

```sh
quickwebp encode picture.png picture.webp
quickwebp encode --mode lossy-compact --quality 85 photo.png photo.webp
quickwebp decode picture.webp picture.png
quickwebp info *.webp
```

`info` reports the dimensions, format, alpha flag and size of each file.

```
picture.webp: 640x480, lossless, alpha, 48210 bytes
```

## Encoding modes

A full build supports all four modes. A lossless-only build accepts Fast and Compact. A lossy-only build requires an explicit `-m lossy` or `-m lossy-compact` so omitting the mode can never silently discard color detail.

| `--mode` | Result |
| --- | --- |
| `fast` (default) | Lossless, for the shortest encoding time |
| `compact` | Lossless, usually smaller |
| `lossy` | Lossy color with exact alpha, for the shortest encoding time |
| `lossy-compact` | Lossy color with exact alpha, usually smaller |

The lossless modes keep every RGBA byte, including the colors of fully transparent pixels. `--quality` takes a whole number from 0 to 100, applies to the lossy modes only and defaults to 75.

## Options

| Option | Commands | Meaning |
| --- | --- | --- |
| `-m`, `--mode MODE` | encode | See above |
| `-q`, `--quality N` | encode | 0 to 100 for the lossy modes |
| `-r`, `--raw WxH` | encode | Read the input as raw RGBA bytes of this size |
| `-o`, `--format FORMAT` | decode | `png`, `pam`, `ppm` or `rgba`. The default follows the output's extension |
| `-t`, `--threads N` | encode, decode | 1 to 16. The default, 0, chooses up to 16 by image size |
| `-f`, `--force` | encode, decode | Replace the output if it exists |
| `-p`, `--max-pixels N` | encode, decode | Refuse larger images. The default is 32,000,000 and the maximum 268,435,456 |
| `-v`, `--verbose` | encode, decode | Print a summary to stderr |

`--name=value` also works. `--` ends the options, for file names that start with a dash. `--help` and `--version` need no command.

Each side of an image can have up to 16,384 pixels, or 16,383 in the lossy modes.

The tool reads the input into memory and allows 8 bytes per permitted pixel plus 64 MiB for headers and metadata. The decoder allows 512 MiB of workspace or 16 bytes per permitted pixel, whichever is larger. Input, output and image conversion buffers use additional memory. Raising `--max-pixels` raises these bounds. `info` uses the full format limit for file size and inspects headers without decoding the pixels.

## Formats

| Format | Encode from | Decode to |
| --- | --- | --- |
| PNG, if built with libpng | All color types. 16-bit channels are reduced to 8 bits with a note | 8-bit RGBA |
| PAM (`P7`) | 8-bit gray or RGB, with or without alpha | 8-bit RGBA |
| PPM (`P6`) | 8-bit RGB | 8-bit RGB, opaque images only |
| PGM (`P5`) | 8-bit gray | |
| Raw RGBA | With `--raw WxH`. The size has to match exactly | Packed rows without a header |

`encode` recognizes its input by content. All pixels are straight RGBA, that is, not premultiplied by alpha.

Color values are copied as stored. The tool does not read or write color profiles, gamma, EXIF orientation or other metadata. Convert images with other color spaces to sRGB first. Of an animated PNG, only the default image is encoded. Animated WebP files are refused.

## Pipes

`-` stands for stdin or stdout. `decode` then needs `--format`.

```sh
quickwebp decode picture.webp - --format pam | quickwebp encode --mode compact - smaller.webp
ffmpeg -i clip.mp4 -frames:v 1 -f rawvideo -pix_fmt rgba - | quickwebp encode --raw 1920x1080 - frame.webp
```

## Files and errors

An existing output is never replaced without `--force`. With it, the new file is written next to the old one and then renamed, so a failed write leaves the old file intact. On macOS and Linux, `--force` follows symbolic links to existing regular files. Devices and pipes are written directly. Windows accepts Unicode paths. An incomplete output is removed after a write error. Interrupting the tool during a write can leave a partial file.

Messages go to stderr. The exit code is 0 for success, 1 if a file could not be processed and 2 for incorrect arguments. `info` continues after a bad file and then returns 1.

The codec is experimental and intended for [trusted inputs](../SECURITY.md).

## Build and test

The root CMake project builds the tool as the target `quickwebp_cli`.

```sh
cmake -S . -B build -DCMAKE_C_COMPILER=clang
cmake --build build
ctest --test-dir build -R quickwebp_cli --output-on-failure
```

PNG support needs libpng 1.6 with its headers. `-DQUICKWEBP_CLI_PNG=ON` requires it, `OFF` leaves it out and `AUTO`, the default, uses it if found. Only the tool links to libpng. `quickwebp --version` shows whether PNG is enabled.

[The tests](tests/check_cli.py) need Python 3.9 or later and no packages. Run them directly against an existing binary with the following command.

```sh
python3 cli/tests/check_cli.py build/bin/quickwebp
```
