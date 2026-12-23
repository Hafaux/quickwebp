# shellcheck shell=sh
# Run from the project directory.
. ./scripts/macos/toolchain.sh
export PYTHONPATH="$PWD/benchmarks/native:$PWD/bindings/python${PYTHONPATH:+:$PYTHONPATH}"
python=${PYTHON:-python3}
export QUICKWEBP_RESULTS="${QUICKWEBP_RESULTS:-.work/replay}"
dest=$QUICKWEBP_RESULTS
mkdir -p "$dest"
if [ ! -x "$python" ] && ! command -v "$python" >/dev/null 2>&1; then
  echo 'Set PYTHON to a Python 3.12 interpreter with Pillow installed.' >&2
  exit 1
fi
if [ ! -f .cache/stock.dylib ] || [ ! -f .cache/previous.dylib ] || [ ! -f .cache/tuned.dylib ] || [ ! -f benchmarks/native/challengers/target/release/libchallengers.dylib ]; then
  ./benchmarks/native/build.sh
fi
./benchmarks/native/prepare-misc.sh
if [ ! -s .work/corpus/kodak/index.json ] || [ ! -s .work/corpus/gallery/index.json ] || [ ! -s .work/corpus/misc/index.json ]; then
  "$python" benchmarks/native/corpus.py
fi
