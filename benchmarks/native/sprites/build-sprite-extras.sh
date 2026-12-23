#!/bin/sh
# Optional controls only. Use separate import directories for the two PILs.
set -eu
cd "$(dirname "$0")/../../.."
. ./scripts/macos/toolchain.sh
base=.work/sprites
rust=benchmarks/native/sprites/rotation
py=${PYTHON:-python3}
mkdir -p "$base"
if [ ! -f "$rust/Cargo.lock" ]; then
  cargo generate-lockfile --manifest-path "$rust/Cargo.toml"
fi
RUSTFLAGS="-C target-cpu=native" cargo build --manifest-path "$rust/Cargo.toml" \
  --target-dir "$base/rotation" --locked --release
cp "$base/rotation/release/librotation_control.dylib" "$base/resize-serial.dylib"
RUSTFLAGS="-C target-cpu=native" cargo build --manifest-path "$rust/Cargo.toml" \
  --target-dir "$base/rotation" --locked --release --features parallel
cp "$base/rotation/release/librotation_control.dylib" "$base/resize-parallel.dylib"
uv pip install --python "$py" --no-deps --only-binary=:all: \
  --target "$base/allsimd" 'pillow-allsimd==13.0.0.post4'
