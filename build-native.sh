#!/bin/sh
set -eu
cd "$(dirname "$0")"
. ./toolchain.sh
mkdir -p .cache
tmp=".cache/tuned.$$.dylib"
exports=".cache/exports.$$"
trap 'rm -f "$tmp" "$exports"' EXIT
awk 'NF == 1 && $1 != "EXPORTS" { print "_" $1 }' platform/windows/quickwebp.def > "$exports"
clang -mcpu="${QUICKWEBP_CPU:-native}" -O3 -flto -std=c11 -dynamiclib \
  -D_DARWIN_C_SOURCE -DNDEBUG -I. -Inative \
  -Wl,-install_name,@rpath/tuned.dylib,-dead_strip,-exported_symbols_list,"$exports" \
  bridge.c @native/sources.txt -o "$tmp"
mv -f "$tmp" .cache/tuned.dylib
