# Encoding and decoding

The CLI, language bindings and QuickWebP contexts use straight RGBA8 in row order. By default, the encoder uses lossy 4:2:0 color at quality 75 and preserves alpha. Quality ranges from 0 to 100. Set `lossless` to preserve all four channels, including colors behind zero alpha. Lossless ignores quality. Effort 0 is fastest, 1 spends more time compressing and 2 enables additional lossless search.

At effort 0, lossless encoding looks for few colors, smooth areas and patterns that repeat over the whole image, and otherwise predicts from the neighboring pixels. Use effort 1 for drawings and text, whose files can be half as large.

For these APIs, keep one codec per calling thread. Set `threads=1` if your application already distributes images across workers. The default `threads=0` chooses up to 16 tasks per call.

On macOS, a child that inherits QuickWebP through `fork()` runs codec work on the calling thread. Use a fresh process such as Python’s `spawn` start method for parallel encoding within each child.

## Python API

```python
from quickwebp import Codec

rgba = bytes(range(256)) * 4
with Codec(threads=1) as codec:
    data = codec.encode(rgba, 16, 16, lossless=True, effort=1)
    w, h, pixels = codec.decode(data)
    assert (w, h, pixels) == (16, 16, rgba)
    photo = codec.encode(rgba, w, h, quality=85)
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
        n = codec.encode_into(rgba, 2, 1, storage, lossless=True)
    except OutputTooSmall as exc:
        storage = bytearray(exc.required)
        n = codec.encode_into(rgba, 2, 1, storage, lossless=True)
    codec.decode_into(memoryview(storage)[:n], output)
    assert output == rgba
```

`encode_into` writes the finished file directly into your buffer. A short buffer stays untouched. Reserve a reusable buffer for repeated saves, since retrying performs the encode again. For `decode_into`, reserve at least four bytes per pixel and discard the output if decoding fails.

Keep input and output separate, hold the input unchanged and give the codec exclusive access to the output until the call returns. Read-only views may need a copy on interpreters other than CPython 3.11+.

### Alpha mapping

For lossy WebP, pass `alpha_levels=64` to round alpha to 64 evenly spaced values, or `alpha_lut=table` for a 256-byte mapping. Allowed level counts are 2–256. The mapping applies to one Python call and leaves the input unchanged. It can also change edge colors because alpha affects chroma sampling.

## C API

Link `WebP::webp`. The simple encoders use one worker and effort 1. Strides are in bytes. Use `WebPEncodeLosslessRGBA` for exact RGBA. For advanced settings use `WebPConfig`, `WebPPicture` and `WebPEncode`. See [method mapping and differences](libwebp.md).

```c
#include <webp/encode.h>
#include <webp/decode.h>

uint8_t *file = NULL;
size_t size = WebPEncodeRGBA(rgba, width, height, stride, 85, &file);
if (size) {
    int w, h;
    uint8_t *pixels = WebPDecodeRGBA(file, size, &w, &h);
    if (pixels) {
        /* Use w × h straight RGBA pixels. */
        WebPFree(pixels);
    }
    WebPFree(file);
}
```

### Context extensions

Include [`<webp/quickwebp.h>`](../include/webp/quickwebp.h) for reusable workspaces, effort 0, explicit worker counts and memory limits. Check `qw_status_str(status)` on failure and free allocated results with `qw_free`.

- Call `qw_decoder_check` before allocating the output buffer. It checks the input size and pixel count against the decoder limits. If the dimensions are unusually large for the compressed size, it also checks the codec headers. Decoding can still fail.
- For repeated calls, use `qw_encoder_new` and `qw_decoder_new` and release both contexts when finished.
- `qw_encoder_encode_to` calls your reserve callback once the final size is known. Return writable storage or `NULL` to decline. Keep it valid through the call and avoid reentering the encoder. See [embedding.c](../tests/native/embedding.c).
- `qw_encoder_set_alpha_lut` copies the table. The setting persists on the encoder. Pass `NULL` or set 256 levels to restore exact alpha.

## Resource limits

The standard WebP functions have no QuickWebP context limits. The context decoder defaults to 32 million pixels, 256 MiB of compressed input and 512 MiB of workspace. Configure `qw_decoder_set_limits` in C, or `max_pixels` per decode and `max_input_bytes` and `max_workspace_bytes` on the Python codec. `cache_limit=0` disables idle buffer retention. See [memory and input limits](../SECURITY.md#input-and-memory-model).
