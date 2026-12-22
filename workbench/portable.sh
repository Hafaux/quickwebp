#!/bin/sh
# Feasibility check for the CPU-specific routines. Both targets still use
# macOS dispatch, so these binaries are only for macOS.
set -eu
cd "$(dirname "$0")/.."
. ./toolchain.sh
out=.work/portable
mkdir -p "$out/include"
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
cp workbench/windows/arm_neon.h "$out/include/arm_neon.h"
set -- -Wno-psabi -std=c11 -O3 -fblocks -I"$out/include" -I"$simde" -Inative
clang -arch x86_64 -mssse3 "$@" -dynamiclib -DPATCH_ONLY bridge.c native/*.c \
  -o "$out/x86_64.dylib"
clang -arch x86_64 -mssse3 "$@" tests/native/boundaries.c native/*.c -o "$out/x86_64-test"
clang -arch x86_64 -mssse3 "$@" tests/native/masks.c -o "$out/x86_64-masks"
file "$out/x86_64.dylib" "$out/x86_64-test"
if [ "$(uname -m)" = x86_64 ]; then
  "$out/x86_64-masks"
  "$out/x86_64-test"
else
  echo "Cross-compiled the x86-64 build. It has not been run on this host."
fi
clang -DSIMDE_NO_NATIVE tests/native/masks.c "$@" -o "$out/portable-masks"
"$out/portable-masks"
if [ -f .cache/ref/libwebp.a ]; then
  set -- "$@" -DWITH_REFERENCE -I.cache/libwebp-1.6.0/src .cache/ref/libwebp.a .cache/ref/libsharpyuv.a
fi
clang -DSIMDE_NO_NATIVE tests/native/boundaries.c native/*.c "$@" -o "$out/portable-test"
echo "Testing the portable implementation on the host CPU"
"$out/portable-test"
