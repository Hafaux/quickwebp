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
  clang -mcpu=native -std=c11 -O3 -Wall -Wextra -Werror -fblocks \
    -I. -Ithird_party/libwebp -Ithird_party/libwebp/src \
    -DWEBP_USE_THREAD -D_DARWIN_C_SOURCE -Wl,-dead_strip \
    "tests/native/$stage.c" "$@" -o ".work/check-$stage"
  ".work/check-$stage"
}
check_stage boolean
check_stage coefficients
check_stage gradient
check_stage rgba_vp8
check_stage import_vp8 third_party/libwebp/src/dsp/cpu.c \
  third_party/libwebp/src/enc/picture_tools_enc.c
"$PYTHON" -B tests/check_codec.py
"$PYTHON" -B tests/check_buffers.py
"$PYTHON" -B sprites/check.py "$@"
"$PYTHON" -B sprites/demo.py --out .work/example
