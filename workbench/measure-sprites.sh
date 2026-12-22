#!/bin/sh
# Run only after building both libraries and the benchmark-only controls.
# Record a complete run in a new directory. Fail on any correctness error.
set -eu
cd "$(dirname "$0")/.."
. ./toolchain.sh
dest=$1
py=${PYTHON:-python3}
export PYTHONDONTWRITEBYTECODE=1 PYGAME_HIDE_SUPPORT_PROMPT=1
for f in .cache/quicksprites.dylib .cache/tuned.dylib .cache/stock.dylib \
  .work/sprites/controls.dylib .work/sprites/pack-controls.dylib; do
  test -f "$f" || { echo "Missing $f" >&2; exit 1; }
done
mkdir -p "$(dirname "$dest")"
mkdir "$dest"
clang -std=c11 -O3 -flto -mcpu=native -Wall -Wextra -Werror \
  -Inative -Isprites -ffp-contract=off -framework Accelerate \
  workbench/sprite_cpu.c sprites/*.c -o .work/sprites/thread-cpu
"$py" -u sprites/check.py --require-accelerator --json "$dest/accuracy.json"
"$py" -u workbench/atlas_workflow.py --rounds 7 --out "$dest/atlas.json"
for side in 16 64 256; do
  case $side in
    16) across=32 ;;
    64) across=16 ;;
    256) across=4 ;;
  esac
  "$py" -u workbench/sprite_bench.py --side "$side" --across "$across" \
      --passes 3 --rounds 7 --out "$dest/sprites-$side.json"
done
if [ "${WITH_SPRITE_EXTRAS:-0}" = 1 ]; then
  "$py" -u workbench/transform_bench.py --extras --out "$dest/transform.json"
else
  "$py" -u workbench/transform_bench.py --out "$dest/transform.json"
fi
"$py" -u workbench/pack_bench.py --out "$dest/pack.json"
if [ "${WITH_SPRITE_EXTRAS:-0}" = 1 ]; then
  "$py" -u workbench/sprite_extras.py turns --out "$dest/turns.json"
  PYTHONPATH="$PWD/.work/sprites/allsimd${PYTHONPATH:+:$PYTHONPATH}" \
    "$py" -u workbench/sprite_extras.py allsimd --out "$dest/allsimd.json"
fi
.work/sprites/thread-cpu > "$dest/thread-cpu.csv"
"$py" workbench/analyze_sprites.py "$dest" --out "$dest/summary.json"
