# QuickWebP for Python

This package includes the QuickWebP still-image codec and QuickSprites for
in-memory RGBA compositing. The wheels contain the native libraries and have
no third-party Python runtime dependencies. Use trusted still images.

```python
from quickwebp import Codec

rgba = bytearray([42, 75, 120, 0, 7, 9, 3, 255])
with Codec() as codec:
    data = codec.encode(rgba, 2, 1)
    assert codec.decode(data) == (2, 1, rgba)
```

The lossless modes `fast` and `compact` preserve every byte, including RGB
under zero alpha. The `lossy` and `lossy-compact` modes use VP8 for color and
preserve alpha. Use a separate `Codec` per calling thread.

The command-line program and C headers ship separately in the native downloads.
For source builds, see the [build guide](https://github.com/Hafaux/quickwebp/blob/main/docs/build.md).
