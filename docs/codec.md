# Encoding and decoding

Use straight RGBA8 in row order. Lossless (`fast` or `compact`) preserves all four channels, including colors behind zero alpha. Lossy (`lossy` or `lossy-compact`) uses 4:2:0 color and preserves alpha by default. Quality ranges from 0 to 100 and defaults to 75. Even 100 can change RGB.

Keep one codec per calling thread. Set `threads=1` if your application already distributes images across workers. The default `threads=0` chooses up to 16 tasks per call.

## Python API

```python
from quickwebp import Codec

rgba = bytes(range(256)) * 4
with Codec(threads=1) as codec:
    data = codec.encode(rgba, 16, 16, mode="compact")
    w, h, pixels = codec.decode(data)
    assert (w, h, pixels) == (16, 16, rgba)
    photo = codec.encode(rgba, w, h, mode="lossy", quality=85)
    assert codec.decode_into(photo, pixels) == (w, h)
    assert pixels[3::4] == rgba[3::4]
```

`encode` takes exactly `4 * width * height` contiguous bytes and returns a WebP as `bytes`. `decode` returns the width, height and a `bytearray`. Maximum dimensions are 16,384 per side for lossless and 16,383 for lossy.

### Using buffers directly

```python
from quickwebp import Codec, OutputTooSmall

rgba = bytes([90, 50, 20, 0, 0, 8, 128, 255])
storage = bytearray(256)
output = bytearray(len(rgba))
with Codec() as codec:
    try:
        n = codec.encode_into(rgba, 2, 1, storage)
    except OutputTooSmall as exc:
        storage = bytearray(exc.required)
        n = codec.encode_into(rgba, 2, 1, storage)
    codec.decode_into(memoryview(storage)[:n], output)
    assert output == rgba
```

`encode_into` writes the finished file directly into your buffer. A short buffer stays untouched. Reserve a reusable buffer for repeated saves, since retrying performs the encode again. For `decode_into`, reserve at least four bytes per pixel and discard the output if decoding fails.

Keep input and output separate, hold the input unchanged and give the codec exclusive access to the output until the call returns. Read-only views may need a copy on interpreters other than CPython 3.11+.

### Alpha mapping

In either lossy mode, pass `alpha_levels=64` to round alpha to 64 evenly spaced values, or `alpha_lut=table` for a 256-byte mapping. Allowed level counts are 2–256. The mapping applies to one Python call and leaves the input unchanged. It can also change edge colors because alpha affects chroma sampling.

## C API

Include [wll.h](../include/quickwebp/wll.h) and link `QuickWebP::quickwebp`. Strides are in bytes. Check `wll_status_str(status)` on failure. Free library-allocated output with `wll_free`. The [C example](../tests/check_link.c) checks lossless RGBA and exact alpha in both lossy modes.

- For repeated calls, use `wll_encoder_new` and `wll_decoder_new` and release both contexts when finished.
- `wll_encoder_encode_to` calls your reserve callback once the final size is known. Return writable storage or `NULL` to decline. Keep it valid through the call and avoid reentering the encoder. See [embedding.c](../tests/native/embedding.c).
- `wll_encoder_set_alpha_lut` copies the table. The setting persists on the encoder. Pass `NULL` or set 256 levels to restore exact alpha.

## Resource limits

The default decoder allows 32 million pixels, 256 MiB of compressed input and 512 MiB of workspace. Configure `wll_decoder_set_limits` in C, or `max_pixels` per decode and `max_input_bytes` and `max_workspace_bytes` on the Python codec. `cache_limit=0` disables idle buffer retention. See [memory and input limits](../SECURITY.md#input-and-memory-model).
