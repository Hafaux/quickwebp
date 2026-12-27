#!/bin/sh
# Runs many configurations at once and prints one line for each. Builds are kept, so
# later runs only compile what changed.
#
#   tests/all.sh                   the usual ones for this computer (about a minute)
#   tests/all.sh full              every one below but two
#   tests/all.sh native gcc-arm64  only these
#
# native address thread bindings    this computer. Bindings need Cargo, Node
#                                  and Python 3.10, which PYTHON can name
# reduced portable                 static and partial builds, SIMDe without native vectors
# macos-x86                        x86-64 with Rosetta, not part of `full`
# clang-arm64 gcc-arm64 clang-x86 gcc-x86 memory fuzz musl windows
#                                  Linux containers; needs Docker. `memory` finds
#                                  uninitialized values, `windows` uses MinGW and Wine
#
# QUICKWEBP_REFERENCE is a folder made by tests/libwebp.sh, for the comparisons with
# libwebp. It is created on the first run. FUZZ_SECONDS sets the length of each `fuzz` run.
set -eu
cd "$(dirname "$0")/.."
root=$PWD
work=${QUICKWEBP_CHECKS:-$root/.work/checks}
reference=${QUICKWEBP_REFERENCE:-$work/libwebp}
mkdir -p "$work"
export CMAKE_GENERATOR=Ninja

case ${1:-} in
  --one | --prepare) ;; # Calls itself. `set -e` has no effect in functions after ||.
  "") set -- native address ;;
  full) set -- native address thread bindings reduced portable clang-arm64 gcc-arm64 \
          clang-x86 gcc-x86 memory fuzz musl windows ;;
esac

build() { # name, tests at once, CMake options...
  dir=$work/$1
  jobs=$2
  shift 2
  set -- -DWEBP_COMPAT_REFERENCE="$library" -DWEBP_COMPAT_REFERENCE_HEADERS="$reference/src" "$@"
  cmake -S "$root" -B "$dir" "$@"
  # A compiler can crash under emulation. Real errors stay.
  cmake --build "$dir" || cmake --build "$dir" -j2
  # Without a library, CMake leaves the comparisons out.
  ctest --test-dir "$dir" -N | grep -c 'compare_' | grep -qx 3
  ctest --test-dir "$dir" -j"$jobs" --output-on-failure $exclude
}

plain() { # name, CMake options... Without the comparisons with libwebp.
  dir=$work/$1
  shift
  cmake -S "$root" -B "$dir" -DCMAKE_BUILD_TYPE=Release -DQUICKWEBP_FETCH_SIMDE=ON "$@"
  cmake --build "$dir"
  ctest --test-dir "$dir" -j4 --output-on-failure --no-tests=error
}

sanitized() { # name, tests at once, sanitizers, CMake options...
  flags="-fsanitize=$3 -fno-sanitize-recover=all -fno-omit-frame-pointer"
  name=$1
  jobs=$2
  shift 3
  exclude="-E consumer$also"
  build "$name" "$jobs" -DCMAKE_BUILD_TYPE=RelWithDebInfo -DQUICKWEBP_LTO=OFF \
    "-DCMAKE_C_FLAGS=$flags" "-DCMAKE_CXX_FLAGS=$flags" "$@"
}

