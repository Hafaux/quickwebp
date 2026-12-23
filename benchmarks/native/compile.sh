#!/bin/sh
set -eu
cd "$(dirname "$0")/../.."
. ./scripts/macos/toolchain.sh
project_root=$(pwd)
cd .cache
mode=${1-}
set -- -mcpu=native -O3 -flto -std=c11 -dynamiclib
if [ "$mode" != quick ]; then
  clang "$@" -DWITH_IMAGEIO -Iwll/src -Ilibwebp-1.6.0/src -Iwpd/include "$project_root/benchmarks/native/control_bridge.c" wll/src/*.c \
    "$project_root/benchmarks/native/imageio.c" -framework CoreGraphics -framework ImageIO -framework CoreFoundation \
    ref/libwebp.a ref/libsharpyuv.a wpd/target/release/libwpd_capi.a -o stock.dylib
fi
clang "$@" -DPATCH_ONLY -Ituned/src "$project_root/benchmarks/native/control_bridge.c" tuned/src/*.c -o previous.dylib
"$project_root/scripts/macos/build-native.sh"
