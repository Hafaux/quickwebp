# QuickWebP for Python

Requires Python 3.10+. Download the [Python package](https://github.com/Hafaux/quickwebp/releases/tag/v0.6.1) for your system and run `python3 -m pip install` with the downloaded `.whl` file. The native codec is included. Use trusted still images.

To compile from source, run this from the repository root with a C11 compiler and CMake installed.

```sh
python3 -m pip install . -Ccmake.define.QUICKWEBP_FETCH_SIMDE=ON
```

The flag lets x86-64 builds fetch SIMDe. For an offline build, install the build dependencies and set `SIMDE_ROOT` instead.

```python
from quickwebp import Codec

rgba = bytes([42, 75, 120, 0, 7, 9, 3, 255])
with Codec() as codec:
    data = codec.encode(rgba, 2, 1, lossless=True)
    assert codec.decode(data) == (2, 1, rgba)
```

The default is lossy quality 75 with exact alpha. For photos, try `quality=85, effort=1`. Set `lossless=True` for exact RGBA. Reuse one codec per thread. `encode_into` and `decode_into` accept caller-owned buffers. Decoder limits exclude output and encoder workspace.
