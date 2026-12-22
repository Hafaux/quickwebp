#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
. ./toolchain.sh
mkdir -p .work
clang -mcpu=native -O3 -Wall -Wextra -Werror -Wno-unused-function -fblocks -std=c11 -Inative \
  tests/native/masks.c -o .work/masks
.work/masks
set --
fixtures=
if [ -f .work/corpus/kodak/index.json ] && [ -f .cache/stock.dylib ]; then
  "${PYTHON:-python3}" workbench/reference_paths.py
  fixtures=.work/reference-streams.txt
fi
if [ -f .cache/ref/libwebp.a ]; then
  set -- -DWITH_REFERENCE -I.cache/libwebp-1.6.0/src .cache/ref/libwebp.a .cache/ref/libsharpyuv.a
fi
clang -mcpu=native -g -O2 -Wall -Wextra -Werror -fblocks -std=c11 -Inative \
  -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer \
  tests/native/boundaries.c native/*.c "$@" -o .work/boundaries
.work/boundaries $fixtures
clang -mcpu=native -g -O2 -Wall -Wextra -Werror -fblocks -std=c11 -Inative \
  -fsanitize=thread -fno-omit-frame-pointer tests/native/boundaries.c native/*.c -o .work/concurrency
TSAN_OPTIONS=halt_on_error=1 .work/concurrency $fixtures
for sanitizer in address,undefined thread; do
  clang -mcpu=native -g -O2 -Wall -Wextra -Werror -fblocks -std=c11 -Inative \
    -fsanitize="$sanitizer" -fno-sanitize-recover=all -fno-omit-frame-pointer \
    tests/native/band_checks.c native/*.c -o ".work/bands-$sanitizer"
  TSAN_OPTIONS=halt_on_error=1 ".work/bands-$sanitizer"
done
