#!/bin/sh
# Development benchmarks. Completed latency passes are resumable.
set -eu
cd "$(dirname "$0")/../.."
. ./benchmarks/native/replay-env.sh
"$python" benchmarks/native/measure.py freeze --dest "$dest"
"$python" tests/check_codec.py
"$python" tests/check_boundaries.py
"$python" tests/check_api.py
"$python" benchmarks/native/vp8l/verify.py
"$python" benchmarks/native/vp8l/transform_cases.py
"$python" benchmarks/native/vp8l/group_cases.py
"$python" benchmarks/native/vp8l/default_compat.py
"$python" benchmarks/native/vp8l/large.py
"$python" benchmarks/native/vp8l/periods.py
"$python" benchmarks/native/vp8l/noise.py
"$python" benchmarks/native/vp8l/fallbacks.py
./tests/sanitize.sh > "$dest/sanitizers.log" 2>&1 || {
  cat "$dest/sanitizers.log" >&2
  exit 1
}
cat "$dest/sanitizers.log"
"$python" benchmarks/native/measure.py dev --dest "$dest"
"$python" benchmarks/native/measure.py dev --api --dest "$dest"
"$python" benchmarks/native/analyze.py dev-native dev-api --dest "$dest"
"$python" benchmarks/native/vp8l/memory.py
"$python" benchmarks/native/vp8l/batch.py --dest "$dest"
"$python" benchmarks/native/vp8l/ablate.py --dest "$dest"
