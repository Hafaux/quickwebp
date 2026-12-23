#!/bin/sh
# Native comparisons on Apple Silicon. Keep each measurement in its own folder.
set -eu
cd "$(dirname "$0")/.."
out=${1:-.work/codec-comparison}
mkdir -p "$out"
if [ -n "$(ls -A "$out")" ]; then
  echo "Choose an empty directory for the new measurements" >&2
  exit 1
fi
git rev-parse --verify 'v0.4.0^{commit}' >/dev/null
export PYTHONPATH=workbench:.
export QUICKWEBP_RESULTS="$out/vp8l"
unset QUICKWEBP_CPU
. ./workbench/replay-env.sh
./build-native.sh
./workbench/vp8/controls.sh
"$python" workbench/qoi.py
"$python" workbench/vp8/inputs.py

# The old release has its own build script and vendored sources.
old=$(mktemp -d "$out/v040.XXXXXXXX")
trap 'rm -rf "$old"' EXIT
git archive v0.4.0 | tar -xf - -C "$old"
"$old/build-native.sh"
base="$old/.cache/tuned.dylib"

measure_presets() {
  "$python" workbench/vp8/presets.py "$out/vp8/$1.json.gz" \
    --baseline "$base" --baseline-compact --external-decode \
    --group "$2" --quality "$3" --threads "$4" --rounds "$5"
}
measure_presets reserved reserved 75 0 3
measure_presets dev development 75 0 5
measure_presets dev_single development 75 1 5
measure_presets diag80 diagnostic 80 1 3
measure_presets diag90 diagnostic 90 1 3
"$python" workbench/vp8/preset_report.py "$out/vp8" "$out/lossy.html"
"$python" workbench/paired.py --dest "$out/vp8l" --dataset qoi --before "$base"
"$python" workbench/cpu.py --full
"$python" workbench/codec_report.py "$out" --out "$out/results.json" \
  --html "$out/lossless.html"
