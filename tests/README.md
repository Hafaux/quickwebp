# Local checks

## Quick check for lossy changes

After changing the VP8 codec on Apple Silicon, rebuild just the codec with `./build-native.sh`. From the project root or an extracted Mac release, run the focused checks for color, transparency, worker consistency and output bounds.

```sh
python3 - <<'PY'
import sys
sys.path.insert(0, "tests")
from check_codec import lossy, quickwebp

outputs = []
for workers in (0, 1, 2, 4, 8):
    with quickwebp.Codec(threads=workers) as codec:
        outputs.append(lossy(codec))
assert all(data == outputs[0] for data in outputs)
print("Lossy files and decoded pixels matched across all five settings.")
PY
```

## Full local suite

Run these commands from the project root on Apple Silicon. The first command builds both native libraries and needs Apple command line tools and Python 3.10 or later. It does not fetch packages or images.

```sh
PYTHON=python3 ./tests/run.sh
```

- [check_link.c](check_link.c) links a standalone C application with both libraries and checks a rotated WebP, including hidden colors.
- [check_codec.py](check_codec.py) exercises all three encoding modes, parallel calls, thread ownership, output padding and reuse across five worker settings.
- [The gradient mask test](native/gradient.c) compares the SIMD decoder with a scalar reference on 56,320 masks. The Python checks also build raw and compressed gradient masks inside complete WebP files.
- [The sprite checks](../sprites/check.py) compare native operations with independent pixel calculations, including every alpha pair. Pass `--short` to shorten the suite. Pass `--require-accelerator` to require the optional CPython extension and test both it and the fallback.
- [The demo](../sprites/demo.py) builds an atlas, writes it to `.work/example` and verifies all 12 extracted frames.

## Native checks

```sh
./tests/sanitize.sh
./tests/sanitize-vp8.sh --large
./tests/sanitize-sprites.sh
```

These scripts compile local test executables under `.work`. They run AddressSanitizer and UndefinedBehaviorSanitizer together and ThreadSanitizer separately. The [native tests](native/) cover vector masks, boundaries, thread configurations, ordered blending, rotations and filtering. The codec script also reads external reference streams if the [comparison build and fixtures](../docs/benchmarks.md#reproduce-the-checks) are present. Set `PYTHON` to the same interpreter used to prepare them.

The [VP8 tests](native/lossy.c) use a separately linked stock decoder and encoder. They check exact alpha, default and custom filtering, odd strides, worker counts, still streams with one to eight coefficient partitions and concurrent callers. They also force the image rows to wrap in the decoder's temporary buffer with the filter active. Extra mask cases exercise worker changes and an almost opaque source with one non-opaque pixel. The optional `--large` cases force the bounded working area to fill. [The loop filter test](native/filter.c) compares 262,144 filtered blocks with the independent decoder. [The partition tests](native/limits.c) exercise each fallback using reduced size limits. They also compare all ten intra4 predictors and 124,672 flat and near-flat macroblocks against full reconstruction, across all 128 quantizer indices. The [boolean writer](native/boolean.c), [coefficient reader](native/coefficients.c), [RGBA import](native/import_vp8.c) and [color output](native/rgba_vp8.c) also have direct checks in the offline suite.

## Comparisons

The [development run](../workbench/run.sh) adds [randomized dimensions](check_boundaries.py), [Python and Pillow interchange](check_api.py), independent compressed inputs, transform orders and tests with optimization paths disabled. It needs the comparison dependencies and runs benchmarks as well.

For Windows, see [the package checks](../workbench/windows/README.md#start-here).
