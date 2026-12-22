#!/bin/sh
set -eu
cd "$(dirname "$0")"
. ./toolchain.sh
mkdir -p .cache
tmp=".cache/tuned.$$.dylib"
trap 'rm -f "$tmp"' EXIT
clang -mcpu="${QUICKWEBP_CPU:-native}" -O3 -flto -std=c11 -dynamiclib -fblocks \
  -DPATCH_ONLY -Wl,-install_name,@rpath/tuned.dylib -Inative bridge.c native/*.c -o "$tmp"
mv -f "$tmp" .cache/tuned.dylib
