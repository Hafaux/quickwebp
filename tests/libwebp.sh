#!/bin/sh
# Builds the original libwebp 1.6.0 in a new directory for the comparison tests.
# Prints the variables for the steps that follow.
set -eu
git init -q "$1"
cd "$1"
git fetch -q --depth 1 https://github.com/webmproject/libwebp.git \
  4fa21912338357f89e4fd51cf2368325b59e9bd9
git checkout -q FETCH_HEAD
{
  cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=ON \
    -DWEBP_BUILD_CWEBP=OFF -DWEBP_BUILD_DWEBP=OFF -DWEBP_BUILD_GIF2WEBP=OFF \
    -DWEBP_BUILD_IMG2WEBP=OFF -DWEBP_BUILD_VWEBP=OFF -DWEBP_BUILD_WEBPINFO=OFF \
    -DWEBP_BUILD_WEBPMUX=OFF -DWEBP_BUILD_EXTRAS=OFF -DWEBP_BUILD_ANIM_UTILS=OFF
  cmake --build build --parallel --target webp libwebpmux webpdemux
} >&2
case $(uname) in
  Darwin) library=$PWD/build/libwebp.dylib ;;
  *) library=$PWD/build/libwebp.so ;;
esac
test -f "$library"
echo "REFERENCE=$library"
echo "HEADERS=$PWD/src"
