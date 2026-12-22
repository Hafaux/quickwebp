# Performance and correctness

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
