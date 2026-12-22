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
clang -mcpu=native -std=c11 -O3 -Wall -Wextra -Werror -fblocks \
  -I. -Ithird_party/libwebp tests/native/rgba_vp8.c -o .work/check-vp8-color
.work/check-vp8-color
"$PYTHON" -B tests/check_codec.py
"$PYTHON" -B sprites/check.py "$@"
"$PYTHON" -B sprites/demo.py --out .work/example
