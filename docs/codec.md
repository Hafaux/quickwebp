# QuickWebP codec

QuickWebP saves and opens **lossy and lossless still WebP** images on Apple Silicon Macs and x86-64 Windows. It builds on [WLL](https://github.com/NovelAI/wll/tree/62546cf5a09a7da8af0c5e1b62905c63e504851f) and [libwebp](https://github.com/webmproject/libwebp/tree/v1.6.0). Both lossless modes preserve all four channels, including the red, green and blue values of fully transparent pixels.

- **Fast** aims for the shortest time to save one image. Its output must match WLL Fast byte for byte.
- **Compact** spends more time looking for smaller representations. The file size depends on the image. Fast can sometimes produce a smaller file.
- **Lossy** compresses color using VP8 and preserves alpha exactly. It accepts an integer `quality` between 0 and 100. Higher values usually mean less visible error and larger files. Even at 100 the image can change, particularly around sharp, colorful edges. The default is 75.
- **Lossy-compact** (`mode="lossy-compact"`) uses the same 0–100 scale and default of 75. It spends more time choosing predictions and which details to keep. This usually makes files smaller than `lossy`. The decoded colors can differ between the presets. Both preserve alpha exactly.
- **Decode** recognizes VP8L and VP8 automatically, including WebP files with a separate alpha plane. It applies the in-loop filter signaled by VP8 and uses interpolated chroma upsampling for full-resolution RGBA.

The core Python codec takes tightly packed 8-bit RGBA with straight alpha, in row order. Animation, ICC color management, EXIF orientation and metadata round trips are outside its scope. The test suite concentrates on valid images. Use this experimental build with trusted inputs.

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
    for mode in ("lossy", "lossy-compact"):
        data = codec.encode(rgba, 16, 16, mode=mode, quality=85)
        w, h = codec.decode_into(data, pixels)
        assert (w, h) == (16, 16) and pixels[3::4] == rgba[3::4]
        print(mode, len(data), "bytes")
PY
```

Reuse one `Codec` per calling thread. It retains scratch storage between calls. The default `threads=0` chooses up to 16 tasks according to the image and operation. Use `Codec(threads=1)` to run serially or pass an integer up to 16 to cap parallel work. The older `pipeline=False` and `pipeline=True` settings correspond to one and two workers.

`encode` expects a `bytes` object of length `4 * width * height`. Each dimension must be between 1 and 16,384 for lossless, or 1 and 16,383 for lossy. It returns a complete WebP file as `bytes`. The default mode is `"fast"`. Only `mode="lossy"` and `mode="lossy-compact"` accept a quality setting. Both decode methods check a configurable `max_pixels` limit of 32,000,000 before writing any pixels.

- `codec.decode(data)` returns `(width, height, bytearray)`.
- `codec.decode_into(data, pixels)` writes into an existing `bytearray` and returns `(width, height)`. Allow exclusive access to that buffer until the call returns. Discard its contents if decoding fails.

[quickwebp.py](../quickwebp.py) loads the library produced by [build-native.sh](../build-native.sh). The implementation lives in [native/](../native/) and [lossy/](../lossy/). [bridge.c](../bridge.c) exposes the small C interface used by Python. The upstream terms and local changes are described in [LICENSE](../LICENSE) and [NOTICE](../NOTICE).

## C API

Include [wll.h](../native/wll.h) and link the codec library. The single-call functions allocate output. Release it with `wll_free`. For repeated operations, keep one encoder or decoder per thread. Check `wll_get_info` and apply an image size limit before allocating. The [C example](../tests/check_link.c) passes a WebP directly from the encoder to the compositor.

Use `wll_encode_lossy_rgba` for a single VP8 encode or `wll_encoder_encode_lossy` to reuse an encoder. Use `wll_encode_lossy_compact_rgba` or `wll_encoder_encode_lossy_compact` for the denser lossy mode. The stride counts bytes between rows, so a padded surface can be encoded directly. A lossy call leaves the encoder's lossless level unchanged. The existing decode functions accept both formats.

## How it works

The Fast encoder computes spatial differences in parallel strips, finds identical runs with vector comparisons, then counts and writes the symbols in parallel. It chooses strip boundaries where a greedy copy cannot cross the cut. Each worker writes to a precomputed bit offset. Partial bytes at strip boundaries are combined in order.

Compact can select a palette of up to 256 colors, repeated rows, fixed-width literals, or spatial prediction with local color transforms. It groups 8×8 tiles by the estimated cost of coding their residuals and compares the cost of using a color cache separately in each group. Its samples choose a coding strategy. The encoder still processes every pixel. Palette hits require a complete RGBA match, repeated rows are compared in full, and copies proposed by a hash must match exactly.

The lossless decoder combines short prefix codes into table lookups. Some streams allow independent workers to start reading at different bit offsets. A worker's result is used only when the verified prefix reaches exactly the same boundary. Copies and references to prior colors must resolve in stream order. When a worker cannot join or runs out of space, the decoder continues from the verified position. For suitable images a separate queue reconstructs completed rows while the compressed stream is still being read.

### Lossy color and exact alpha

The [fast lossy encoder](../lossy/encode.c) targets the decoded pixels of libwebp's fastest preset, method 0, at the same quality. The RGBA import uses the same gamma and transparency weighting as the normal libwebp conversion. Color uses 4:2:0 sampling. Each 2×2 group shares chroma, so choose a lossless mode when adjacent pixels must keep independent colors. The separate WebP alpha plane is stored raw or compressed with a reversible filter and lossless coding.

The [compact encoder](../lossy/dense.h) considers all four chroma predictors and prices the bit cost of keeping a final small coefficient. It uses its own loop filter strength. Below quality 85 it skips the initial texture analysis and can adjust the quantizer near [transparency edges](../lossy/coverage.h). At higher qualities it uses the full spatial analysis. Completely transparent blocks can reuse predicted colors. In partially visible blocks, the encoder extends nearby colors into clear areas before compression. These choices can affect colors near edges.

Workers compute prediction and quantization in rows, advancing only after the required neighboring blocks are ready. The encoder counts the actual symbols and uses those counts to choose probabilities. VP8 permits up to eight streams of coefficient data. A worker can write a pair of short streams by alternating between them. Large streams can use separate workers. Both schedules produce the same bytes. For large frames a bounded buffer stores symbols. If they do not fit, the encoder recomputes them in strips using the same prediction costs as the first pass.

For transparency, compact mode can try nearby row copies on smoothly shaded masks. It keeps the smaller result and preserves the alpha channel exactly.

The [VP8 format](https://www.rfc-editor.org/rfc/rfc6386#section-9.1) limits the first partition to less than 512 KiB. Large, detailed images at high quality can reach that limit. The encoder can omit probability updates and the skip map, switch to larger prediction blocks or restrict prediction to DC as needed to fit the header. Those last two choices can change reconstructed colors. The requested quality setting stays fixed. If a length in the coefficient partition index would overflow, QuickWebP retries with a single coefficient stream.

The [VP8 decoder](../lossy/decode.c) overlaps reading prediction modes and coefficients, rebuilding blocks, filtering and writing RGBA. A single coefficient stream still has to be read in sequence. Files with multiple streams can decode independent parts of several rows at once. The decoder also reads a compressed mask concurrently on suitable images. The [lossy benchmark](../workbench/vp8/README.md) measures these kinds of input separately.

The [Zerolang experiment](../workbench/zero/README.md) implements two pixel comparisons and a decoder step that reconstructs three rows at a time. It includes independent checks of the pixel math, native tests and measurements in the full codec. The main build uses C and vector intrinsics and builds without Zerolang.
