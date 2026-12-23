#!/bin/sh
# Complete pinned QOI benchmark archive. Reuse prepared streams on repeat runs.
set -eu
cd "$(dirname "$0")/../.."
. ./benchmarks/native/replay-env.sh
"$python" benchmarks/native/measure.py freeze --dest "$dest"
"$python" benchmarks/native/qoi.py
"$python" benchmarks/native/measure.py qoi --dest "$dest"
"$python" benchmarks/native/measure.py qoi --api --dest "$dest"
"$python" benchmarks/native/analyze.py qoi-native qoi-api --dest "$dest"
"$python" benchmarks/native/vp8l/reserved.py --dest "$dest"
"$python" benchmarks/native/cpu.py
