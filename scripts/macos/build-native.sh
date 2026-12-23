#!/bin/sh
set -eu
cd "$(dirname "$0")/../.."
. ./scripts/macos/toolchain.sh
mkdir -p .cache
tmp=".cache/tuned.$$.dylib"
exports=".cache/exports.$$"
trap 'rm -f "$tmp" "$exports"' EXIT
awk 'NF == 1 && $1 != "EXPORTS" { print "_" $1 }' platform/windows/quickwebp.def > "$exports"
clang -mcpu="${QUICKWEBP_CPU:-native}" -O3 -flto -std=c11 -ffp-contract=off -dynamiclib \
  -D_DARWIN_C_SOURCE -DNDEBUG -I. -Isrc -Iinclude/quickwebp \
  -Wl,-install_name,@rpath/tuned.dylib,-dead_strip,-exported_symbols_list,"$exports" \
  bindings/python/bridge.c @src/sources.txt -o "$tmp"
mv -f "$tmp" .cache/tuned.dylib
