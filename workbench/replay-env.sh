# shellcheck shell=sh
# Run from the project directory.
. ./toolchain.sh
python=${PYTHON:-python3}
export QUICKWEBP_RESULTS="${QUICKWEBP_RESULTS:-.work/replay}"
dest=$QUICKWEBP_RESULTS
mkdir -p "$dest"
if [ ! -x "$python" ] && ! command -v "$python" >/dev/null 2>&1; then
  echo 'Set PYTHON to a Python 3.12 interpreter with Pillow installed.' >&2
  exit 1
fi
if [ ! -f .cache/stock.dylib ] || [ ! -f .cache/previous.dylib ] || [ ! -f .cache/tuned.dylib ] || [ ! -f workbench/challengers/target/release/libchallengers.dylib ]; then
  ./workbench/build.sh
fi
./workbench/prepare-misc.sh
if [ ! -s .work/corpus/kodak/index.json ] || [ ! -s .work/corpus/gallery/index.json ] || [ ! -s .work/corpus/misc/index.json ]; then
  "$python" workbench/corpus.py
fi
