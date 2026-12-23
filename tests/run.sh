#!/bin/sh
# Local Apple Silicon smoke tests, with no downloads or Python dependencies.
set -eu
cd "$(dirname "$0")/.."
. ./toolchain.sh
export PYTHON="${PYTHON:-python3}"
./build-native.sh
./build-sprites.sh
mkdir -p .work
clang -std=c11 -Wall -Wextra -Werror -Inative -Isprites tests/check_link.c \
  .cache/tuned.dylib .cache/quicksprites.dylib -Wl,-rpath,"$PWD/.cache" \
  -o .work/check-link
.work/check-link
clang -std=c11 -Wall -Wextra -Werror -Inative tests/native/codec_api.c \
  .cache/tuned.dylib -Wl,-rpath,"$PWD/.cache" -o .work/check-codec-api
.work/check-codec-api
check_stage() {
  stage="$1"
  shift
  clang -mcpu=native -std=c11 -O3 -Wall -Wextra -Werror -ffp-contract=off \
    -I. -Inative -D_DARWIN_C_SOURCE -Wl,-dead_strip \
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
"$PYTHON" -B sprites/check.py "$@"
"$PYTHON" -B sprites/demo.py --out .work/example
