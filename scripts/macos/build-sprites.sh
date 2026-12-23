#!/bin/sh
# Build the optional RGBA compositor separately so the codec stays reusable.
set -eu
cd "$(dirname "$0")/../.."
. ./scripts/macos/toolchain.sh
mkdir -p .cache
tmp=".cache/quicksprites.$$.dylib"
collect=".cache/_qs_collect.$$.so"
trap 'rm -f "$tmp" "$collect"' EXIT
cpu=${QUICKWEBP_CPU:-native}
clang -mcpu="$cpu" -O3 -flto -std=c11 -dynamiclib -Wall -Wextra -Werror \
  -fvisibility=hidden -ffp-contract=off -DQS_BUILD -Isrc -Iinclude/quickwebp \
  -Wl,-install_name,@rpath/quicksprites.dylib src/sprites/*.c -o "$tmp"
# The CPython helper is optional. No Python headers are needed to build the
# native renderer or use Python's portable struct.pack fallback.
py=${PYTHON:-python3}
inc=$("$py" -c 'import sys, sysconfig
if (sys.implementation.name == "cpython" and sys.version_info >= (3,10)
        and not sysconfig.get_config_var("Py_GIL_DISABLED")):
    print(sysconfig.get_path("include"))' 2>/dev/null || :)
if [ -n "$inc" ] && [ -f "$inc/Python.h" ]; then
  clang -mcpu="$cpu" -O3 -std=c11 -bundle -Wall -Wextra -Werror \
    -undefined dynamic_lookup -fvisibility=hidden -Isrc -Iinclude/quickwebp -Isrc/sprites \
    -isystem "$inc" bindings/python/collect.c "$tmp" -Wl,-rpath,@loader_path \
    -o "$collect"
  mv -f "$collect" .cache/_qs_collect.abi3.so
else
  printf '%s\n' 'Building without the optional CPython batch accelerator.'
  rm -f .cache/_qs_collect.abi3.so
fi
mv -f "$tmp" .cache/quicksprites.dylib
