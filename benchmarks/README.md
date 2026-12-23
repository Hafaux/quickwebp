# Benchmark QuickWebP

## Your images

Run with the Python package you want to measure. Pillow adds a libwebp comparison and loads PNG and JPEG inputs. NumPy accelerates quality metrics.

```sh
python3 benchmarks/portable_bench/runner.py --profile standard --corpus images/ -o local.json.gz
python3 benchmarks/portable_bench/report.py local.json.gz
python3 benchmarks/portable_bench/report.py before.json.gz after.json.gz
```

Omit `--profile` and `--corpus` for a synthetic smoke run. Use `--quickwebp-dir` to select an extracted package. Compare runs with matching input hashes, quality settings and worker counts. Timing includes Python calls and output allocation. CPU time sums work across threads.

## Native calls on Apple Silicon

Use CMake, Ninja, Git, Rust, Go and Python 3.12 with Pillow. The controls download pinned third-party sources and images. The full collection needs several gigabytes.

```sh
export PYTHON=python3.12
export PYTHONPATH=benchmarks/native:bindings/python
./benchmarks/native/build.sh
./benchmarks/native/prepare-misc.sh
./benchmarks/native/vp8/controls.sh
"$PYTHON" benchmarks/native/vp8/check.py
```

| Task | Command |
| --- | --- |
| Lossy encode and decode | `"$PYTHON" benchmarks/native/vp8/race.py core .work/vp8/core.jsonl.gz` |
| Summarize that run | `"$PYTHON" benchmarks/native/vp8/summarize.py .work/vp8/core.jsonl.gz` |
| Lossless development set | `./benchmarks/native/run.sh` |
| Full QOI set | `./benchmarks/native/holdout.sh` |
| Sprite pipeline | Build [sprites](../scripts/macos/build-sprites.sh), [draw controls](native/sprites/build-sprite-controls.sh) and [packing controls](native/sprites/build-pack-controls.sh), then run `./benchmarks/native/sprites/measure-sprites.sh .work/sprites/results` |

The native reports default to one worker per codec. Automatic threading lets each codec choose its own worker count.

Use a fresh `QUICKWEBP_RESULTS` directory per lossless build. `./benchmarks/native/replay-codec.sh .work/comparison` compares the working tree with `HEAD` or a Git revision set in `QUICKWEBP_BASELINE`. For a Windows comparison DLL, see [Windows packaging](../packaging/windows/README.md#rebuild-from-source).
