#!/bin/sh
# Comparison only. The actual packer has no third-party dependencies.
cd "$(dirname "$0")/../../.."
. ./scripts/macos/toolchain.sh
set -eu
base=.work/sprites
stbrev=21866938dc8288aec83f31bb02e655a0d3847cd7
rev=7dde22ed7a707b952b9f8fb263bf3c94f4cef898
mkdir -p "$base"
d="$base/rectpack2d"
if [ ! -e "$d" ]; then
  git init -q "$d"
  git -C "$d" fetch -q --depth=1 https://github.com/TeamHypersomnia/rectpack2D.git "$rev"
  git -C "$d" checkout --detach -q "$rev"
fi
test "$(git -C "$d" rev-parse HEAD)" = "$rev"
test -z "$(git -C "$d" status --porcelain)"
if [ ! -e "$base/stb_rect_pack.h" ]; then
  curl -fsSL "https://raw.githubusercontent.com/nothings/stb/$stbrev/stb_rect_pack.h" -o "$base/stb_rect_pack.h"
fi
echo "cc13ffb3eee8b07b82274a16481007ee1f8c852203a89ab41a3ab8a4a9e32db9  $base/stb_rect_pack.h" | shasum -c -a 256
clang++ -mcpu=native -O3 -flto -std=c++17 -dynamiclib -Wall -Wextra -Werror \
  -Isrc -Iinclude/quickwebp -Isrc/sprites -isystem "$base" -isystem "$d/src" \
  benchmarks/native/sprites/pack_controls.cpp -o "$base/pack-controls.dylib"
