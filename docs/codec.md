# QuickWebP codec

QuickWebP 0.5 saves and opens **lossy and lossless still WebP** images using its own VP8 and VP8L implementations. The C interface and storage cache retain their [WLL origins](origins.md). Both lossless presets preserve all four channels, including colors behind fully transparent pixels.

- **Fast** aims for low encoding latency. Encoded files can differ from WLL and previous versions of QuickWebP.
- **Compact** spends more time looking for smaller representations. The file size depends on the image. Fast can sometimes produce a smaller file.
- **Lossy** compresses color using VP8 and preserves alpha by default. It accepts an integer `quality` between 0 and 100. Higher values usually mean less visible error and larger files. Even at 100 the image can change, particularly around sharp, colorful edges. The default is 75.
- **Lossy-compact** (`mode="lossy-compact"`) uses the same 0–100 scale and default of 75. It spends more time choosing predictions and which details to keep. This usually makes files smaller than `lossy`. The decoded colors can differ between the presets. Both preserve alpha by default.
- **Decode** recognizes VP8L and VP8 automatically, including WebP files with a separate alpha plane. It applies the in-loop filter signaled by VP8 and uses interpolated chroma upsampling for full-resolution RGBA.

The core Python codec takes tightly packed 8-bit RGBA with straight alpha, in row order. Animation, ICC color management, EXIF orientation and metadata round trips are outside its scope. Use this experimental build with [trusted inputs](../SECURITY.md).

## Python API

Build this checkout with `python3 -m pip install .` or install its wheel and run outside the checkout. The previous release lacks the 0.5 options. From an Apple Silicon source checkout, build with `./build-native.sh` first.

```python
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
```

Reuse one `Codec` per calling thread. It retains scratch storage between calls. The default `threads=0` chooses up to 16 tasks according to the image and operation. Use `Codec(threads=1)` to run serially or pass an integer up to 16 to cap parallel work. The older `pipeline=False` and `pipeline=True` settings correspond to one and two workers.

`encode` expects a contiguous buffer of exactly `4 * width * height` bytes. Each dimension must be between 1 and 16,384 for lossless, or 1 and 16,383 for lossy. It returns a complete WebP file as `bytes`. The default mode is `"fast"`. Only `mode="lossy"` and `mode="lossy-compact"` accept a quality setting.

- `codec.decode(data)` returns `(width, height, bytearray)`.
- `codec.decode_into(data, pixels)` writes into existing storage and returns `(width, height)`. Allocate at least `4 * width * height` bytes. Extra space is left untouched. Discard the written region if decoding fails.

### Alpha mapping

`Codec.encode`, `Surface.to_webp` and `Atlas.export` accept one of two optional arguments in either lossy mode. Supply `alpha_levels` from 2 to 256 for evenly spaced values, or `alpha_lut` with exactly 256 bytes for a custom map. Entry `i` gives the new alpha for input value `i`. With neither argument, alpha is exact. The input buffer is never modified. The setting affects one Python call, including at quality 100.

```python
from quickwebp import Codec

rgba = bytes([230, 160, 30, 65]) * (64 * 64)
with Codec(threads=1) as encoder:
    mapped = encoder.encode(rgba, 64, 64, mode="lossy-compact", quality=90, alpha_levels=64)
    exact = encoder.encode(rgba, 64, 64, mode="lossy-compact", quality=90)
    assert encoder.decode(exact)[2][3::4] == rgba[3::4]
```

Mapping happens before chroma weighting and mask compression. Quantizing the alpha can change decoded RGB at edges as well as transparency. Measure the effect on small text, glows and outlines. Both lossless modes reject these options in Python.

### Using buffers directly

You can pass `bytes`, `bytearray`, a contiguous `memoryview` or a C-contiguous array of single-byte elements. The wrapper checks the layout and byte count. You are responsible for the pixel order and shape. A sliced array with gaps between rows needs packing first. C callers can specify a stride.

