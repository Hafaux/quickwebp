# Release downloads

Get the [latest private release](https://github.com/Hafaux/quickwebp/releases/latest) while signed in to GitHub. Download one runtime ZIP and extract the whole folder. Each runtime includes native libraries, Python modules, C headers, checks, an interactive example and license notices.

| Asset | Purpose |
| --- | --- |
| `QuickWebP-Mac-arm64.zip` | Apple Silicon with an M1 CPU target and a macOS 11 deployment target |
| `QuickWebP-Mac-M6.zip` | Optimized for the Apple M6 test host, targeting macOS 27.2 |
| `QuickWebP-Windows-x64.zip` | Windows x64, with SSE2, SSSE3 and AVX2 versions |
| `QuickWebP-Windows-x64-benchmark.zip` | The same Windows build plus the optional comparison libraries and timing tool |
| `QuickWebP-benchmarks.zip` | Raw benchmark samples, reports, measured sources and a checksum manifest |
| `QuickWebP-results.html` | Offline codec results by image collection |
| `QuickSprites-demo.html` | Interactive sprite sheet, draw calls and timing comparisons |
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

For normal development, `./build-native.sh` and `./build-sprites.sh` target the local CPU. Set `QUICKWEBP_CPU=apple-m1` and `MACOSX_DEPLOYMENT_TARGET=11.0` for both commands to build the baseline manually. See [the Windows build guide](../workbench/windows/README.md#rebuild-from-source) for the corresponding cross-build.

## Package new measurements

The [benchmark guide](benchmarks.md) explains the required runs. The following commands assume a completed codec run in `.work/replay` and a complete sprite run in `.work/sprites/results`. The example uses the current sources. The v0.1.0 benchmark archive retains its original source layout so the hashes recorded at measurement time can be checked.

```sh
python3.12 workbench/distribute.py --main .work/replay \
  --record sprites=.work/sprites/results --out .work/release/QuickWebP-benchmarks.zip
python3.12 workbench/chart.py --dest .work/replay
python3.12 workbench/sprite_report.py --demo sprites/example \
  --results .work/sprites/results --codec .work/replay
```

Use additional `--record label=directory` arguments only for completed runs. The source packager checks the recorded build and includes structured records. Downloaded images, build trees, machine settings and dependency caches stay local.
