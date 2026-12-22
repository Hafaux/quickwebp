#!/bin/sh
# Complete pinned QOI benchmark archive. Reuse prepared streams on repeat runs.
set -eu
cd "$(dirname "$0")/.."
. ./workbench/replay-env.sh
"$python" workbench/measure.py freeze --dest "$dest"
"$python" workbench/qoi.py
"$python" workbench/measure.py qoi --dest "$dest"
"$python" workbench/measure.py qoi --api --dest "$dest"
"$python" workbench/analyze.py qoi-native qoi-api --dest "$dest"
"$python" workbench/reserved.py --dest "$dest"
"$python" workbench/cpu.py
