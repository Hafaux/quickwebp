#!/bin/sh
# Frozen upstream libwebp development snapshot for the supplementary comparison.
set -eu
cd "$(dirname "$0")/../.."
. ./scripts/macos/toolchain.sh
ref=b1609178add37f26742464283179a69cd836620d
sha=ac5acfce4521a7532a36079f2ae6fcd9ef4d025ed77a8850d3e5436bcfe5e3a6
src=".work/rivals/libwebp-$ref"
out=".work/rivals/head-build"
mkdir -p .work/rivals
if [ ! -f "$src.tar.gz" ]; then
  curl -fsSL --retry 3 "https://codeload.github.com/webmproject/libwebp/tar.gz/$ref" -o "$src.tar.part"
  mv "$src.tar.part" "$src.tar.gz"
fi
printf '%s  %s\n' "$sha" "$src.tar.gz" | shasum -a 256 -c -
tar -xzf "$src.tar.gz" -C .work/rivals
cmake -G Ninja -S "$src" -B "$out" -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_C_FLAGS="-mcpu=native -flto" -DWEBP_BUILD_EXTRAS=OFF \
  -DWEBP_BUILD_ANIM_UTILS=OFF -DWEBP_BUILD_CWEBP=OFF -DWEBP_BUILD_DWEBP=OFF \
  -DWEBP_BUILD_GIF2WEBP=OFF -DWEBP_BUILD_IMG2WEBP=OFF -DWEBP_BUILD_VWEBP=OFF \
  -DWEBP_BUILD_WEBPINFO=OFF -DWEBP_BUILD_WEBPMUX=OFF
cmake --build "$out" --target webp sharpyuv
clang -mcpu=native -O3 -flto -std=c11 -dynamiclib \
  -I.cache/wll/src -I"$src/src" -I.cache/wpd/include benchmarks/native/control_bridge.c .cache/wll/src/*.c \
  "$out/libwebp.a" "$out/libsharpyuv.a" .cache/wpd/target/release/libwpd_capi.a \
  -o .cache/libwebp-head.dylib
wuffs_ref=38daabfd0423f56e4d9f691039760de68c1446a8
wuffs_sha=c46b2e687ae50715c35b14d0f2e03dacf93de9331040aed2e12e390b98e191f7
wuffs=.work/rivals/wuffs
mkdir -p "$wuffs"
if [ ! -f "$wuffs/wuffs.c" ]; then
  curl -fsSL --retry 3 "https://raw.githubusercontent.com/google/wuffs/$wuffs_ref/release/c/wuffs-unsupported-snapshot.c" -o "$wuffs/wuffs.part"
  mv "$wuffs/wuffs.part" "$wuffs/wuffs.c"
fi
printf '%s  %s\n' "$wuffs_sha" "$wuffs/wuffs.c" | shasum -a 256 -c -
clang -mcpu=native -O3 -flto -std=c11 -dynamiclib -Wall -Wextra -Wno-unused-function \
  -I"$wuffs" -I"$src/src" benchmarks/native/decoders.c "$out/libwebp.a" "$out/libsharpyuv.a" \
  -o .cache/decoder-controls.dylib