```python
from quickwebp import Codec, OutputTooSmall

rgba = bytearray([90, 50, 20, 0, 0, 8, 128, 255])
storage = bytearray(256)
output = bytearray(len(rgba) + 32)
with Codec(cache_limit=8 << 20) as codec:
    try:
        n = codec.encode_into(rgba, 2, 1, storage)
    except OutputTooSmall as exc:
        storage = bytearray(exc.required)
        n = codec.encode_into(rgba, 2, 1, storage)
    encoded = memoryview(storage)[:n]
    assert codec.decode_into(encoded, memoryview(output)[16:24]) == (2, 1)
    assert output[16:24] == rgba
```

The Python layer borrows `bytes` and writable buffers for the duration of a call. On CPython 3.11+ it also borrows read-only views. Other interpreters may copy read-only views. Keep the input unchanged and the output exclusive until the call returns. Input and output must be disjoint, including views into the same allocation.

`encode` returns an owned `bytes` copy. With `encode_into`, the native encoder writes the final file directly into a writable buffer and returns its length. It accepts all the same encoding options. A short buffer raises `OutputTooSmall` (a `BufferError`) before writing anything. Retrying repeats the encode, so keep a generous buffer for batches. Consume the returned span before reusing the buffer. `decode_into` also skips the allocation of a destination image.

### Resource limits

| Argument | Default | Scope |
| --- | ---: | --- |
| `decode(..., max_pixels=...)` or `decode_into(..., max_pixels=...)` | 32,000,000 | Pixels in a single decoded image |
| `Codec(max_input_bytes=...)` | 256 MiB | Compressed bytes per input |
| `Codec(max_workspace_bytes=...)` | 512 MiB | Active and cached decoder scratch storage, including VP8 reconstruction bands |
| `Codec(cache_limit=...)` | 256 MiB | Idle storage available for reuse, separately for the encoder and the decoder |

