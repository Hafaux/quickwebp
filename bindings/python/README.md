# QuickWebP for Python

Install from the repository root with Python 3.10+ and a C11 compiler.

```sh
python3 -m pip install . -Ccmake.define.QUICKWEBP_FETCH_SIMDE=ON
```

The flag lets x86-64 builds fetch SIMDe. For an offline build, install the build dependencies and set `SIMDE_ROOT` instead. A prebuilt wheel includes both native libraries and needs no other Python packages.

```python
from quickwebp import Codec

rgba = bytes([42, 75, 120, 0, 7, 9, 3, 255])
with Codec() as codec:
    data = codec.encode(rgba, 2, 1)
    assert codec.decode(data) == (2, 1, rgba)
```

Use `fast` or `compact` for exact RGBA. For photos use `mode="lossy-compact", quality=85`. Reuse one codec per thread. `encode_into` and `decode_into` accept caller-owned buffers.

The wheel also provides `quicksprites` for sprite sheets and ordered composition. Use trusted still images.
