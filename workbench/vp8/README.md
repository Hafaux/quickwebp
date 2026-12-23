# Reproduce the lossy WebP comparisons

Run from the root of the repository on Apple Silicon. The runtime and [local tests](../../tests/README.md) build offline. The comparisons below download external libraries and images. Use a fresh checkout for a new build, and reserve space for the source archives and about 5 GB of decoded images if you run the full collection.

## Build the controls

Use Apple command line tools, CMake, Ninja, Make, Rust with Cargo, Go, Git and Python 3.12. The scripts use curl, tar, patch, shasum and the usual macOS shell utilities. Set `WORKBENCH_JOBS` to set the concurrency of the extra C builds.

```sh
python3.12 -m venv .work/venv
export PYTHON="$PWD/.work/venv/bin/python"
export PYTHONPATH="workbench:."
"$PYTHON" -m pip install Pillow==13.0.0
./workbench/build.sh
./workbench/prepare-misc.sh
./workbench/vp8/controls.sh
"$PYTHON" workbench/vp8/check.py
```

[The control build](controls.sh) verifies [the pinned archives](../pins/vp8.txt) and puts its additional libraries under `.work/vp8/build`. The base build uses [these checksums](../pins/) and the Rust comparison crates have a Cargo lockfile. The reference codecs are separate from the product. [spec.py](spec.py) regenerates the [VP8 numerical tables](../../vp8/tables.h) from the plain-text RFC. [check.py](check.py) compares independent implementations of the quality metrics and decodes 11 externally produced WebP images with multiple worker counts.

## Run comparisons

The first command measures the 64 development images and writes a new compressed JSON Lines file. Reusing an existing output filename is an error. The second command reads a complete run using only the Python standard library.

```sh
"$PYTHON" workbench/vp8/race.py field .work/vp8/example.jsonl.gz
"$PYTHON" workbench/vp8/summarize.py .work/vp8/example.jsonl.gz
```

