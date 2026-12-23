#!/bin/sh
set -eu
cd "$(dirname "$0")/../.."
mkdir -p .holdout
for f in astronaut block brick bw_text camera cell checker_bilevel chelsea chessboard_GRAY chessboard_RGB clock_motion coffee coins color foo3x5x4indexed grass gravel green_palette horse ihc logo microaneurysms moon motorcycle_left motorcycle_right page palette_color palette_gray phantom text; do
  if [ ! -s ".holdout/$f.png" ]; then
    curl -fsSL --retry 3 "https://raw.githubusercontent.com/scikit-image/scikit-image/v0.25.2/skimage/data/$f.png" -o ".holdout/$f.png"
  fi
done
project_root=$(pwd)
(cd .holdout && shasum -a 256 -c "$project_root/benchmarks/native/pins/misc.sha256")
