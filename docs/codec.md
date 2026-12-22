# QuickWebP codec

QuickWebP saves and opens **lossless still WebP** images on Apple Silicon Macs and x86-64 Windows. It is an experimental fork of [WLL](https://github.com/NovelAI/wll/tree/62546cf5a09a7da8af0c5e1b62905c63e504851f). It preserves all four channels, including the red, green and blue values of fully transparent pixels.

- **Fast** aims for the shortest time to save one image. Its output must match WLL Fast byte for byte.
- **Compact** spends more time looking for smaller representations. The file size depends on the image. Fast can sometimes produce a smaller file.
- **Decode** reads lossless WebP streams from QuickWebP and other encoders. Both modes use the same decoder.

The core Python codec takes tightly packed 8-bit RGBA with straight alpha, in row order. Lossy VP8, animation, color conversion and metadata round trips are outside its scope. The test suite concentrates on valid images. Treat this as a local evaluation build.

## Python API

Run these commands from the repository root on Apple Silicon. On Windows x64, run the Python code in an extracted [Windows package](../workbench/windows/README.md).

```sh
./build-native.sh
python3 - <<'PY'
from quickwebp import Codec

rgba = bytes(range(256)) * 4
with Codec() as codec:
    for mode in ("fast", "compact"):
        data = codec.encode(rgba, 16, 16, mode=mode)
        w, h, pixels = codec.decode(data)
        assert (w, h, pixels) == (16, 16, rgba)
        print(mode, len(data), "bytes")
PY
```

Reuse one `Codec` per calling thread. It retains scratch storage between calls. The default `threads=0` chooses up to 16 tasks according to the image and operation. Use `Codec(threads=1)` to run serially or pass an integer up to 16 to cap parallel work. The older `pipeline=False` and `pipeline=True` settings correspond to one and two workers.

`encode` expects a `bytes` object of length `4 * width * height` and dimensions between 1 and 16,384. It returns a complete WebP file as `bytes`. The default mode is `"fast"`. Both decode methods check a configurable `max_pixels` limit of 32,000,000 before writing any pixels.

- `codec.decode(data)` returns `(width, height, bytearray)`.
- `codec.decode_into(data, pixels)` writes into an existing `bytearray` and returns `(width, height)`. Allow exclusive access to that buffer until the call returns. Discard its contents if decoding fails.

[quickwebp.py](../quickwebp.py) loads the library produced by [build-native.sh](../build-native.sh). The implementation lives in [native/](../native/). [bridge.c](../bridge.c) exposes the small C interface used by Python. The upstream terms and local changes are described in [LICENSE](../LICENSE) and [NOTICE](../NOTICE).

## C API

Include [wll.h](../native/wll.h) and link the codec library. The single-call functions allocate output. Release it with `wll_free`. For repeated operations, keep one encoder or decoder per thread. Check `wll_get_info` and apply an image size limit before allocating. The [C example](../tests/check_link.c) passes a WebP directly from the encoder to the compositor.

## How it works

The Fast encoder computes spatial differences in parallel strips, finds identical runs with vector comparisons, then counts and writes the symbols in parallel. It chooses strip boundaries where a greedy copy cannot cross the cut. Each worker writes to a precomputed bit offset. Partial bytes at strip boundaries are combined in order.

Compact can select a palette of up to 256 colors, repeated rows, fixed-width literals, or spatial prediction with local color transforms. It groups 8×8 tiles by the estimated cost of coding their residuals and compares the cost of using a color cache separately in each group. Its samples choose a coding strategy. The encoder still processes every pixel. Palette hits require a complete RGBA match, repeated rows are compared in full, and copies proposed by a hash must match exactly.

The decoder combines short prefix codes into table lookups. Some streams allow independent workers to start reading at different bit offsets. A worker's result is used only when the verified prefix reaches exactly the same boundary. Copies and references to prior colors must resolve in stream order. When a worker cannot join or runs out of space, the decoder continues from the verified position. For suitable images a separate queue reconstructs completed rows while the compressed stream is still being read.

The [Zerolang experiment](../workbench/zero/README.md) implements two pixel comparisons and a decoder step that reconstructs three rows at a time. It includes independent checks of the pixel math, native tests and measurements in the full codec. The main build uses C and vector intrinsics and builds without Zerolang.
