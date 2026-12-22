#!/bin/sh
set -eu
cd "$(dirname "$0")"
. ./toolchain.sh
mkdir -p .cache
tmp=".cache/tuned.$$.dylib"
exports=".cache/exports.$$"
sources=".cache/sources.$$"
trap 'rm -f "$tmp" "$exports" "$sources"' EXIT
awk 'NF == 1 && $1 != "EXPORTS" { print "_" $1 }' workbench/windows/quickwebp.def > "$exports"
python3 lossy/sources.py arm64 > "$sources"
clang -mcpu="${QUICKWEBP_CPU:-native}" -O3 -flto -std=c11 -dynamiclib -fblocks \
  -DPATCH_ONLY -DQUICKWEBP_VP8 -DWEBP_USE_THREAD \
  -D_DARWIN_C_SOURCE -DNDEBUG -I. -Inative -Ithird_party/libwebp -Ithird_party/libwebp/src \
  -Wl,-install_name,@rpath/tuned.dylib,-dead_strip,-exported_symbols_list,"$exports" \
  bridge.c native/*.c @"$sources" -o "$tmp"
mv -f "$tmp" .cache/tuned.dylib
