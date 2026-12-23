# Performance and correctness

## Version 0.5 preview

[Measured revision](https://github.com/Hafaux/quickwebp/tree/cac44e46298a5cf0920101405428cb9bc6f5a9f1) · [Numerical results](../evidence/v05-results.json) · [Replay script](../workbench/replay-codec.sh)

These are native, in-memory calls on one 12-core Apple M6 with 16 GiB RAM, macOS 27.2.1 and Apple Clang 21. QuickWebP 0.5 and 0.4.0 were built with `-O3 -mcpu=native -flto`. The times include scheduling, encoding to a complete WebP and freeing the encoded output. Decoders write to an existing buffer. File reads, converting test inputs to RGBA and pixel checks happen outside the timer. Results for shipped portable builds, other CPUs or applications doing their own parallel scheduling may differ.

### Lossy WebP at quality 75

We measured 2,565 [QOI benchmark](https://qoiformat.org/benchmark/) originals with 1,175,271,591 pixels. This is the larger part of the existing [split](../evidence/diagnostic-split.json). During 0.5 development we used this set to check decoder performance and fix prediction ties. Treat these results as a repeat measurement on known inputs. The earlier `reserved` file name is preserved for reproducibility.

Each image used one native call per implementation per round. We shuffled the order of the implementations over three rounds, took the median for each image and summed those medians. QuickWebP used automatic scheduling. The libwebp controls used `thread_level=1` to enable their own threading. CPU seconds sum across the entire process. The [libwebp snapshot](https://github.com/webmproject/libwebp/tree/7dbad401961690e1803006f638add386ac38e6c4) was a Release build with native CPU targeting and LTO.

| Encoder | Elapsed s | CPU s | WebP bytes | RGB PSNR dB | Luma SSIM |
| --- | ---: | ---: | ---: | ---: | ---: |
| QuickWebP 0.5 Fast | 0.881 | 4.607 | 102,928,834 | 34.884 | 0.97438 |
| QuickWebP 0.4 Fast | 1.017 | 5.733 | 102,981,642 | 34.884 | 0.97438 |
| libwebp method 0 | 10.202 | 12.670 | 111,873,546 | 34.884 | 0.97438 |
| libwebp method 0, raw alpha | 9.334 | 10.303 | 529,092,048 | 34.884 | 0.97438 |
| QuickWebP 0.5 Compact | 0.968 | 5.850 | 86,966,698 | 34.953 | 0.97510 |
| QuickWebP 0.4 Compact | 1.152 | 7.737 | 87,542,922 | 34.953 | 0.97456 |
| libwebp method 2 | 18.166 | 22.705 | 90,836,396 | 34.701 | 0.97492 |
| libwebp method 4 | 31.734 | 38.393 | 87,019,834 | 34.745 | 0.97526 |

Fast took 13.41% less time than 0.4 and matched every decoded RGBA byte from libwebp method 0. Compact took 15.98% less time than 0.4. Its total was 0.06% smaller than method 4. Compact's PSNR was higher and its SSIM lower than method 4 on this set. Equal numeric settings do not guarantee equal visual quality.

Relative to the standard libwebp method 0, Fast achieved 11.6× the throughput and used 8.0% fewer bytes. Turning off alpha compression made method 0 faster and increased its output to 529.1 MB. Compared to that configuration, Fast achieved 10.6× its throughput. Compact achieved 32.8× the throughput of method 4.

Each encoder preserved all alpha bytes. QuickWebP's one-worker and automatic outputs were byte-identical. We decoded the files with libwebp 1.6.0 and computed visible RGB PSNR over black and pixel-weighted luma SSIM on non-overlapping 8×8 windows, including partial edges. See the [metrics](../workbench/vp8/quality.c).

A separate 64-image development run capped each codec at **one worker**. Fast took 47.40 ms against 221.84 ms for method 0. Compact took 69.44 ms against 718.14 ms for method 4. We also ran 256 images at qualities 80 and 90 with one worker. Compact was 1.29% smaller than method 4 at 80 and 0.18% larger at 90.

#### Decoding identical lossy files

Each row holds the files fixed across all four decoders. Times are seconds, with automatic workers. The output was checked against libwebp after timing.

| Files from | QuickWebP 0.5 | QuickWebP 0.4 | WPD | libwebp |
| --- | ---: | ---: | ---: | ---: |
| QuickWebP 0.5 Fast | 0.874 | 0.949 | 2.896 | 3.234 |
| QuickWebP 0.5 Compact | 0.828 | 0.949 | 2.441 | 3.016 |
| libwebp method 0 | 1.985 | 2.180 | 2.912 | 3.497 |
| libwebp method 4 | 1.640 | 1.831 | 2.464 | 3.247 |

On the 406 images with fewer than 48 macroblocks, 0.5 took about the same time as 0.4 to open libwebp method 0 files. It took an extra 0.34 µs per Fast image, 1.10 µs per Compact image and 1.55 µs per method 4 image. CPU time fell by 16–21% on this group. Averages hide larger differences. On the 90 images with 17–47 macroblocks, elapsed time increased by 9–16% across the four sources.

### Lossless WebP

We used all 2,821 eligible originals. Decoding covers 14,105 WebP files from WLL Fast, libwebp lossless levels 0 and 6, zenwebp and image-webp. All RGBA bytes must match, including RGB under transparent pixels. Both QuickWebP presets must produce identical bytes across worker counts. We sum per-image medians of three timing samples and report the median across three independently shuffled passes. For small inputs, a sample averages up to 12 calls in the paired run and up to 128 calls in the CPU run.

| Operation | 0.5 elapsed s | 0.4 elapsed s | Time change |
| --- | ---: | ---: | ---: |
| Fast encode, auto | 0.475 | 0.563 | -15.6% |
| Fast encode, one worker | 1.512 | 1.510 | +0.2% |
| Compact encode, auto | 1.258 | 1.398 | -10.0% |
| Compact encode, one worker | 4.493 | 4.903 | -8.3% |
| Decode, auto | 11.270 | 11.442 | -1.5% |
| Decode, one worker | 16.579 | 16.785 | -1.2% |

Fast produced 968,140,006 bytes. That was 0.79% smaller than WLL Fast (975,800,696) and 3.03% larger than libwebp level 0 (939,687,554). Compact produced 786,698,310 bytes, 0.06% smaller than libwebp level 6 (787,192,156). These totals describe the full mix. Individual images can get larger or take longer.

The per-source breakdown matters. On this revision, automatic decoding took 2.5% longer for libwebp level 0 files and 1.9% longer for level 6 files than in 0.4.0. With one worker, decoding image-webp files took 6.1% longer. Several large transparent files with more than 64 prefix groups fell back to serial decoding. Compact with one worker also took 35.6% longer on the 13 web screenshots.

#### Lossless controls

The second run interleaved the same QuickWebP binary and inputs with [WLL](https://github.com/NovelAI/wll/tree/62546cf5a09a7da8af0c5e1b62905c63e504851f) and [WPD](https://github.com/halidecx/wpd/tree/32db2ea1759d2ebf05b6c38bc0d99d84b5876c17). We selected these as the strongest external controls from the earlier study. This run records cumulative CPU use alongside elapsed time. WLL Fast uses one worker.

| Operation | Elapsed s | CPU s |
| --- | ---: | ---: |
| QuickWebP Fast, auto | 0.473 | 2.495 |
| QuickWebP Fast, one worker | 1.529 | 1.529 |
| QuickWebP Compact, auto | 1.237 | 6.978 |
| QuickWebP Compact, one worker | 4.468 | 4.467 |
| WLL Fast | 3.828 | 3.828 |
| QuickWebP decode, auto | 11.184 | 25.694 |
| QuickWebP decode, one worker | 16.537 | 16.540 |
| WPD decode, auto | 19.517 | 25.938 |

#### Focused lossless checks after the full run

[The preview packages](https://github.com/Hafaux/quickwebp/tree/04394d21b971543b59d173ac85d6c6df2466dfe3) include subsequent changes to VP8L prefix tables, palette lookup and the Compact color cache. The full results above remain tied to [cac44e4](https://github.com/Hafaux/quickwebp/tree/cac44e46298a5cf0920101405428cb9bc6f5a9f1). We retimed the affected paths on the same machine. The selection includes known slow cases, so the percentages describe these inputs only.

| Operation | 0.4.0 ms | cac44e4 ms | 04394d2 ms | Change since cac44e4 |
| --- | ---: | ---: | ---: | ---: |
| Decode nine large level 6 files, auto | 204.55 | 361.09 | 198.91 | −44.9% |
| Decode 1,735 files up to 4,096 pixels, one worker | 25.18 | 28.19 | 22.98 | −18.5% |
| Compact encode 13 web screenshots, one worker | 166.06 | 224.78 | 180.31 | −19.8% |
| Compact encode two indexed cutouts, one worker | 13.99 | 36.09 | 29.11 | −19.3% |

For each input we warmed up once, shuffled the three builds over five rounds and summed the per-input medians. Small inputs used up to 16 calls per sample. All decoded pixels were checked. Compact output was byte-identical between the two 0.5 builds on all 15 inputs. The screenshots still took 8.6% longer than 0.4.0 and the cutouts took 2.08 times as long. No other full-corpus timing is implied for this build.

### Reproduce the preview

Use the [Apple Silicon prerequisites](../workbench/vp8/README.md#build-the-controls) and a Git checkout containing the `v0.4.0` tag. The script fetches pinned reference sources, builds the controls and a separate 0.4.0 baseline, and creates the input cache. Use an empty results directory with ample free space. The full run can take over an hour.

```sh
export PYTHON="$PWD/.work/venv/bin/python"
./workbench/replay-codec.sh .work/check-05
```

The result includes separate `lossy.html` and `lossless.html` charts, `results.json` and compressed raw timings. To check a saved run using only Python, run `python3 workbench/codec_report.py .work/check-05`. The [workbench guide](../workbench/README.md#where-to-look) explains how to rebuild both charts. This verifies totals, input identities, file sizes, output hashes across runs, and the number of timing rounds.

## Version 0.4.0

[Interactive results](https://github.com/Hafaux/quickwebp/releases/download/v0.4.0/QuickWebP-results.html) · [Measurements and reproduction tools](https://github.com/Hafaux/quickwebp/releases/download/v0.4.0/QuickWebP-benchmarks.zip) · [Portable runner](../workbench/portable_bench/README.md)

### Python wheel

These are in-memory Python API timings on one 12-core Apple M6 with 16 GiB RAM, macOS 27.2.1 and CPython 3.12.16. We installed the **Mac arm64 wheel targeting M1** and used Pillow 13.0.0 with libwebp 1.6.0 and NumPy 2.5.5. The 24 Kodak and five WebP gallery images contain 10,348,677 pixels. All five transparent inputs contain nonzero RGB behind zero alpha.

Each configuration ran in three fresh processes. Each warmed up once and recorded five passes in shuffled order. The tables report median milliseconds for a batch of 29 images, pooled across 15 timed passes. Each worker setting produced identical files for every QuickWebP preset and quality tested. Lossless RGBA and lossy alpha matched the inputs byte for byte. QuickWebP and Pillow agreed on decoded pixels.

Elapsed time includes each library's Python overhead and in-memory conversions. Pillow builds an image and writes a WebP to a memory stream. QuickWebP accepts the packed input directly and copies its compressed result to Python bytes. QuickWebP used automatic workers unless indicated. Pillow chose its own scheduling. These comparisons describe two end-to-end APIs. See [the native study](presets.md) for a separate, earlier comparison with the C library.

#### Lossless encoding

| Python call | Elapsed ms | CPU ms | Peak MiB | Total bytes |
| --- | ---: | ---: | ---: | ---: |
| QuickWebP Fast | 8.55 | 28.19 | 82.3 | 13,078,480 |
| QuickWebP Compact | 20.28 | 84.36 | 87.6 | 11,641,832 |
| Pillow method 0 | 543.50 | 543.30 | 96.6 | 12,854,420 |
| Pillow method 4 | 3,477.34 | 3,474.79 | 171.0 | 11,751,062 |

Fast used 1.7% more bytes than Pillow method 0. Compact used 0.9% fewer bytes than Pillow method 4. With one worker, QuickWebP took 15.98 ms in Fast and 57.30 ms in Compact.

#### Lossy encoding at quality 75

| Python call | Elapsed ms | CPU ms | Peak MiB | Total bytes | PSNR dB | SSIM |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| QuickWebP Lossy | 14.63 | 61.88 | 84.2 | 1,543,842 | 35.29 | 0.95453 |
| QuickWebP Lossy-compact | 15.96 | 93.76 | 83.7 | 1,297,658 | 35.24 | 0.95461 |
| Pillow method 0 | 149.69 | 148.19 | 100.4 | 1,618,894 | 35.29 | 0.95453 |
| Pillow method 4 | 494.75 | 492.26 | 109.4 | 1,309,520 | 35.17 | 0.95624 |

Lossy-compact produced slightly smaller files than Pillow method 4 at 75, with higher PSNR and lower SSIM. At 50 and 90 its files were 1.5% and 0.13% larger, respectively. The [quality scorer](../workbench/portable_bench/metrics.py) composites over black and calculates aggregate RGB PSNR and pixel-weighted 8×8 luma SSIM. These metrics measure different aspects of error. The same quality number does not guarantee equivalent visual quality.

#### Decoding the same files

| Source of the 29 files | QuickWebP decode ms | QuickWebP into buffer ms | Pillow decode ms |
| --- | ---: | ---: | ---: |
| Pillow lossless method 4 | 46.63 | 45.14 | 113.04 |
| Pillow lossy method 4, quality 75 | 29.70 | 28.55 | 63.08 |
| QuickWebP Fast | 13.77 | 13.63 | 124.43 |
| QuickWebP Lossy, quality 75 | 13.25 | 12.75 | 64.25 |

Stream layout matters. Files with several coefficient partitions give the decoder more parallel work. The single-caller QuickWebP decode of its own lossy files had a 53.28 ms p95, including two slow passes in the third process. All samples are included. With only 15 passes per configuration the tail is noisy.

#### Multiple callers

Every batch has 29 jobs shared between calling threads. Each thread owns a reusable context. These times are for decoding QuickWebP Lossy files at quality 75.

| Callers | Automatic ms | One worker per caller ms | Pillow ms |
| ---: | ---: | ---: | ---: |
| 1 | 12.43 | 44.01 | 63.78 |
| 2 | 7.91 | 24.34 | 34.09 |
| 4 | 8.46 | 13.50 | 18.99 |
| 8 | 8.96 | 9.31 | 12.88 |

On this host two callers minimized batch latency for this operation. With eight callers the one-worker setting spent 62.43 ms of CPU time and automatic scheduling spent 72.12 ms. CPU time sums across all threads. Peak memory is the median of three process high-water marks and includes the interpreter, inputs, runtime and work buffers.

### C defaults

The C API study uses the **M6-specific binaries** from 0.3.0 and 0.4.0. The separate development set contains 64 images. Its RGBA digests match the 0.3.0 development measurements. The [client](../workbench/c_defaults.c) times encoding plus output release, rotates call order, checks each warmup round trip and reports the median of five pass totals. Each release ran in a separate process.

| Setting | 0.3.0 ms | 0.4.0 ms | 0.3.0 bytes | 0.4.0 bytes |
| --- | ---: | ---: | ---: | ---: |
| Single call, default | 1,082.51 | 12.90 | 19,660,640 | 21,608,082 |
| Reused encoder, default | 1,081.74 | 12.86 | 19,660,640 | 21,608,082 |
| Fast, one worker | 25.64 | 25.86 | 21,608,082 | 21,608,082 |
| Fast, automatic | 15.09 | 13.97 | 21,608,082 | 21,608,082 |
| Compact, automatic | 33.45 | 32.63 | 19,116,544 | 19,116,544 |

The large change in default latency comes from switching high-effort, serial encoding to Fast with automatic workers. The new defaults produced **9.9% more bytes** here. At fixed settings the differences were much smaller, with a slight slowdown for single-worker Fast. Compact with automatic workers produced the smallest total in this comparison. See [migrating C applications](codec.md#upgrading-c-applications).

To repeat, use [the development corpus](../workbench/corpus.py) after running `./workbench/build.sh`, `./workbench/prepare-misc.sh` and `python3 workbench/corpus.py`. Use the 0.3.0 and 0.4.0 Mac M6 archives in separate directories. Preserve the invisible `.cache` in the old archive.

```sh
python3 workbench/c_defaults.py old/QuickWebP/.cache/tuned.dylib \
  new/QuickWebP-Mac-M6/lib/libquickwebp.dylib -o c-defaults.json
```

The [benchmark archive](https://github.com/Hafaux/quickwebp/releases/download/v0.4.0/QuickWebP-benchmarks.zip) includes the four compressed records. From its extracted root, run `python3 workbench/release_report.py records regenerated` to validate totals and regenerate the HTML offline.

## Earlier VP8 measurements

[Lossy WebP results for v0.3.0](presets.md) compare both presets with the previous release and Google’s encoder. They include CPU time, elapsed time, file sizes, color quality and decoding speed by input type.

[Lossy WebP results for v0.2.0](lossy.md) cover saving and opening ordinary VP8 images, exact transparency, file sizes and where another decoder wins. The [lossy workbench](../workbench/vp8/README.md) contains the reproduction commands.

## Lossless and sprite measurements from v0.1.0

These are in-memory measurements on one 12-core Apple M6 with 16 GB of RAM. They describe this machine, the listed implementations and the tested workloads. Windows builds were checked for correctness under Wine with CPU emulation. No Windows speed result is available.

[Download the raw measurements and measured sources](https://github.com/Hafaux/quickwebp/releases/download/v0.1.0/QuickWebP-benchmarks.zip) · [Codec results](https://github.com/Hafaux/quickwebp/releases/download/v0.1.0/QuickWebP-results.html) · [Sprite explorer](https://github.com/Hafaux/quickwebp/releases/download/v0.1.0/QuickSprites-demo.html)

### Lossless WebP

The [QOI benchmark collection](https://qoiformat.org/benchmark/) supplied 2,821 eligible originals. Encoding used each original once per pass. Decoding used five external encodings of each original, for 14,105 jobs. The table shows the sum of per-image median times for a typical pass. The comparison column uses the fastest tested external implementation across the workload.

| Native operation | QuickWebP | Fastest external | Speed ratio | Individual wins |
| --- | ---: | ---: | ---: | ---: |
| Fast encode | 0.637 s | WLL Fast, 3.926 s | 6.16× | 2,821 / 2,821 |
| Compact encode | 1.491 s | WLL Fast, 3.926 s | 2.63× | 2,470 / 2,821 |
| Decode | 11.734 s | WPD auto, 19.839 s | 1.69× | 11,952 / 14,105 |

Fast reproduced WLL Fast byte for byte. Compact used 791,990,524 bytes across the set, compared with 975,800,696 bytes for Fast and 787,192,156 bytes for libwebp level 6. Compact was 0.61% larger than level 6 in aggregate. It produced a larger file than Fast on 21 images.

QuickWebP used automatic scheduling. WLL Fast runs serially. With a one-worker cap, QuickWebP Fast took 1.567 seconds on the same images. Total CPU time and wall time answer different questions. The archive includes single-worker timings and separate CPU measurements.

### Sprite sheets

The full operation loads individual WebPs, chooses positions, rotates frames, extends edges and exports a new lossless WebP plus a JSON map. The tests use variable-size synthetic sprites and verify the decoded pixels and the map. All times are milliseconds per sheet. Lower is faster.

| Frames | Rotated | QuickSprites, new layout | QuickSprites, saved layout | QuickWebP + vImage, saved layout | WPD + vImage + image-webp, saved layout |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 1,024 | 486 | 0.672 | 0.542 | 0.551 | 1.725 |
| 256 | 121 | 0.756 | 0.716 | 0.738 | 3.083 |
| 16 | 6 | 0.719 | 0.798 | 0.690 | 2.221 |

The other pipelines reuse the chosen positions and finished JSON for free. The fastest fully independent pipeline used WPD, vImage and image-webp. Sharing QuickWebP with vImage closes much of the gap. That combination beat the full layout calculation at every size and also beat the saved QuickSprites layout on the largest sprites. See the [sprite test protocol](../sprites/README.md#reproduce-the-checks-and-timings) for the controls and individual operations.

## Verify the records

The [measurement archive](https://github.com/Hafaux/quickwebp/releases/download/v0.1.0/QuickWebP-benchmarks.zip) contains the original source layout, benchmark samples and SHA-256 manifest. The [build record](../evidence/freeze.json) names the files as they appear in that archive. The repository groups the comparison code under `workbench` and fixes the Mac library install name. The M6 release has the same machine instructions in the `__text` sections of the codec, compositor and Python helper as the measured build.

To recalculate the summaries, extract the archive and run these commands inside its `QuickWebP` directory using Python 3.12. This needs no image downloads or native build.

```sh
shasum -a 256 -c SHA256SUMS.txt
python3 workbench/analyze.py --dest records/main
python3 workbench/reserved.py --dest records/main
python3 workbench/analyze_sprites.py records/sprites --out records/sprites/summary.json
python3 workbench/zero/report.py --dest records/zero
```

## Reproduce the checks

Run these commands from the root of the checkout on Apple Silicon.

The comparison build uses Python 3.12 with Pillow, CMake, Ninja, Rust, Git and the command-line tools for fetching and checking pinned archives. Run in a checkout with room for several gigabytes of data. Generated files go in `.cache`, `.work`, `.holdout` and `workbench/challengers/target`. The benchmark adapters and third-party comparison libraries stay separate from the QuickWebP runtime.

```sh
python3.12 -m venv .work/venv
export PYTHON="$PWD/.work/venv/bin/python"
"$PYTHON" -m pip install Pillow==13.0.0
./workbench/build.sh
./workbench/run.sh
./workbench/holdout.sh
```

- [run.sh](../workbench/run.sh) runs correctness checks, sanitizer builds, native and Python measurements on the 64 development images, resource tests, concurrent callers and experiments with specific optimizations disabled.
- [holdout.sh](../workbench/holdout.sh) prepares the pinned [QOI benchmark archive](https://qoiformat.org/benchmark/) and runs the larger comparison. The first run downloads and prepares the external reference files. Subsequent runs reuse them.
- [workbench/transform_cases.py](../workbench/transform_cases.py) writes valid lossless WebPs without using the encoder. It covers all 65 orders of distinct transforms, all 14 predictors and the four palette packing widths. A scalar model supplies the expected pixels. [workbench/path_coverage.py](../workbench/path_coverage.py) measures which native source lines the tests reach.
- [workbench/portable.sh](../workbench/portable.sh) is an optional CPU portability check using [SIMDe](https://github.com/simd-everywhere/simde/tree/v0.8.4). It compiles an Intel Mac library and test executable, then exercises the portable implementation on the host. The builds still use macOS scheduling APIs. They give no Windows performance measurement.

Results default to `.work/replay`. Set `QUICKWEBP_RESULTS` to a new directory when changing builds. The timing runner records source and library hashes, validates them before resuming, and keeps completed results after interruption.

## Measurement method

The development images comprise the [Google WebP galleries](https://developers.google.com/speed/webp/gallery1), [Kodak](https://r0k.us/graphics/kodak/) and [scikit-image 0.25.2](https://github.com/scikit-image/scikit-image/tree/v0.25.2/skimage/data). The larger test uses 2,821 distinct eligible originals. After freezing the first build, a fixed shuffled prefix of 256 images was set aside for diagnosis. [The split record](../evidence/diagnostic-split.json) identifies that prefix. The remaining 2,565 images are scored separately. All encodings of an original stay in the same partition.

Each of three passes shuffles the images, verifies every codec, then collects three interleaved timing samples per image. The report sums the per-image medians in each pass and takes the median of those three sums. Small images are repeated within a sample. The overall speed ratio compares against the fastest eligible external implementation across the workload. Per-file wins compare with the fastest eligible external choice for each input. A median individual speedup gives each image the same weight. Timings can vary with CPU load, image size, content and available workers.

Native measurements include output allocation and release when encoding. The decoder writes to a caller-provided buffer. Input file reads, PNG conversion, verification and the Python runtime are outside the native timer. Separate API measurements include the Python call, copying encoded bytes and allocating fresh decoded output. Competitors receive known dimensions when decoding via Python. QuickWebP reads them from the file. Neither measurement times writing a file to disk.

The five external streams come from WLL Fast, libwebp 1.6.0 with exact pixels at levels 0 and 6, zenwebp 0.5.2, and image-webp 0.2.5. Decoding also includes [WPD](https://github.com/halidecx/wpd/tree/32db2ea1759d2ebf05b6c38bc0d99d84b5876c17) with one worker, two workers and automatic scheduling. The Mac comparison includes the ImageIO decoder through [an adapter](../workbench/imageio.c) that requests the full pixel buffer. Each decoder receives identical compressed input. The main external decode comparison excludes files produced by Compact. The optional zenwebp comparison uses the AGPL-licensed crate only in the separate benchmark adapter.

[workbench/analyze.py](../workbench/analyze.py) and [workbench/reserved.py](../workbench/reserved.py) recompute the comparisons from the recorded passes using only Python's standard library. The latter also reports sensitivity to removing the largest contributors and each image collection.

[workbench/stability.py](../workbench/stability.py) resamples whole originals within each image collection. This checks how much the mix of images affects the result. It also compares the lowest and highest recorded system load for each original, keeping the measurements of all codecs together. The one-minute load average includes the benchmark itself. A separate [CPU test](../workbench/cpu.py) measures both elapsed time and total process CPU time across threads on the 96-image sample. Those measurements cannot establish energy consumption.


## Supplementary checks

The comparison with [a pinned libwebp development snapshot](https://github.com/webmproject/libwebp/tree/b1609178add37f26742464283179a69cd836620d) and [Wuffs](https://github.com/google/wuffs/tree/38daabfd0423f56e4d9f691039760de68c1446a8) uses the 64 development images and the fixed 96-image API sample. The same controls are available on two extra collections.

- The first collection includes eligible still PNGs from [Twemoji 14.0.2](https://github.com/twitter/twemoji/tree/v14.0.2) and [libjxl testdata](https://github.com/libjxl/testdata/tree/73695d303670c90e4d506ea89d9901b081385089). Twemoji artwork is by Twitter and other contributors under [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/).
- [The second collection](../workbench/scenes.py) samples 64 PNGs each from the [OpenTTD community manuals](https://github.com/OpenTTD/wiki-data/tree/761c212696b77f890f7120596a39d4da5a466d15) and [Godot documentation](https://github.com/godotengine/godot-docs/tree/a272665d44635ec24da0d73835198b3273c58053). It takes the first 64 paths by SHA-256 of the UTF-8 path among PNGs between 100,000 and 2,000,000 bytes inclusive. OpenTTD paths must include `/Manual/`. Godot documentation is by Juan Linietsky, Ariel Manzur and the Godot community under [CC BY 3.0](https://creativecommons.org/licenses/by/3.0/).

Original images remain in the local benchmark cache. Animated and higher-bit-depth images are excluded, as are duplicate RGBA images and overlaps with earlier sets. All five external WebPs for each test image are decoded and verified with libwebp before use.

Run these after the main comparisons. The optional [Go comparison](../workbench/compare_go.py) uses pinned releases of [gen2brain/vpx](https://github.com/gen2brain/vpx/tree/294fe4b1cc91d425b1258eac13f2de5e12478e34) and [eringen/gowebper](https://github.com/eringen/gowebper/tree/7c2a27513cbed762a3c5ac41d5262de31c677fa5). Input transfer between processes is outside the timers.

```sh
"$PYTHON" workbench/stability.py --dest "${QUICKWEBP_RESULTS:-.work/replay}"
./workbench/build-head.sh
"$PYTHON" workbench/supplement.py --dest .work/supplement
"$PYTHON" workbench/additional.py
"$PYTHON" workbench/supplement.py --dest .work/supplement --additional
"$PYTHON" workbench/scenes.py
"$PYTHON" workbench/supplement.py --dest .work/supplement --scenes
QUICKWEBP_RESULTS=.work/supplement "$PYTHON" workbench/compare_go.py --dataset dev
QUICKWEBP_RESULTS=.work/supplement "$PYTHON" workbench/compare_go.py --dataset qoi
```
