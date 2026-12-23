#!/bin/sh
# Feasibility check for the CPU-specific routines. Both targets still use
# macOS dispatch, so these binaries are only for macOS.
set -eu
cd "$(dirname "$0")/.."
. ./scripts/macos/toolchain.sh
out=.work/portable
mkdir -p "$out"
simde=${SIMDE_ROOT:-"$out/simde"}
rev=2a00b791016f71a2f49e2a51553e53987ad28a58
if [ ! -e "$simde" ]; then
  git -c advice.detachedHead=false clone --quiet --depth=1 --branch v0.8.4 \
    https://github.com/simd-everywhere/simde.git "$simde"
fi
if [ "$(git -C "$simde" rev-parse HEAD)" != "$rev" ] || \
   ! git -C "$simde" diff --quiet HEAD -- simde; then
  echo "Expected the unmodified SIMDe v0.8.4 headers at $simde" >&2
  exit 1
fi
set -- -Wno-psabi -std=c11 -O3 -ffp-contract=off -Iplatform/x86 \
  -isystem "$simde" -D_DARWIN_C_SOURCE -I. -Isrc -Iinclude/quickwebp -Iinclude
clang -arch x86_64 -march=x86-64 "$@" -dynamiclib bindings/python/bridge.c @src/sources.txt \
  -o "$out/x86_64.dylib"
for stage in embedding boundaries; do
  clang -arch x86_64 -march=x86-64 "$@" "tests/native/$stage.c" \
    "$out/x86_64.dylib" -o "$out/x86_64-$stage"
  if [ "$(uname -m)" = x86_64 ]; then "$out/x86_64-$stage"; fi
done
file "$out/x86_64.dylib" "$out/x86_64-embedding"
if [ "$(uname -m)" != x86_64 ]; then
  echo "Cross-compiled the x86-64 build. It has not been run on this host."
fi
clang "$@" -DSIMDE_NO_NATIVE -dynamiclib @src/sources.txt -o "$out/portable.dylib"
for stage in embedding boundaries; do
  clang "$@" "tests/native/$stage.c" "$out/portable.dylib" -o "$out/portable-$stage"
  "$out/portable-$stage"
done
