#!/bin/sh
# Build the independent reference in a separate Darwin symbol namespace.
set -eu
cd "$(dirname "$0")/.."
. ./toolchain.sh
base=.work/vp8/sanitizers
mkdir -p "$base"
python3 lossy/sources.py arm64 > "$base/codec.rsp"
python3 lossy/sources.py arm64 --reference > "$base/reference.rsp"
awk 'NF == 1 && $1 != "EXPORTS" { print "_" $1 }' workbench/windows/quickwebp.def > "$base/exports"
compile() {
  clang -mcpu=native -std=c11 -O2 -g -fblocks -D_DARWIN_C_SOURCE \
    -I. -Inative -Ithird_party/libwebp -Ithird_party/libwebp/src \
    -DWEBP_USE_THREAD -Wall -Wextra -Werror "$@"
}
compile -DNDEBUG -dynamiclib @"$base/reference.rsp" \
  -Wl,-install_name,@rpath/libreference.dylib -o "$base/libreference.dylib"
for sanitizer in address,undefined thread; do
  name="libquick-${sanitizer%%,*}.dylib"
  # A smaller scratch budget exercises the same stripe replay on modest inputs.
  compile -DQUICKWEBP_VP8 -DQW_TOKEN_BLOCKS=8192 -DQW_ALPHA_COPY_LIMIT=64 \
    -DPATCH_ONLY -DNDEBUG -dynamiclib \
    -fsanitize="$sanitizer" -fno-sanitize-recover=all -fno-omit-frame-pointer \
    "-Wl,-install_name,@rpath/$name,-exported_symbols_list,$base/exports" \
    native/*.c bridge.c @"$base/codec.rsp" -o "$base/$name"
  compile -fsanitize="$sanitizer" -fno-sanitize-recover=all -fno-omit-frame-pointer \
    tests/native/lossy.c "$base/$name" "$base/libreference.dylib" \
    -Wl,-rpath,@loader_path -o "$base/check-$sanitizer"
  echo "Testing with $sanitizer"
  TSAN_OPTIONS=halt_on_error=1 "$base/check-$sanitizer" "$@"
  compile -fsanitize="$sanitizer" -fno-sanitize-recover=all -fno-omit-frame-pointer \
    tests/native/codec_api.c "$base/$name" -Wl,-rpath,@loader_path \
    -o "$base/check-api-$sanitizer"
  TSAN_OPTIONS=halt_on_error=1 "$base/check-api-$sanitizer"
  compile -DQUICKWEBP_VP8 -DPATCH_ONLY \
    -fsanitize="$sanitizer" -fno-sanitize-recover=all -fno-omit-frame-pointer \
    -Wl,-dead_strip tests/native/limits.c lossy/color.c lossy/alpha.c \
    native/mem.c native/enc.c native/bitwriter.c native/huffman.c native/backward_refs.c \
    "$base/libreference.dylib" -Wl,-rpath,@loader_path \
    -o "$base/check-limits-$sanitizer"
  TSAN_OPTIONS=halt_on_error=1 "$base/check-limits-$sanitizer"
  if [ "$sanitizer" = address,undefined ]; then
    for stage in boolean coefficients filter gradient rgba_vp8 import_vp8; do
      compile -fsanitize="$sanitizer" -fno-sanitize-recover=all -fno-omit-frame-pointer \
        -Wl,-dead_strip "tests/native/$stage.c" "$base/libreference.dylib" \
        -Wl,-rpath,@loader_path -o "$base/check-$stage"
      "$base/check-$stage"
    done
  fi
done
