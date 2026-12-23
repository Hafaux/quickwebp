#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
. ./toolchain.sh
project_root=$(pwd)
cd .cache
mode=${1-}
set -- -mcpu=native -O3 -flto -std=c11 -dynamiclib
if [ "$mode" != quick ]; then
  clang "$@" -DWITH_IMAGEIO -Iwll/src -Ilibwebp-1.6.0/src -Iwpd/include "$project_root/workbench/control_bridge.c" wll/src/*.c \
    "$project_root/workbench/imageio.c" -framework CoreGraphics -framework ImageIO -framework CoreFoundation \
    ref/libwebp.a ref/libsharpyuv.a wpd/target/release/libwpd_capi.a -o stock.dylib
fi
clang "$@" -DPATCH_ONLY -Ituned/src "$project_root/workbench/control_bridge.c" tuned/src/*.c -o previous.dylib
"$project_root/build-native.sh"
