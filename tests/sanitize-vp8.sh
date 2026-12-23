#!/bin/sh
# The reference encoder is optional and is linked only to the comparison test.
set -eu
cd "$(dirname "$0")/.."
. ./scripts/macos/toolchain.sh
. ./tests/codec-stages.sh
base=.work/vp8/sanitizers
mkdir -p "$base"
compile() {
  clang -mcpu=native -std=c11 -O2 -g -D_DARWIN_C_SOURCE -ffp-contract=off \
    -I. -Isrc -Iinclude/quickwebp -Wall -Wextra -Werror -fno-omit-frame-pointer \
    -fsanitize="$sanitizer" -fno-sanitize-recover=all "$@"
}
check_stage() {
  stage=$1
  shift
  program="$base/check-$stage-$sanitizer"
  compile "tests/native/$stage.c" "$@" -Wl,-rpath,@loader_path -o "$program"
  TSAN_OPTIONS=halt_on_error=1 "$program"
}
for sanitizer in address,undefined thread; do
  name="libquick-${sanitizer%%,*}.dylib"
  compile -DNDEBUG -dynamiclib "-Wl,-install_name,@rpath/$name" \
    @src/sources.txt -o "$base/$name"
  check_stage codec_api "$base/$name"
  check_stage embedding -Iinclude "$base/$name"
  check_stage cutouts "$base/$name"
  if [ -f .cache/ref/libwebp.a ] && [ -f .cache/ref/libsharpyuv.a ]; then
    compile -I.cache/libwebp-1.6.0/src tests/native/lossy.c "$base/$name" \
      .cache/ref/libwebp.a .cache/ref/libsharpyuv.a \
      -Wl,-rpath,@loader_path -o "$base/compare-$sanitizer"
    TSAN_OPTIONS=halt_on_error=1 "$base/compare-$sanitizer" "$@"
  else
    echo "Skipping the optional comparison with the external libwebp build."
  fi
  check_vp8_stages
done
