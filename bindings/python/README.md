# QuickWebP for Python

Install from the repository root with Python 3.10+, CMake and a C11 compiler.

```sh
python3 -m pip install . -Ccmake.define.QUICKWEBP_FETCH_SIMDE=ON
```

For offline x86-64 builds, set `SIMDE_ROOT` and omit the fetch flag.

```python
from quickwebp import Codec

rgba = bytes([42, 75, 120, 0, 7, 9, 3, 255])
with Codec() as codec:
    data = codec.encode(rgba, 2, 1, lossless=True)
    assert codec.decode(data) == (2, 1, rgba)
```

For photos, try `quality=85, effort=1`. Use `lossless=True` for exact RGBA.
Reuse one codec per thread. To reuse buffers, call `encode_into` and `decode_into`.
If `encode_into` raises `OutputTooSmall`, the exception’s `required` attribute gives the size in bytes.
