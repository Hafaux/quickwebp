#!/bin/sh
# Native comparisons on Apple Silicon. Keep each measurement in its own folder.
set -eu
cd "$(dirname "$0")/../.."
out=${1:-.work/codec-comparison}
mkdir -p "$out"
if [ -n "$(ls -A "$out")" ]; then
  echo "Choose an empty directory for the new measurements" >&2
  exit 1
fi
revision=$(git rev-parse --verify --end-of-options "${QUICKWEBP_BASELINE:-HEAD}^{commit}")
export QUICKWEBP_RESULTS="$out/vp8l"
unset QUICKWEBP_CPU
. ./benchmarks/native/replay-env.sh
./scripts/macos/build-native.sh
./benchmarks/native/vp8/controls.sh
"$python" benchmarks/native/qoi.py
"$python" benchmarks/native/vp8/inputs.py

# Compare the working tree with a committed build using its own sources.
old=$(mktemp -d "$out/baseline.XXXXXXXX")
trap 'rm -rf "$old"' EXIT
git archive "$revision" | tar -xf - -C "$old"
if [ -x "$old/scripts/macos/build-native.sh" ]; then
  "$old/scripts/macos/build-native.sh"
else
  "$old/build-native.sh"
fi
printf '%s\n' "$revision" > "$out/baseline.txt"
base="$old/.cache/tuned.dylib"

measure_presets() {
  "$python" benchmarks/native/vp8/presets.py "$out/vp8/$1.json.gz" \
    --baseline "$base" --baseline-compact --external-decode \
    --group "$2" --quality "$3" --threads "$4" --rounds "$5"
}
measure_presets reserved reserved 75 0 3
measure_presets dev development 75 0 5
measure_presets dev_single development 75 1 5
measure_presets diag80 diagnostic 80 1 3
measure_presets diag90 diagnostic 90 1 3
"$python" benchmarks/native/vp8/preset_report.py "$out/vp8" "$out/lossy.html"
"$python" benchmarks/native/vp8l/paired.py --dest "$out/vp8l" --dataset qoi --before "$base"
"$python" benchmarks/native/cpu.py --full
"$python" benchmarks/native/codec_report.py "$out" --out "$out/results.json" \
  --html "$out/lossless.html"
