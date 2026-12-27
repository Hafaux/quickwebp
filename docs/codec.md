# C API

Link `WebP::webp` or `-lwebp`. Pass straight RGBA pixels with a row stride in bytes. Use `WebPEncodeLosslessRGBA` for exact RGBA, including color under transparent pixels. Quality 100 still uses lossy compression.

```c
#include <webp/encode.h>
#include <webp/decode.h>

uint8_t *file = NULL;
size_t size = WebPEncodeRGBA(rgba, width, height, stride, 85, &file);
if (size) {
    int w, h;
    uint8_t *pixels = WebPDecodeRGBA(file, size, &w, &h);
    if (pixels) {
        /* Use w × h RGBA pixels. */
        WebPFree(pixels);
    }
    WebPFree(file);
}
```

## Reusable contexts

Include [`<webp/quickwebp.h>`](../include/webp/quickwebp.h) for thread control, reusable buffers and [decoder limits](../SECURITY.md#input-and-memory-model). Standard `WebP*` functions bypass these limits.

- Use one encoder or decoder per concurrent caller. Set threads to 1 if you already process images in parallel. On macOS, use `spawn` for worker processes. After `fork()`, the codec runs single-threaded.
- Use `qw_decoder_decode_alloc` for automatic allocation. For your own buffer, call `qw_decoder_check` first and discard the output if decoding fails.
- Use `qw_encoder_encode_to` to write directly into [your own storage](../tests/native/embedding.c). Release buffers allocated by QuickWebP context functions with `qw_free`.

## libwebp compatibility

Existing applications can use the libwebp 1.6 codec headers. Keep the original mux and demux libraries paired with the original libwebp. QuickWebP supports still images only.

- For lossless `WebPEncode`, set `config.exact = 1` to preserve RGB under fully transparent pixels.
- Methods 0–1 select effort 0 and methods 2–6 select effort 1. Lossless encoding switches to effort 2 at method 5, or at method 2 if quality is at least 90.
- Set `pass` above 1 to target a size or PSNR. QuickWebP ignores `image_hint` and `use_delta_palette`. Only `partition_limit = 100` has an effect.
- Resizing, dithering and damaged files can produce different results. The CLI, bindings and context API check container sizes more strictly than the standard C API.
