# Local checks

Run these commands from the project root on Apple Silicon. The first command builds both native libraries and needs Apple command line tools and Python 3.10 or later. It does not fetch packages or images.

```sh
PYTHON=python3 ./tests/run.sh
```

- [check_link.c](check_link.c) links a standalone C application with both libraries and checks a rotated WebP, including hidden colors.
- [check_codec.py](check_codec.py) exercises both encoders, parallel calls, thread ownership, output padding and reuse across five worker settings.
- [The sprite checks](../sprites/check.py) compare native operations with independent pixel calculations, including every alpha pair. Pass `--short` to shorten the suite. Pass `--require-accelerator` to require the optional CPython extension and test both it and the fallback.
- [The demo](../sprites/demo.py) builds an atlas, writes it to `.work/example` and verifies all 12 extracted frames.

## Native checks

```sh
./tests/sanitize.sh
./tests/sanitize-sprites.sh
```

These scripts compile local test executables under `.work`. They run AddressSanitizer and UndefinedBehaviorSanitizer together and ThreadSanitizer separately. The [native tests](native/) cover vector masks, boundaries, thread configurations, ordered blending, rotations and filtering. The codec script also reads external reference streams if the [comparison build and fixtures](../docs/benchmarks.md#reproduce-the-checks) are present. Set `PYTHON` to the same interpreter used to prepare them.

## Comparisons

The [development run](../workbench/run.sh) adds [randomized dimensions](check_boundaries.py), [Python and Pillow interchange](check_api.py), independent compressed inputs, transform orders and tests with optimization paths disabled. It needs the comparison dependencies and runs benchmarks as well.

For Windows, see [the package checks](../workbench/windows/README.md#start-here).