run() {
  exclude=
  also=
  case $1 in
    native) build native 8 -DCMAKE_BUILD_TYPE=Release -DQUICKWEBP_CPU=native \
      -DCMAKE_C_FLAGS=-Werror ;;
    address) sanitized address 8 address,undefined ;;
    thread) TSAN_OPTIONS=halt_on_error=1 sanitized thread 4 thread ;;
    gcc) build gcc 4 -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=gcc -DCMAKE_CXX_COMPILER=g++ ;;
    clang) build clang 4 -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ ;;
    memory)
      # libpng and the other libwebp are not instrumented, so their values look uninitialized.
      also="|compare|cli"
      sanitized memory 4 memory -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ ;;
    reduced)
      plain reduced-static -DBUILD_SHARED_LIBS=OFF
      plain reduced-core -DQUICKWEBP_CORE_ONLY=ON
      plain reduced-no-threads -DQUICKWEBP_NO_THREADS=ON
      plain reduced-no-lossy -DQUICKWEBP_NO_LOSSY=ON
      plain reduced-no-lossless -DQUICKWEBP_NO_LOSSLESS=ON
      plain reduced-no-decode -DQUICKWEBP_NO_DECODE=ON
      plain reduced-smallest -DBUILD_SHARED_LIBS=OFF -DQUICKWEBP_NO_THREADS=ON \
        -DQUICKWEBP_NO_DECODE=ON -DQUICKWEBP_NO_LOSSLESS=ON
      ;;
    portable)
      plain portable -DQUICKWEBP_CORE_ONLY=ON -DQUICKWEBP_SIMDE_PORTABLE=ON \
        -DQUICKWEBP_X86_DISPATCH=OFF
      ;;
    macos-x86) plain macos-x86 -DCMAKE_OSX_ARCHITECTURES=x86_64 -DQUICKWEBP_BUILD_CLI=OFF ;;
    musl) plain musl ;;
    windows)
      wine wineboot --init || true # Tests that start at the same time would all do it.
      plain windows -DCMAKE_SYSTEM_NAME=Windows -DCMAKE_C_COMPILER=x86_64-w64-mingw32-gcc \
        -DCMAKE_CXX_COMPILER=x86_64-w64-mingw32-g++ -DCMAKE_CROSSCOMPILING_EMULATOR=wine \
        -DQUICKWEBP_BUILD_CLI=OFF ;;
    bindings)
      dir=$work/bindings
      mkdir -p "$dir" "$dir/tmp" "$dir/pip"
      # All files outside of $work.
      sources() {
        find . \( -name .git -o -path ./.work -o -path ./benchmarks \) -prune -o -type f \
          -exec cksum {} + | sort
      }
      sources > "$dir/before"
      export CARGO_TARGET_DIR="$dir/cargo"
      cargo test --locked
      cargo test --locked --no-default-features --features alloc,lossy,x86-dispatch
      cmake -S bindings/js -B "$dir/js"
      cmake --build "$dir/js"
      cmake --install "$dir/js" --prefix "$dir/js/package"
      node bindings/js/test.cjs "$dir/js/package"
      "${PYTHON:-python3}" -m venv --clear "$dir/python"
      # Keep pip's temporary wheels and cache, and any bytecode, below $work.
      TMPDIR="$dir/tmp" PIP_CACHE_DIR="$dir/pip" PYTHONDONTWRITEBYTECODE=1 \
        "$dir/python/bin/python" -m pip install -q --force-reinstall .
      PYTHONDONTWRITEBYTECODE=1 "$dir/python/bin/python" -I bindings/python/check.py
      sources > "$dir/after"
      diff "$dir/before" "$dir/after" || {
        echo "bindings changed files outside $work" >&2
        return 1
      }
      ;;
    fuzz)
      exclude="-E consumer|compare"
      build fuzz 4 -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_C_COMPILER=clang \
        -DCMAKE_CXX_COMPILER=clang++ -DQUICKWEBP_FUZZ=ON
      mkdir -p "$work/corpus" "$work/findings"
      "$(find "$dir" -name malformed -type f)" --save "$work/corpus"
      cd "$dir"
      # libFuzzer itself leaks a little when it forks.
      echo leak:fuzzer::FuzzWithFork > leaks.txt
      export LSAN_OPTIONS=suppressions=$dir/leaks.txt
      for target in decode options animation roundtrip; do
        seeds=$work/corpus
        if [ $target = animation ]; then
          seeds=$work/corpus-animation
          mkdir -p "$seeds"
          generator="$(find "$dir" -name webp_animation -type f)"
          for mode in 0 1 2 3; do "$generator" "$mode" write "$seeds/$mode.webp"; done
        fi
        if [ $target = roundtrip ]; then # Its input is a recipe for an image, not a file.
          seeds=$work/corpus-recipes
          mkdir -p "$seeds"
        fi
        if [ $target = options ]; then # Twelve bytes in front of each file choose the options.
          seeds=$work/corpus-options
          mkdir -p "$seeds"
          for file in "$root"/tests/fuzz/corpus/*.webp "$work"/corpus/[0-9]*.webp; do
            [ -f "$file" ] || continue
            { head -c 12 /dev/urandom; cat "$file"; } > "$seeds/$(basename "$file")"
          done
        fi
        "$(find "$dir" -name fuzz_$target -type f)" -max_total_time="${FUZZ_SECONDS:-60}" \
          -max_len=65536 -artifact_prefix="$work/findings/$target-" -fork=4 "$seeds"
      done
      ;;
    *) echo "Unknown configuration $1"; return 1 ;;
  esac
}

make_reference() { # Also sets $library.
  if [ "$(uname)" = Darwin ]; then library=$reference/build/libwebp.dylib
  else library=$reference/build/libwebp.so; fi
  [ -f "$library" ] || tests/libwebp.sh "$reference" > /dev/null
}

container() { # processor, configuration, image
  # MemorySanitizer has to turn off address randomization, which seccomp forbids.
  docker run --rm --platform "linux/$1" --security-opt seccomp=unconfined -v "$root:/src:ro" -v "quickwebp-checks-$3:/work" \
    -e QUICKWEBP_CHECKS=/work -e FUZZ_SECONDS "quickwebp-checks:$3" /src/tests/all.sh --one "$2"
}

# All jobs share these, so they come first.
prepare() {
  shift
  for job in "$@"; do
    case $job in
      reduced | portable | macos-x86 | musl | windows) ;;
      *) make_reference; break ;;
    esac
  done
  case $* in
    *musl*) docker build -q --platform linux/arm64 -t quickwebp-checks:musl \
      -f tests/docker/musl.Dockerfile tests/docker > /dev/null ;;
  esac
  case $* in
    *windows*) docker build -q --platform linux/amd64 -t quickwebp-checks:windows \
      -f tests/docker/windows.Dockerfile tests/docker > /dev/null ;;
  esac
  for processor in arm64 amd64; do
    case $processor/$* in
      arm64/*arm64* | arm64/*fuzz* | arm64/*memory* | amd64/*clang-x86* | amd64/*gcc-x86*)
        docker build -q --platform linux/$processor -t quickwebp-checks:$processor tests/docker > /dev/null
        docker run --rm --platform linux/$processor -v "$root:/src:ro" -v "quickwebp-checks-$processor:/work" \
          quickwebp-checks:$processor sh -c '[ -f /work/libwebp/build/libwebp.so ] ||
            { rm -rf /work/libwebp; /src/tests/libwebp.sh /work/libwebp; }' > /dev/null
        ;;
    esac
  done
}

case $1 in
  --prepare) prepare "$@"; exit ;;
  --one)
    case $2 in
      reduced | portable | macos-x86 | musl | windows) ;;
      *) make_reference ;;
    esac
    run "$2"
    exit ;;
esac
tests/all.sh --prepare "$@" > "$work/prepare.log" 2>&1 || { tail -20 "$work/prepare.log"; exit 1; }

for job in "$@"; do
  (
    start=$(date +%s)
    status=ok
    case $job in
      *-arm64) container arm64 "${job%-*}" arm64 ;;
      clang-x86 | gcc-x86) container amd64 "${job%-*}" amd64 ;;
      memory | fuzz) container arm64 "$job" arm64 ;;
      musl) container arm64 musl musl ;;
      windows) container amd64 windows windows ;;
      *) tests/all.sh --one "$job" ;;
    esac > "$work/$job.log" 2>&1 || status=FAILED
    tests=$(sed -n 's/.*tests passed.* out of \([0-9]*\)$/\1/p' "$work/$job.log" |
      awk '{ n += $1 } END { print n + 0 }')
    warnings=$(grep -c 'warning:' "$work/$job.log" || true)
    echo "$status  $job  $(($(date +%s) - start)) s  $tests tests  $warnings warnings"
    echo "$status" > "$work/$job.status"
    if [ $status != ok ]; then
      echo "      see $work/$job.log"
      grep -E 'error:|FAILED|Failed|\*\*\*|ERROR:|runtime error|(decode|options|animation|roundtrip)\.c:' "$work/$job.log" | head -12
    fi
  ) &
done
wait
for job in "$@"; do grep -qx ok "$work/$job.status"; done
