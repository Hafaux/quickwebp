# QuickWebP for Python

Install from the repository root with Python 3.10+, CMake and a C11 compiler.

```sh
python3 -m pip install . -Ccmake.define.QUICKWEBP_FETCH_SIMDE=ON
```

For offline x86-64 builds, set `SIMDE_ROOT` and omit the fetch flag.

```python
import quickwebp as qw

rgba = bytes([42, 75, 120, 0, 7, 9, 3, 255])
data = qw.encode(rgba, 2, 1, lossless=True)
w, h, pixels = qw.decode(data)

frames = [(rgba, 80), (bytes(8), 120)]
clip = qw.encode_animation(frames, 2, 1, lossless=True, loop_count=3)
assert qw.decode_animation(clip).frames == frames
```

For a contiguous NumPy array of shape `(h, w, 4)` and dtype `uint8`, use `qw.encode(image)`.
To view decoded pixels as an array, use `np.frombuffer(pixels, np.uint8).reshape(h, w, 4)`.

Animation frames are pairs of packed RGBA and duration in milliseconds. The result also includes `width`, `height`, `loop_count` and `bgcolor`. Use `max_frames` and `max_total_pixels` to limit the result.

For photos, try `quality=85`. Effort defaults to 1. Use `lossless=True` for exact RGBA.
For repeated calls, reuse one `qw.Codec()` per thread. To reuse buffers, call `encode_into` and `decode_into`.
`qw.WebPError` is a `ValueError` with the native status in `code`.
If `encode_into` raises `OutputTooSmall`, the exception’s `required` attribute gives the size in bytes.
