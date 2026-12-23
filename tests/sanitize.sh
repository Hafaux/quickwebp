#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
. ./scripts/macos/toolchain.sh
export PYTHONPATH="$PWD/benchmarks/native:$PWD/bindings/python${PYTHONPATH:+:$PYTHONPATH}"
. ./tests/codec-stages.sh
base=.work/lossless-sanitizers
mkdir -p "$base"
fixtures=
if [ -f .work/corpus/kodak/index.json ] && [ -f .cache/stock.dylib ]; then
  "${PYTHON:-python3}" benchmarks/native/vp8l/reference_paths.py
  fixtures=.work/reference-streams.txt
fi
compile() {
  clang -mcpu=native -g -O2 -std=c11 -Wall -Wextra -Werror -ffp-contract=off \
    -I. -Isrc -Iinclude/quickwebp -D_DARWIN_C_SOURCE -fsanitize="$sanitizer" \
    -fno-sanitize-recover=all -fno-omit-frame-pointer "$@"
}
check_stage() {
  stage=$1
  shift
  program="$base/check-$stage-$sanitizer"
  compile "tests/native/$stage.c" "$@" -o "$program"
  TSAN_OPTIONS=halt_on_error=1 "$program"
}
for sanitizer in address,undefined thread; do
  check_vp8l_stages
  name="libquick-${sanitizer%%,*}.dylib"
  compile -DNDEBUG -dynamiclib "-Wl,-install_name,@rpath/$name" \
    @src/sources.txt -o "$base/$name"
  set -- "$base/$name" -Wl,-rpath,@loader_path
  check_stage band_checks "$@"
  if [ -f .cache/ref/libwebp.a ] && [ -f .cache/ref/libsharpyuv.a ]; then
    set -- "$@" -DWITH_REFERENCE -I.cache/libwebp-1.6.0/src \
      .cache/ref/libwebp.a .cache/ref/libsharpyuv.a
  fi
  compile tests/native/boundaries.c "$@" -o "$base/boundaries-$sanitizer"
  TSAN_OPTIONS=halt_on_error=1 "$base/boundaries-$sanitizer" $fixtures
done
