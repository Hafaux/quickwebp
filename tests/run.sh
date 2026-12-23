#!/bin/sh
# Local Apple Silicon smoke tests, with no downloads or Python dependencies.
set -eu
cd "$(dirname "$0")/.."
. ./scripts/macos/toolchain.sh
export PYTHON="${PYTHON:-python3}"
./scripts/macos/build-native.sh
./scripts/macos/build-sprites.sh
mkdir -p .work
clang -std=c11 -Wall -Wextra -Werror -Isrc -Iinclude/quickwebp -Isrc/sprites tests/check_link.c \
  .cache/tuned.dylib .cache/quicksprites.dylib -Wl,-rpath,"$PWD/.cache" \
  -o .work/check-link
.work/check-link
clang -std=c11 -Wall -Wextra -Werror -Isrc -Iinclude/quickwebp tests/native/codec_api.c \
  .cache/tuned.dylib -Wl,-rpath,"$PWD/.cache" -o .work/check-codec-api
.work/check-codec-api
check_stage() {
  stage="$1"
  shift
  clang -mcpu=native -std=c11 -O3 -Wall -Wextra -Werror -ffp-contract=off \
    -I. -Isrc -Iinclude/quickwebp -D_DARWIN_C_SOURCE -Wl,-dead_strip \
    "tests/native/$stage.c" "$@" -o ".work/check-$stage"
  ".work/check-$stage"
}
. ./tests/codec-stages.sh
check_stage embedding .cache/tuned.dylib -Wl,-rpath,"$PWD/.cache"
check_stage cutouts .cache/tuned.dylib -Wl,-rpath,"$PWD/.cache"
check_vp8_stages
check_vp8l_stages
"$PYTHON" -B tests/check_codec.py
"$PYTHON" -B tests/check_buffers.py
"$PYTHON" -B tests/check_sprites.py "$@"
"$PYTHON" -B examples/sprites/demo.py --out .work/example
