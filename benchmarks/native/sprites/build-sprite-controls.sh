#!/bin/sh
# Compile optimized CPU controls, separate from the QuickSprites library.
set -eu
cd "$(dirname "$0")/../../.."
. ./scripts/macos/toolchain.sh
base=.work/sprites
d="$base/libyuv"
rev=e946d62f0fe87b679411ffcdfe03b54cf2b38aa8
mkdir -p "$base"
if [ ! -e "$d" ]; then
  git init -q "$d"
  git -C "$d" fetch -q --depth=1 https://chromium.googlesource.com/libyuv/libyuv "$rev"
  git -C "$d" checkout --detach -q "$rev"
fi
test "$(git -C "$d" rev-parse HEAD)" = "$rev"
test -z "$(git -C "$d" status --porcelain)"
cmake -G Ninja -S "$d" -B "$base/yuv-build" -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_FLAGS_RELEASE="-O3 -mcpu=native -DNDEBUG" -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
  -DCMAKE_POLICY_VERSION_MINIMUM=3.5
cmake --build "$base/yuv-build" --target yuv
clang -mcpu=native -O3 -std=c11 -dynamiclib -Wall -Wextra -Werror \
  -I"$d/include" -framework Accelerate benchmarks/native/sprites/sprite_controls.c \
  "$base/yuv-build/libyuv.a" -lc++ -o "$base/controls.dylib"
