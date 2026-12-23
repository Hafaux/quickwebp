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
preserve alpha by default. For those modes, pass `alpha_levels=64` to round
alpha to 64 evenly spaced values or `alpha_lut=table` to supply a 256-byte
mapping. Each option applies to one call and leaves the input untouched.
Use a separate `Codec` per calling thread.

For repeated saves into a writable buffer, use
`n = codec.encode_into(rgba, width, height, output)`. The first `n` bytes
hold the file. If the buffer is too small, `quickwebp.OutputTooSmall` gives
the required size in `exc.required` and leaves the buffer untouched.

The wheel includes QuickWebP's VP8 and VP8L implementations. Neither codec
needs a system libwebp installation.

The command-line program and C headers ship separately in the native downloads.
For source builds, see the [build guide](https://github.com/Hafaux/quickwebp/blob/main/docs/build.md).
