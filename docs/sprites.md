# QuickSprites

Pack straight RGBA8 pixels or WebP bytes into a sheet. With the [Python package](../bindings/python/README.md) installed, run `python3 examples/sprites/demo.py` and open `sprite-example/index.html` to inspect the [rotated frames](../examples/sprites/index.html).

## Make a sheet

```python
from pathlib import Path
from quicksprites import Atlas, Surface, pack

coin = Surface(30, 30).clear((246, 180, 51, 255))
spark = Surface(9, 41).clear((117, 230, 246, 150))
sprites = {"coin": coin, "spark": spark}
atlas = pack(sprites, max_size=(2048, 2048), allow_rotate=True,
             padding=1, extrude=1)
webp, frame_map = atlas.export(mode="compact")
Path("sheet.webp").write_bytes(webp)
Path("sheet.json").write_bytes(frame_map)

loaded = Atlas.from_metadata(webp, frame_map)
assert loaded.extract("spark").rgba() == spark.rgba()
screen = Surface(128, 128)
loaded.draw(screen, "spark", 10, 4, rotate=27.5, filter="bilinear")
loaded.draw_many(screen, [("spark", 10, 52, 90), ("coin", 53, 16)])
```

- `rect` is `[x, y, width, height]` from the top left, excluding gutters. `rotated` indicates clockwise storage. `draw` and `extract` undo that rotation.
- `extrude` duplicates edge pixels to limit sampling bleed. `padding` adds space between frames.
- `trim=True` removes transparent margins, including hidden colors. Leave trimming off for exact RGBA round trips.
- `atlas.export(mode="lossy-compact", quality=85)` trades color detail for size. See [alpha mapping](codec.md#alpha-mapping) for optional transparency quantization.

## Reuse a layout

When only a few frames change, patch the same sheet in place. Repack if dimensions or trimmed bounds change.

```python
from quicksprites import arrange

layout = arrange(sprites, padding=1, extrude=1)
refresh = layout.bind(Surface(*layout.size))
sheet = refresh()
coin.clear((41, 234, 177, 255))
layout.patch(sheet, {"coin": coin})
```

## Draw layers

```python
from quicksprites import Batch, Surface

target = Surface(96, 64)
batch = Batch(96, 64)
batch.blit(coin, 3, 5)
batch.blit(spark, 9, 7, rotate=17, opacity=190, filter="bilinear", blend="over")
paint = batch.bind(target, clear=(0, 0, 0, 0))
paint()
coin.clear((32, 179, 219, 255))
paint()
```

Use `blend="over"` to composite translucent layers in order. `blend="copy"` replaces all four channels, including transparent corners of a rotated rectangle. Right-angle turns without scaling preserve every pixel. Choose `nearest` for pixel art and `bilinear` for smooth resizing or rotation.

## Memory and threading

`Surface(width, height, buffer, stride=...)` borrows storage. A view shares that storage, so writing to `image.view((x, y, w, h))` changes its parent. `rgba()` returns a packed copy. `to_webp_into(storage)` writes into a reusable buffer and returns the byte count.

Use one `Batch` per calling thread. Keep sources stable and targets exclusive during rendering. A bound draw list reuses its geometry and reads current source pixels each time.

In C, include [quicksprites.h](../include/quickwebp/quicksprites.h) and link `QuickWebP::quicksprites`. Pass `NULL` for the codec when all sources are raw. To decode WebP layers, link the codec too and pass `QS_WEBP_API` as shown in [check_link.c](../tests/check_link.c).
