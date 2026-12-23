#!/bin/sh
# After benchmarks/native/build.sh, build the additional lossy controls on Apple silicon.
set -eu
cd "$(dirname "$0")/../../.."
. ./scripts/macos/toolchain.sh
base=.work/vp8
src=$base/pins
out=$base/build
jobs=${WORKBENCH_JOBS:-4}
mkdir -p "$src" "$out"
if [ ! -f .cache/ref/libwebp.a ] || [ ! -f .cache/stock.dylib ]; then
  echo 'Run benchmarks/native/build.sh first.' >&2
  exit 1
fi
# The libwebp source archive, extraction and CMake cache are keyed by
# revision. Refreshing this control can reuse the large video builds.
other_pins() { awk '$1 != "libwebp"' "$1"; }
if [ -f "$src/vp8.txt" ] && [ "$(other_pins benchmarks/native/pins/vp8.txt)" != "$(other_pins "$src/vp8.txt")" ]; then
  echo 'Pins changed. Use a fresh .work/vp8 directory for this comparison.' >&2
  exit 1
fi
# Include the independently published WPD stills. Use an atomic rename
# so interrupted downloads and source extractions are not reused.
while read -r name repo rev sum; do
  if [ "$name" = libwebp ]; then
    name="libwebp-$rev"
    webp=$name
  fi
  file="$src/$name.tar.gz"
  if [ ! -f "$file" ]; then
    curl -fsSL --retry 3 "https://codeload.github.com/$repo/tar.gz/$rev" -o "$file.part"
    mv "$file.part" "$file"
  fi
  printf '%s  %s\n' "$sum" "$file" | shasum -a 256 -c -
  if [ ! -d "$src/$name" ]; then
    tmp=$(mktemp -d "$src/$name.XXXXXX")
    tar -xzf "$file" --strip-components=1 -C "$tmp"
    mv "$tmp" "$src/$name"
  fi
done < benchmarks/native/pins/vp8.txt

cmake -G Ninja -S "$src/$webp" -B "$out/$webp" -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_C_FLAGS="-mcpu=native -flto" -DWEBP_BUILD_EXTRAS=OFF \
  -DWEBP_BUILD_ANIM_UTILS=OFF -DWEBP_BUILD_CWEBP=OFF -DWEBP_BUILD_DWEBP=OFF \
  -DWEBP_BUILD_GIF2WEBP=OFF -DWEBP_BUILD_IMG2WEBP=OFF -DWEBP_BUILD_VWEBP=OFF \
  -DWEBP_BUILD_WEBPINFO=OFF -DWEBP_BUILD_WEBPMUX=OFF
cmake --build "$out/$webp" -j "$jobs" --target webp sharpyuv
adapter() {
  clang -std=c11 -dynamiclib -Wall -Wextra -Werror -mcpu=native -O3 -flto \
    -I"$1/src" benchmarks/native/vp8/controls.c benchmarks/native/vp8/quality.c \
    "$2/libwebp.a" "$2/libsharpyuv.a" \
    -o "$out/$3.dylib"
}
adapter .cache/libwebp-1.6.0 .cache/ref google
adapter "$src/$webp" "$out/$webp" head

mkdir -p "$out/libvpx-head" "$out/ffmpeg-head"
(
  cd "$out/libvpx-head"
  if [ ! -f Makefile ]; then
    CC=clang CXX=clang++ CFLAGS="-O3 -mcpu=native -flto" CXXFLAGS="-O3 -mcpu=native -flto" \
      ../../pins/libvpx/configure --target=arm64-darwin25-gcc --enable-pic \
      --enable-realtime-only --disable-vp9 --disable-examples --disable-tools \
      --disable-unit-tests --disable-docs --disable-install-docs
  fi
  make -j "$jobs"
)
(
  cd "$out/ffmpeg-head"
  if [ ! -f ffbuild/config.mak ]; then
    ../../pins/ffmpeg/configure --disable-programs --disable-doc --disable-network \
      --disable-autodetect --disable-avformat --disable-avfilter --disable-swresample \
      --disable-swscale --disable-avdevice --disable-everything --enable-decoder=webp,vp8 \
      --disable-debug --enable-pic --enable-lto --extra-cflags='-O3 -mcpu=native'
  fi
  make -j "$jobs"
)
# Give both video decoders the same fast, exact RGBA conversion as QuickWebP.
# The libvpx encoder also gets our fast RGBA import and a reusable context.
clang -O3 -mcpu=native -flto -std=c11 -D_DARWIN_C_SOURCE -DNDEBUG -ffp-contract=off -dynamiclib \
  -I. -Isrc -Iinclude/quickwebp \
  -I"$out/ffmpeg-head" -I"$src/ffmpeg" -I"$out/libvpx-head" -I"$src/libvpx" \
  benchmarks/native/vp8/other.c src/vp8/convert.c "$out/libvpx-head/libvpx.a" \
  "$out/ffmpeg-head/libavcodec/libavcodec.a" "$out/ffmpeg-head/libavutil/libavutil.a" \
  -o "$out/other.dylib"

PYTHONPATH=benchmarks/native:bindings/python "${PYTHON:-python3}" -c 'from compare_go import build; print(build())'
cp benchmarks/native/pins/vp8.txt "$src/vp8.txt"
