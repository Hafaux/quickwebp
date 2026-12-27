# QuickWebP for Python

With Python 3.10+, a C11 compiler and CMake installed, run this from the repository root.

```sh
python3 -m pip install . -Ccmake.define.QUICKWEBP_FETCH_SIMDE=ON
```

The flag lets x86-64 builds fetch SIMDe. For an offline build, install the build dependencies and set `SIMDE_ROOT` instead.

Use trusted still images.

```python
from quickwebp import Codec

rgba = bytes([42, 75, 120, 0, 7, 9, 3, 255])
with Codec() as codec:
    data = codec.encode(rgba, 2, 1, lossless=True)
    assert codec.decode(data) == (2, 1, rgba)
```

The default is lossy quality 75 with exact alpha. For photos, try `quality=85, effort=1`. Set `lossless=True` for exact RGBA. Reuse one codec per thread. `encode_into` and `decode_into` accept caller-owned buffers. Decoder limits exclude output and encoder workspace.
