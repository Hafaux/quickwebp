# Portable Python benchmark

Run the public `quickwebp.Codec` API on the machine and images you care about. Python 3.10+ and an installed or extracted QuickWebP package are sufficient for the synthetic smoke run. The runner works offline. Optional Pillow with WebP support loads PNGs and other local formats and adds a libwebp comparison. Optional NumPy speeds up quality scoring.

## Try it

Run from the QuickWebP repository root or the extracted benchmark archive. Use the same Python environment that contains your wheel. You can point `--quickwebp-dir` at a directory containing `quickwebp.py` and its matching libraries to select an extracted download or a different build.

```sh
python3 workbench/portable_bench/runner.py -o smoke.json
python3 workbench/portable_bench/runner.py --profile standard --corpus images/ -o local.json.gz
python3 workbench/portable_bench/report.py local.json.gz
python3 workbench/portable_bench/report.py run-a.json run-b.json
```

On Windows use `python` or `py -3` in place of `python3`. Output ending in `.gz` is compressed JSON. The CLI returns a nonzero exit code if validation fails. Reports include names relative to the input directory, hashes, host and software metadata and reasons for skipped inputs. Review these fields before sharing a report.

Without `--corpus`, the runner creates synthetic images covering gradients, hard edges, sparse transparency with hidden RGB and odd dimensions. These help check an installation. Use a representative real corpus for deployment decisions. `--corpus` accepts multiple files and directories. Use trusted still images. WebP inputs are decoded to RGBA first, so the decode suite measures the newly generated streams.

## Match the 0.4.0 wheel study

The optional [photo helper](photos.py) downloads the original 24 [Kodak](https://r0k.us/graphics/kodak/) and five [WebP gallery](https://developers.google.com/speed/webp/gallery2) PNGs and checks them against [pinned checksums](../pins/inputs.sha256). Add `--verify-only` for an existing cache. The normal runner never downloads data.

```sh
python3 workbench/portable_bench/photos.py images
python3 workbench/portable_bench/runner.py --profile standard \
  --corpus images/kodak images/alpha1.png images/alpha2.png images/alpha3.png images/alpha4.png images/alpha5.png \
  --rounds 5 --fixed-jobs 29 --callers 1,2,4,8 --quality-metrics full -o wheel-1.json.gz
```

The study used the Mac arm64 wheel on one Apple M6, Pillow 13.0.0 with libwebp 1.6.0 and NumPy 2.5.5. It repeated this command three times with different output names. Run from outside a checkout, or pass `--quickwebp-dir` to explicitly select the installed module. Avoid other heavy workloads during the run.

## Interpreting the report

- **Elapsed time** measures a complete batch, in milliseconds. One warmup pass precedes the timed passes. The report includes raw wall and CPU round samples, p50, p95 and per-call distributions. Estimates of the tail from a handful of passes can be noisy.
- **Scope** includes Python wrapper overhead, in-memory input conversion and handling the returned bytes or bytearray. Pillow uses `Image.frombytes`, `BytesIO`, `save` and `Image.open(...).convert("RGBA").tobytes()`. QuickWebP uses packed bytes, reuses one codec per calling thread and also offers `decode_into` with preallocated output. Disk reads, validation and quality scoring happen outside the timer.
- **Workers** compare `threads=1` with `threads=0` (automatic). Pillow chooses its own worker settings. CPU time sums across all process threads. CPU divided by elapsed time estimates average concurrent CPU use. This does not measure power or energy.
- **Memory** is the process high-water mark from `ru_maxrss` or `PeakWorkingSetSize`, sampled in a fresh subprocess for each configuration. It includes the interpreter, native libraries and input corpus. The delta is the increase between two high-water marks. It cannot isolate an allocator's live bytes.
- **Concurrency** shares one fixed job list among a variable number of calling threads. Each thread owns a reusable context. Batch timing includes scheduling. Each warmup job is checked against the corresponding single-caller result.
- **Validation** checks container sizes, lossless RGBA including hidden colors, exact alpha, identical streams between one and automatic workers and decoded RGBA against Pillow when available. Timed encodes also check the output length. Full pixel checks run outside measured loops.
- **Quality** reports aggregate RGB PSNR and pixel-weighted 8×8 luma SSIM after compositing over black. These summarize error on a particular background. Compare bytes, time and both scores at each setting. The same quality number can produce different pictures.
- **Comparisons** omit speed ratios when corpus hashes, compressed decode inputs or multi-caller job orders differ. Check the version and binary hashes, exact settings, thread counts and the `skipped` list before interpreting a change.

## Options

| Flag | Purpose |
| --- | --- |
| `--profile smoke`, `standard` or `full` | Select default rounds, caller counts, decode sources and synthetic image sizes |
| `--max-images N` | Limit local input count |
| `--qualities 50,75,90` | Choose lossy settings, each between 0 and 100 |
| `--callers 1,2,4,8` and `--fixed-jobs N` | Choose concurrency and total jobs per batch |
| `--rounds N` and `--seed N` | Set timed passes and the shuffle seed |
| `--quality-metrics auto`, `full` or `off` | With no NumPy, auto skips quality scoring above 1.5 million pixels. Full allows the slower Python implementation |
| `--no-pillow` | Omit Pillow comparisons |
| `--lossless-only` or `--lossy-only` | Limit presets |
| `--skip-decode` or `--skip-concurrency` | Omit a suite |
| `--scratch-dir PATH` | Use a particular volume for temporary RGBA and WebP files |
| `--quiet` | Suppress progress messages |

Use `python3 -m unittest workbench/portable_bench/test_portable_bench.py` for the runner's focused tests.
