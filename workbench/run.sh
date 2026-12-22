#!/bin/sh
# Development benchmarks. Completed latency passes are resumable.
set -eu
cd "$(dirname "$0")/.."
. ./workbench/replay-env.sh
"$python" workbench/measure.py freeze --dest "$dest"
"$python" tests/check_codec.py
"$python" tests/check_boundaries.py
"$python" tests/check_api.py
"$python" workbench/verify.py
"$python" workbench/transform_cases.py
"$python" workbench/group_cases.py
"$python" workbench/default_compat.py
"$python" workbench/large.py
"$python" workbench/periods.py
"$python" workbench/noise.py
"$python" workbench/fallbacks.py
./tests/sanitize.sh > "$dest/sanitizers.log" 2>&1 || {
  cat "$dest/sanitizers.log" >&2
  exit 1
}
cat "$dest/sanitizers.log"
"$python" workbench/measure.py dev --dest "$dest"
"$python" workbench/measure.py dev --api --dest "$dest"
"$python" workbench/analyze.py dev-native dev-api --dest "$dest"
"$python" workbench/memory.py
"$python" workbench/batch.py --dest "$dest"
"$python" workbench/ablate.py --dest "$dest"
