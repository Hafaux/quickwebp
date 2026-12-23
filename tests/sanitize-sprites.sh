#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
. ./scripts/macos/toolchain.sh
mkdir -p .work/sprites
clang -mcpu=native -O3 -Wall -Wextra -Werror -std=c11 -Isrc -Iinclude/quickwebp -Isrc/sprites \
  -ffp-contract=off tests/native/blend_checks.c -o .work/sprites/check-blends
.work/sprites/check-blends
clang -mcpu=native -O3 -Wall -Wextra -Werror -std=c11 -Isrc -Iinclude/quickwebp -Isrc/sprites \
  -ffp-contract=off tests/native/filter_checks.c -o .work/sprites/check-filter
.work/sprites/check-filter
for config in native fallback; do
  # Exercise the portable 4x4 tiles and pair loads without byte shuffles.
  set --
  if [ "$config" = fallback ]; then set -- -DQS_NO_SME -DQS_NO_TABLE; fi
  out=.work/sprites/check-$config
  clang -mcpu=native -O3 -Wall -Wextra -Werror -std=c11 -Isrc -Iinclude/quickwebp -Isrc/sprites \
    -ffp-contract=off -DQS_RAW_TEST "$@" tests/native/sprite_checks.c src/sprites/*.c -o "$out"
  "$out"
done
for check in address,undefined thread; do
  out=.work/sprites/test-$check
  clang -mcpu=native -g -O2 -Wall -Wextra -Werror -std=c11 -D_DARWIN_C_SOURCE -I. \
    -Isrc -Iinclude/quickwebp -Isrc/sprites -ffp-contract=off -fno-omit-frame-pointer \
    -fsanitize="$check" -fno-sanitize-recover=all \
    tests/native/sprite_checks.c src/sprites/*.c @src/sources.txt -o "$out"
  TSAN_OPTIONS=halt_on_error=1 "$out"
done
