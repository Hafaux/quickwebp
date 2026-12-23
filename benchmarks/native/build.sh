#!/bin/sh
set -eu
cd "$(dirname "$0")/../.."
. ./scripts/macos/toolchain.sh
mkdir -p .cache/kodak
project_root=$(pwd)
cd .cache
get() {
  if [ ! -s "$2" ]; then
    curl -fsSL --retry 3 "$1" -o "$2.tmp"
    mv "$2.tmp" "$2"
  fi
}
for i in 1 2 3 4 5; do
  get "https://www.gstatic.com/webp/gallery/$i.png" "photo$i.png"
  get "https://www.gstatic.com/webp/gallery3/$i.png" "alpha$i.png"
done
for i in $(seq -w 1 24); do
  get "https://r0k.us/graphics/kodak/kodak/kodim$i.png" "kodak/kodim$i.png"
done
get https://storage.googleapis.com/downloads.webmproject.org/releases/webp/libwebp-1.6.0.tar.gz libwebp.tar.gz
shasum -a 256 -c "$project_root/benchmarks/native/pins/inputs.sha256"
if [ ! -d libwebp-1.6.0 ]; then tar xzf libwebp.tar.gz; fi
repo() {
  get "https://codeload.github.com/$1/tar.gz/$3" "$2.tar.gz"
  grep "  $2.tar.gz$" "$project_root/benchmarks/native/pins/references.sha256" | shasum -a 256 -c -
  if [ ! -d "$2" ]; then
    mkdir -p "$2.tmp"
    tar xzf "$2.tar.gz" -C "$2.tmp" --strip-components=1
    mv "$2.tmp" "$2"
  fi
}
repo NovelAI/wll wll 62546cf5a09a7da8af0c5e1b62905c63e504851f
repo halidecx/wpd wpd 32db2ea1759d2ebf05b6c38bc0d99d84b5876c17
cmake -S libwebp-1.6.0 -B ref -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_FLAGS="-mcpu=native" \
  -DWEBP_BUILD_EXTRAS=OFF -DWEBP_BUILD_ANIM_UTILS=OFF -DWEBP_BUILD_CWEBP=OFF \
  -DWEBP_BUILD_DWEBP=OFF -DWEBP_BUILD_GIF2WEBP=OFF -DWEBP_BUILD_IMG2WEBP=OFF \
  -DWEBP_BUILD_VWEBP=OFF -DWEBP_BUILD_WEBPINFO=OFF -DWEBP_BUILD_WEBPMUX=OFF
ninja -C ref webp sharpyuv
export RUSTFLAGS="-C target-cpu=native"
(cd wpd && cargo build --manifest-path capi/Cargo.toml --release --locked)
(cd "$project_root/benchmarks/native/challengers" && cargo build --release --locked)
# Rebuild the older Mac baseline from the pinned WLL files on every run.
mkdir -p tuned/src
cp wll/src/* tuned/src/
patch -s -d tuned -p1 < "$project_root/benchmarks/native/patches/apple.patch"
"$project_root/benchmarks/native/compile.sh"