Limits are in bytes except for `max_pixels`. A cache limit of zero disables idle scratch caching. Limits do not cap total process memory. Count the input, output, encoder working memory, runtime, thread stacks and concurrent calls separately. See [the memory model](../SECURITY.md#input-and-memory-model).

## C API

Include [wll.h](../native/wll.h) and link the codec library. The single-call functions allocate output. Release it with `wll_free`. For repeated operations, keep one encoder or decoder per thread. Check `wll_get_info` and apply an image size limit before allocating. The [C example](../tests/check_link.c) passes a WebP directly from the encoder to the compositor.

The decoder accepts the same default pixel, compressed byte and workspace limits as Python. Configure them together with `wll_decoder_set_limits`. All three must be positive. `SIZE_MAX` disables the individual check. `wll_decoder_decode_alloc` checks the dimensions and configured limits before returning an allocated output. `wll_decoder_decode` writes to caller-owned storage. A resource limit returns `WLL_ERR_LIMIT`. Use the cache setters to configure reuse independently.

Use `wll_encode_lossy_rgba` for a single VP8 encode or `wll_encoder_encode_lossy` to reuse an encoder. Use `wll_encode_lossy_compact_rgba` or `wll_encoder_encode_lossy_compact` for the denser lossy mode. The stride counts bytes between rows, so a padded surface can be encoded directly. A lossy call leaves the encoder's lossless level unchanged. The existing decode functions accept both formats.

### Direct output and status codes

`wll_encoder_encode_to` takes a mode, a quality value and a `wll_reserve_fn`. When the file size is known it calls the function once on the calling thread. Return space for the requested bytes or return `NULL` to refuse the allocation. The destination must be disjoint from the input and remain valid until the encode returns. The caller owns that space. The callback must not reenter the encoder. On failure `*written` is zero. On success it equals the requested size. See [the C integration test](../tests/native/embedding.c) and the [safe Rust wrapper](../rust/encoder.rs) for examples.

Use `WLL_MODE_LOSSLESS` with quality zero and the encoder's current level, or `WLL_MODE_LOSSY` and `WLL_MODE_LOSSY_COMPACT` with quality 0–100. The callback removes the final allocation and copy into a foreign buffer. The encoder still needs working memory for prediction, transforms and compressed partitions.

`wll_encoder_set_alpha_lut` copies a 256-byte mapping. `wll_encoder_set_alpha_levels` selects 2–256 evenly spaced levels. Unlike Python's per-call arguments, the C and Rust setters apply to subsequent lossy calls. Reset them explicitly with a null table, 256 levels or Rust's `set_alpha_lut(None)`. Lossless calls always preserve all channels.

Use `wll_status_str(status)` for a static, human-readable description. The direct-output function distinguishes oversized dimensions (`WLL_ERR_DIMENSIONS`), VP8 partition overflow (`WLL_ERR_PARTITION`), refusal of the output allocation (`WLL_ERR_OUTPUT`) and failure to allocate scratch storage (`WLL_ERR_OUT_OF_MEMORY`). Older allocating calls retain `WLL_ERR_INVALID_ARG` for invalid dimensions. A disabled format returns `WLL_ERR_UNSUPPORTED`.

### Upgrading C applications

In 0.5, the encoded byte stream can change for every mode. Tests that pin compressor output should pin the implementation version as well. Check reconstructed pixels for interoperability. If you embed source, use [the CMake package](build.md#static-embedding) or [Rust crate](../rust/README.md) to select components. The single-call and reusable APIs remain available in the full build.

In 0.4, `wll_encode_rgba` and a newly created encoder use Fast. New encoders and decoders, including single-call functions, select workers automatically. This can change encoded size and CPU use. Every lossless preset preserves the original pixels. Python already used Fast with automatic scheduling.

To retain the 0.3 C settings, use reusable handles and check the return codes.

```c
wll_status configure_as_03(wll_encoder* encoder, wll_decoder* decoder) {
  wll_status status = wll_encoder_set_level(encoder, WLL_LEVEL_HIGH);
  if (status == WLL_OK) status = wll_encoder_set_threads(encoder, 1);
  if (status == WLL_OK) status = wll_decoder_set_threads(decoder, 1);
  return status;
}
```

`WLL_LEVEL_DEFAULT` still has its original numeric value 1 and selects the same high-effort algorithm as `WLL_LEVEL_HIGH`. Use `WLL_LEVEL_FAST` for the current initial setting, or `WLL_LEVEL_COMPACT` for the alternative lossless size and speed tradeoff. Applications that previously accepted large trusted images should also review the new decoder limits.

## How it works

The [VP8L encoder](../vp8l/write.c) computes residuals in strips. Workers count symbols and write assigned bit ranges. Compact adds [predictor and cache selection](../vp8l/write_compact.h), a [palette path](../vp8l/write_palette.h) and checks for exact repeating row groups within the legal backward-reference window. The [reader](../vp8l/read.c) reconstructs the original values and can decode independent sections in parallel. When optional parallel state would exceed the workspace budget it retries without that state.

### Lossy color and exact alpha

The [fast encoder](../vp8/write.c) targets the decoded pixels of libwebp method 0 at the same quality. The [converter](../vp8/convert.c) weights colors by alpha and shares chroma across each 2×2 group. Choose lossless when sharp neighboring colors must remain independent. [Mask storage](../vp8/opacity.c) chooses raw or reversibly compressed samples after any requested mapping.

[Compact mode](../vp8/write_compact.h) compares prediction error and estimated bit cost, then trims coefficients. At lower qualities it can skip full texture analysis. [Transparency handling](../vp8/coverage.h) fills hidden areas to limit color bleeding around cutouts.

The [writer](../vp8/write.c) processes rows when the bordering predictions they need are ready. Each block contributes coefficient symbols and counts. The resulting probabilities feed up to eight independent coefficient streams. The [first VP8 partition](https://www.rfc-editor.org/rfc/rfc6386#section-9.1) must fit in 19 bits. If necessary the writer retries with larger prediction blocks and finally a uniform mode. These choices can change reconstructed colors even when the requested quality stays fixed. Oversized coefficient partitions can trigger a retry with a single stream.

The [VP8 decoder](../vp8/read.c) processes bands of rows, coordinating entropy decoding, reconstruction, filtering and [RGBA conversion](../vp8/read_rgba.c). The [public adapter](../native/api.c) decodes a separate ALPH plane and merges it after color reconstruction. The [benchmark guide](../workbench/vp8/README.md) distinguishes single-stream and multi-stream inputs.
