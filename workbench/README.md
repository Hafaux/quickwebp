# Benchmark and release tools

Run commands from the repository root. Start with [the local tests](../tests/README.md) to check a normal build. The tools below are optional and have their own dependencies. The release libraries can be used without installing any benchmark controls.

| Task | Entry point |
| --- | --- |
| Measure public Python calls, memory, CPU time, quality and concurrency | [Portable runner](portable_bench/README.md) |
| Compare both codecs with version 0.4.0 and external controls on Apple Silicon | [Replay](replay-codec.sh) and [verify saved records](codec_report.py) |
| Compare C defaults and explicit presets across releases | [C defaults](c_defaults.py) and [method](../docs/benchmarks.md#c-defaults) |
| Build external codecs, a previous QuickWebP baseline and the current codec | [build.sh](build.sh) |
| Verify VP8, compare lossy encoders and decoders, and reproduce the quality checks | [Lossy WebP guide](vp8/README.md) |
| Check development inputs and time the native and Python APIs | [run.sh](run.sh) |
| Prepare and measure the full image collection | [holdout.sh](holdout.sh) |
| Inspect the method, expected results and dependencies | [Benchmark guide](../docs/benchmarks.md) |
| Measure packing, transforms and complete sprite sheets | [Sprite guide](../sprites/README.md#reproduce-the-checks-and-timings) and [measure-sprites.sh](measure-sprites.sh) |
| Reproduce the v0.4.0 verified ARM kernel experiment | [Zerolang experiments](zero/README.md) |
| Build and test Windows DLLs | [Windows x64 guide](windows/README.md) |
| Prepare local downloads | [Release guide](../docs/releases.md) |

## Where to look

The [codec comparison](replay-codec.sh) writes two offline charts, `lossy.html` and `lossless.html`. The lossless chart separates the paired 0.4.0 measurements from the run against WLL and WPD. Select an individual input encoder to see where decode time changed. To regenerate both charts from saved records, set `out` to the measurements directory and run

```sh
python3 workbench/codec_report.py "$out" --out "$out/results.json" --html "$out/lossless.html"
python3 workbench/vp8/preset_report.py "$out/vp8" "$out/lossy.html"
```

[corpus.py](corpus.py) and [qoi.py](qoi.py) prepare the input bytes. [measure.py](measure.py) records hashes before timing and uses [implementations.py](implementations.py) to select adapters. [timer.c](timer.c) times the native calls. [analyze.py](analyze.py), [reserved.py](reserved.py) and [stability.py](stability.py) read the saved samples. [cpu.py](cpu.py) and [memory.py](memory.py) record resource use separately.

[atlas_workflow.py](atlas_workflow.py) covers the full atlas pipeline. [sprite_bench.py](sprite_bench.py), [transform_bench.py](transform_bench.py) and [pack_bench.py](pack_bench.py) time individual steps. [analyze_sprites.py](analyze_sprites.py) verifies the measurements and separates comparisons with identical pixels from those with visible or hidden pixel changes.

The Rust crates under [challengers](challengers/) and [rotation](rotation/) are comparison adapters. [pins](pins/) contains download checksums. [patches/apple.patch](patches/apple.patch) reconstructs an older baseline from WLL. The current codec uses [native](../native/), [VP8](../vp8/) and [VP8L](../vp8l/). The frozen `.fast` inputs are WLL control files. New results identify QuickWebP Fast as `quick_fast` and check its decoded RGBA and worker determinism independently.

Results go under `.work`. Use a fresh `QUICKWEBP_RESULTS` path for a different codec build. Keep spare space for several gigabytes of reference inputs when running the full suite.
