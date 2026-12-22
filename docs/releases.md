# Release downloads

Get the [latest private release](https://github.com/Hafaux/quickwebp/releases/latest) while signed in to GitHub. Download one runtime ZIP and extract the whole folder. Each runtime includes native libraries, Python modules, C headers, checks, an interactive example and license notices.

| Asset | Purpose |
| --- | --- |
| `QuickWebP-Mac-arm64.zip` | Apple Silicon with an M1 CPU target and a macOS 11 deployment target |
| `QuickWebP-Mac-M6.zip` | Optimized for the Apple M6 test host, targeting macOS 27.2 |
| `QuickWebP-Windows-x64.zip` | Windows x64, with SSE2, SSSE3 and AVX2 versions |
| `QuickWebP-Windows-x64-benchmark.zip` | The same Windows build plus the optional comparison libraries and timing tool |
| `QuickWebP-benchmarks.zip` | Lossy benchmark samples, measured sources, summaries and a checksum manifest |
| `QuickWebP-results.html` | Offline lossy WebP results by operation and image group |
| `QuickSprites-demo.html` | Interactive sprite sheet from the lossless release, with its original draw calls and timing comparisons |
| `SHA256SUMS.txt` | SHA-256 hashes of the seven files above |

## Verify a download

On macOS, compare the digest of the downloaded ZIP with the corresponding line in the release's `SHA256SUMS.txt`. After extraction, use the separate manifest inside the folder to check its contents.

```sh
shasum -a 256 QuickWebP-Mac-arm64.zip
cd QuickWebP
shasum -a 256 -c SHA256SUMS.txt
python3 tests/check_codec.py
python3 sprites/check.py --short
```

On Windows, compare the ZIP digest in PowerShell, then follow [the Windows instructions](../workbench/windows/README.md).

```powershell
Get-FileHash .\QuickWebP-Windows-x64.zip -Algorithm SHA256
```

## Rebuild on Apple Silicon

Use Apple command line tools and a standard arm64 CPython 3.12 installation with headers. From the repository root, run

```sh
python3.12 workbench/bundle_macos.py --baseline --demo sprites/example
python3.12 workbench/bundle_macos.py --demo sprites/example
```

Each command builds in an isolated folder and writes to `.work/release`. The second targets the local CPU and uses the suffix `-native`. The packager extracts each ZIP, checks hashes and library paths, builds and runs a separate C client, tests the Python interfaces and regenerates the demo images and frame map.

For changes confined to the lossy codec, add `--lossy-only` to both commands. This keeps the archive and C checks, exercises both lossy presets and the sprite export paths, and skips the unrelated Python tests and demo rebuild. Compare the printed fixture digest between packages to check whether their output files agree.

For normal development, `./build-native.sh` and `./build-sprites.sh` target the local CPU. Set `QUICKWEBP_CPU=apple-m1` and `MACOSX_DEPLOYMENT_TARGET=11.0` for both commands to build the baseline manually. See [the Windows build guide](../workbench/windows/README.md#rebuild-from-source) for the corresponding cross-build.

## Package v0.3.0 lossy measurements

Run the [preset comparison](../workbench/vp8/README.md#compare-the-lossy-presets) from the measured checkout. Keep its three compressed records in `.work/vp8/presets` and use

```sh
python3.12 workbench/vp8/preset_report.py .work/vp8/presets \
  .work/release/QuickWebP-results.html
python3.12 workbench/distribute.py --record presets=.work/vp8/presets \
  --out .work/release/QuickWebP-benchmarks.zip
```

The archive holds the sources and raw samples under `records/presets`. From the extracted root, run `python3.12 workbench/vp8/preset_report.py records/presets results.html` to check the totals and regenerate the comparison offline.

## Package v0.2.0 lossy measurements

The [VP8 workbench](../workbench/vp8/README.md) describes the runs and [the results](lossy.md) list the exact settings. From the measured checkout, collect the completed records in `.work/vp8/evidence` and run

```sh
python3.12 workbench/vp8/report.py .work/vp8/evidence \
  .work/release/QuickWebP-results.html --summary .work/vp8/evidence/summary.json
python3.12 workbench/distribute.py --record vp8=.work/vp8/evidence \
  --out .work/release/QuickWebP-benchmarks.zip
```

The ZIP includes the source tree and `records/vp8`. The summaries can be checked offline with `python3.12 workbench/vp8/summarize.py records/vp8/core-*.jsonl.gz` after extracting the archive. The [v0.1.0 release](https://github.com/Hafaux/quickwebp/releases/tag/v0.1.0) retains the lossless and sprite benchmark records.

## Package lossless and sprite measurements

The [benchmark guide](benchmarks.md) explains the required runs. The following commands assume a completed codec run in `.work/replay` and a complete sprite run in `.work/sprites/results`. The example uses the current sources. The v0.1.0 benchmark archive retains its original source layout so the hashes recorded at measurement time can be checked.

```sh
python3.12 workbench/distribute.py --main .work/replay \
  --record sprites=.work/sprites/results --out .work/release/QuickWebP-benchmarks.zip
python3.12 workbench/chart.py --dest .work/replay
python3.12 workbench/sprite_report.py --demo sprites/example \
  --results .work/sprites/results --codec .work/replay
```

Use additional `--record label=directory` arguments only for completed runs. The packager checks the source hashes for a lossless `--main` run. For lossy runs, `report.py` checks that all suites used the same build. Downloaded images, build trees, machine settings and dependency caches stay local.