| Suite | Coverage |
| --- | --- |
| `core` | QuickWebP auto and single worker, libwebp 1.6.0 and a pinned newer revision, two additional method 0 configurations, WPD at 1, 2, 3, 4, 6, 8 and automatic threads |
| `field` | Also tests single-segment and method 4 libwebp, ZenWebP, Go, image-webp, rusty-webp and Apple ImageIO where applicable |
| `video` | Opaque images only. Tests libvpx VP8 keyframes at quantizer 20, real-time deadline, speed settings −16 and 16, one and eight partitions, and 1, 2, 4 and 8 threads. Includes libvpx, FFmpeg and Go decoders |
| `curve` | Opaque images only. Compares size, PSNR, SSIM and encode time for 17 libvpx quantizers plus the libwebp methods |
| `wpd` | Decodes the original 11 pinned lossy WebP files with multiple worker counts. Use `--subset official` when summarizing the three files timed by [WPD's benchmark script](https://github.com/halidecx/wpd/blob/32db2ea1759d2ebf05b6c38bc0d99d84b5876c17/scripts/bench.sh) |
| `decode` | Compares worker counts on a chosen set of encodings, without timing the encoders |

The base comparisons open files made by libwebp method 0, libwebp method 4 and QuickWebP separately. Use `--sources google0 google4 google6 quick zen` to choose other input streams, or `vpx` with the video suite. The default quality is 75. A libvpx quantizer and a WebP quality setting have different scales. The video adapters in [other.c](other.c) reuse codec contexts, run a forced keyframe per image and include conversion to or from RGBA. The libvpx encoder uses the same fast color import as QuickWebP. The video decoders use the same fancy upsampling and color conversion.

## Larger collections

[inputs.py](inputs.py) verifies the public [QOI benchmark archive](https://qoiformat.org/benchmark/) and prepares straight RGBA from the original PNGs. It checks dimensions, excludes duplicates and overlaps with the development images, and verifies the [fixed split](../../evidence/diagnostic-split.json) before writing an index. Raw RGBA hashes are checked again on every pass. The `diagnostic` group has 256 images, `reserved` has 2,565, `photos` selects the reserved photo collections, and `all` has 2,821. This split was already used for the lossless study. The lossy development work uses the development and diagnostic groups.

To repeat the [v0.2.0 comparison](../../docs/lossy.md), run these commands after building the controls. Preparing the image collection is only necessary for the reserved run.

```sh
"$PYTHON" workbench/vp8/inputs.py
out=.work/vp8/evidence
mkdir -p "$out"
"$PYTHON" workbench/vp8/race.py core "$out/core-132491.jsonl.gz" \
  --group reserved --rounds 3 --ms 0 --quality 75 --seed 132491
"$PYTHON" workbench/vp8/summarize.py "$out"/core-*.jsonl.gz
"$PYTHON" workbench/vp8/summarize.py "$out"/core-*.jsonl.gz --subset alpha --json
```

The other three suites extend the comparison to additional implementations and externally produced files. Run them with the same build.

```sh
for seed in 132491 315067 677560; do
  "$PYTHON" workbench/vp8/race.py wpd "$out/wpd-$seed.jsonl.gz" \
    --rounds 9 --ms 1 --seed "$seed"
done
for suite in field video; do
  "$PYTHON" workbench/vp8/race.py "$suite" "$out/$suite.jsonl.gz" \
    --rounds 3 --ms .2 --quality 75 --seed 132491
done
"$PYTHON" workbench/vp8/report.py "$out" .work/release/QuickWebP-results.html \
  --summary "$out/summary.json"
```

[report.py](report.py) reads all six compressed records with the Python standard library. The offline chart covers the reserved group. The JSON file also includes the other suites. To rebuild both from the downloaded [benchmark archive](https://github.com/Hafaux/quickwebp/releases/download/v0.2.0/QuickWebP-benchmarks.zip), run the last command inside the extracted QuickWebP folder with `out=records/vp8` and `PYTHON=python3`.

Optional supplementary collections cover small transparent icons, image codec test files and game and editor screenshots. After preparing the main collection, run `"$PYTHON" workbench/vp8/inputs.py --extras`. This checks the archives or Git object IDs from [additional.py](../additional.py) and [scenes.py](../scenes.py). The runner then accepts `--group twemoji`, `--group testdata` and `--group scenes`. These are separate workloads. Some icons were used to evaluate changes to small-image decoding.

## What the timer includes

- Each pass independently shuffles inputs and interleaves the codecs on each input. Each codec processes the input for validation before timing. A warm call sets a repetition count to approach the `--ms` target. With `--ms 0` the runner skips the separate calibration and measures one call per round. The reserved run uses one shuffled pass with three rounds per image. Each round reshuffles the implementations. Small per-image differences are sensitive to noise. Each sample reports time per image. The runner records the samples, calibration times when applicable, build hashes, input hashes, pixel hashes and tool versions.
- Encoding starts with an RGBA buffer. It includes import, encoding, transparency, the complete WebP container and output release. Decoding starts with an in-memory WebP and ends with straight RGBA pixels in a caller-provided buffer. Each codec can reuse its own context. The Go helper times its calls inside its own process. Disk access, interprocess transport, Python, validation and quality metrics stay outside the measured interval.
- The runner checks that each file contains a single VP8 image, preserves alpha exactly and can be decoded independently. QuickWebP must match libwebp 1.6.0 method 0 in all four decoded channels and produce identical bytes with one and automatic workers. The decoder must match libwebp on every byte, including colors behind transparency. Other implementations with different pixels are listed separately in the results.
- The supplemental metrics in [quality.c](quality.c) measure visible RGB composited onto black. PSNR pools squared error over all channels and pixels. SSIM uses full-range BT.601 luma, non-overlapping 8×8 windows, population moments and pixel weighting. Partial edge windows are included. These metrics help compare different reconstructions. The exact RGBA checks also cover hidden colors.
- [summarize.py](summarize.py) checks matching runs and takes the median within each image and pass, then the median across passes for that image. Total time is the sum of those per-image values. Speed ratios divide each control's time by QuickWebP auto time. The fastest fixed control must match every image in the selected subset. The per-image comparison gives competitors free selection of the fastest implementation and worker count for each input. A competitor that missed on other images is eligible on every image where its pixels matched in all passes. The JSON summary also compares QuickWebP with one worker against the fastest matching one-worker libwebp or WPD configuration and reports the median and 95th percentile of per-image times. Percentiles describe the image mix, so two images of different sizes have equal weight. `--subset` can select opaque images, alpha, photos, images up to 65,536 pixels or images above 1,048,576 pixels.

A result applies to the measured machine, compiler, inputs, build options and implementations. Automatic worker limits can use more CPU than one worker. Smaller image latency, throughput on a busy machine, file size and reconstruction quality can rank the encoders differently.

## Sequences and concurrent callers

The [sequence runner](sequence.py) uses a [native loop](sequence.c) to submit each in-memory image once per pass in a shuffled order. It defaults to the development collection, where all 64 inputs fit in one batch. Other collections use batches of up to 24 million pixels, with any larger input in its own batch.

```sh
"$PYTHON" workbench/vp8/sequence.py .work/vp8/sequence.json.gz --callers 1 2 4 8
```

Each caller has its own codec context and takes the next available image. Each decoded result has a separate, pre-touched output buffer. The timer includes job scheduling and output release on encode. Before timing, the runner decodes each encoder's output independently and checks RGBA. During timing it checks each encode length and success status. After timing it compares each decoded image with its reference. The runner records both elapsed time and total process CPU time.

The first pass through a batch warms the contexts. Five more passes interleave the implementations, reshuffling their order between passes. The runner takes the median for each batch, sums those times for a complete pass over the collection and then takes the median over the three seeds. In the JSON file `summary` groups results by operation, caller count and implementation. A label ending in `1` uses one internal worker **per caller**. Increasing the caller count and increasing the worker count can both make a busy application slower.

## Compare the lossy presets

For the full 0.5 study, run [replay-codec.sh](../replay-codec.sh) from the
repository root. It builds version 0.4.0 separately, records these presets
and also measures lossless encoding and decoding. Use the commands below
to run just the lossy comparison. The libwebp control is built in a separate
directory for each pinned revision.

[presets.py](presets.py) compares both QuickWebP modes with methods 0, 2 and 4 of the pinned libwebp revision, including a raw-alpha method 0 control. It measures full native saves from RGBA, then opens each kind of QuickWebP file with QuickWebP, WPD and libwebp. The optional baseline is a previous QuickWebP build made with `./build-native.sh`. With it the runner also times that version and requires the new fast preset to match its decoded RGBA. The `--baseline-compact` flag includes a second baseline if that version provides compact encoding. Pass `--external-decode` to also open the files generated by libwebp methods 0 and 4 in every reader.

For the 0.5 implementation compare against a checkout with the v0.4.0 tag. The reserved run requires the collection prepared by `inputs.py` above. Use an empty results directory.

```sh
out=.work/vp8/v05
mkdir -p "$out/v040"
git archive v0.4.0 | tar -x -C "$out/v040"
"$out/v040/build-native.sh"
base="$out/v040/.cache/tuned.dylib"
"$PYTHON" workbench/vp8/presets.py "$out/dev.json.gz" --baseline "$base" --baseline-compact --external-decode --rounds 5
"$PYTHON" workbench/vp8/presets.py "$out/dev_single.json.gz" --baseline "$base" --baseline-compact --external-decode --rounds 5 --threads 1
"$PYTHON" workbench/vp8/presets.py "$out/reserved.json.gz" --baseline "$base" --baseline-compact --external-decode --group reserved --rounds 3
"$PYTHON" workbench/vp8/preset_report.py "$out" "$out/results.html"
```

[The offline report](preset_report.py) checks that the runs used one build, recomputes the totals and displays separate charts for elapsed time, CPU time, file size and decoding. The rows marked “Previous” use the library supplied with `--baseline`. The [0.3.0 benchmark archive](https://github.com/Hafaux/quickwebp/releases/tag/v0.3.0) contains the original template and measurements for that release.

The [full comparison](../replay-codec.sh) also writes `diag80.json.gz` and `diag90.json.gz`. When present, these add two one-worker selections on the same 256 images. Each selection shows its own quality setting. The report checks that repeated measurements of a collection used the same source names, pixels and dimensions.

The defaults are quality 75 and automatic worker selection. Each round measures one call per implementation in shuffled order. The summary adds per-image median elapsed and process CPU times. The independent stock decoder checks transparency, verifies the fast preset against libwebp method 0 and supplies the reference pixels for every timed decode. Both QuickWebP encoders must produce identical files in serial and automatic operation. The [quality metrics](quality.c) use RGB composited onto black. The JSON includes every input hash, encoded and decoded hashes, sizes, quality measurements, individual times and aggregate results.

## CPU time and memory

The [resource runner](resources.py) measures these separately from the latency runs. Both commands default to the same three seeds at quality 75. Each writes a new gzip file with the raw observations, build hashes, image hashes and summary.

```sh
"$PYTHON" workbench/vp8/resources.py cpu .work/vp8/cpu.json.gz
"$PYTHON" workbench/vp8/resources.py memory .work/vp8/memory.json.gz
```

The CPU test defaults to the development collection. Use `--group diagnostic` for the 256-image subset. [The timer](../cpu.c) reads the process CPU clock around the native loop to include work on every thread. For each image the runner takes the median of five interleaved samples and then the median of the three passes. It sums those values across images. A CPU-to-wall ratio of 2 means the process used two cores on average. A worker spinning while it waits contributes to this number.

The memory test tiles the first Kodak photo to 3840 × 2160. It also tests the same pixels with transparency tiled from Google's second alpha sample. [Each worker](footprint.c) runs a single configuration in a fresh native process. The baseline includes the input file or RGBA pixels and, for decode, a touched output buffer. Peak resident memory is sampled after constructing the codec, after its first call and after five more calls. The increase includes loading the dynamic library. The runner validates the complete output against a separately prepared reference after the last sample. Values are bytes on macOS. The summary uses a median across three processes for each configuration.
