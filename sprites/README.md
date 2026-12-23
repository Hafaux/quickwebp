# QuickSprites

Build a game texture from straight RGBA8 pixels or lossy and lossless still WebPs. You can let the packer choose frame positions, supply your own drawing order, or reuse a compiled layout. Pixel operations run on the CPU. The Python module requires Python 3.10 or later and uses the standard library.

The QuickWebP wheel includes both Python modules and the native libraries. For an Apple Silicon source build, run these commands from the QuickWebP source tree.

```sh
./build-native.sh
PYTHON=python3 ./build-sprites.sh
python3 sprites/check.py
python3 sprites/demo.py --out sprite-example
```

On Windows x64 extract the full archive and run `python check_sprites.py --short`. Place both Python modules and the adjacent libraries on the import path. The native compositor builds and runs independently for raw RGBA. Reading or writing WebP additionally needs QuickWebP.

The Mac build targets the local CPU. On Arm processors with the Scalable Matrix Extension, large copies can move a whole vector at once and quarter turns can load rows and write columns of a tile. The input and output buffers may have different row spacing. Other targets use smaller vector shuffles. The native checks build both versions on a supported Mac. Use `-DQS_NO_SME` when compiling the renderer to force the portable path.

With CPython headers available, the build also creates a small [limited API](https://docs.python.org/3/c-api/stable.html) extension for collecting draw lists, mapping source buffers, replaying commands and writing frame maps. The wrapper falls back to Python when the extension is absent or Python is free-threaded. Both paths use the same native renderer. If a second build is already loaded, the wrapper checks which library owns the plan before enabling the shortcut. Pass `--require-accelerator` to the checks to require the extension.

Open the [interactive example](example.html) locally to compare twelve packed items with their recovered frames. Choose a sprite on either side to see its storage position and the corresponding draw call. Both images are embedded in the page.

The demo generates these twelve original pickups. It writes `pickups.webp`, `pickups.json` and `upright.webp`. The last file shows the recovered frames after a save and reload. The demo checks the pixels in each frame including RGB under zero alpha.

In the 0.5 source build, `Surface.to_webp` and `Atlas.export` accept the same [optional alpha mapping](../docs/codec.md#alpha-mapping) as the codec. For example, `atlas.export(mode="lossy-compact", quality=90, alpha_levels=64)` maps alpha on this export only. Omit the option for exact alpha.

## Make a sheet

```python
from pathlib import Path
from quicksprites import Surface, pack

coin = Surface(30, 30).clear((246, 180, 51, 255))
spark = Surface(9, 41).clear((117, 230, 246, 150))
sprites = {"coin": coin, "spark": spark}
# You can also add a lossy or lossless still WebP directly.
# sprites["star"] = Path("star.webp").read_bytes()
atlas = pack(sprites, max_size=(2048, 2048), allow_rotate=True,
             padding=1, extrude=1, trim=False)
webp, frame_map = atlas.export(mode="compact")
Path("sheet.webp").write_bytes(webp)
Path("sheet.json").write_bytes(frame_map)
assert atlas.extract("spark").rgba() == spark.rgba()
```

`atlas.export()` returns two byte strings. Use `atlas.metadata_json()` for the JSON bytes alone or `atlas.metadata()` for a Python dictionary. All three keep the original sprite names.

Each `rect` is `[x, y, width, height]` in sheet pixels from the top left. It excludes the gutter. A true `rotated` means the stored pixels turned 90° clockwise. Turn them 90° counterclockwise to restore the frame. `source_rect` places the restored pixels within `original_size`. Packing another frame may change the layout. Input order breaks ties.

- `padding` reserves blank pixels on **each** side. `extrude` repeats edge pixels into a border inside that space, counted separately. A padding of one and extrusion of one use two pixels per side. These borders help prevent adjacent sprites from bleeding together during texture filtering.
- `trim=False` retains all four channels, including colors behind zero alpha. `trim=True` removes transparent margins and discards any hidden colors outside the visible rectangle. Entirely invisible frames then use a blank 1×1 placeholder and an empty source rectangle.
- `power_of_two=True` rounds both output dimensions up to powers of two within `max_size`. The single-page packer is deterministic. A failed fit raises `ValueError`. The heuristic can miss some possible arrangements.
- `strategy="fast"` sorts frames into rows by height and checks a few sheet widths. If those rows do not fit, it tries a skyline layout. `strategy="tight"` always tries the skyline too and keeps the smaller area. It can take longer. Neither strategy alters any source pixels.
- `Surface.to_webp(mode="fast")` favors time. `mode="compact"` spends additional time on compression. Both preserve the exact sheet pixels.
- `Surface.to_webp(mode="lossy", quality=85)` and `atlas.export(mode="lossy", quality=85)` preserve the alpha plane and can change RGB. Use `mode="lossy-compact"` with either method to spend more time on smaller files. Both modes accept integer quality 0–100 and default to 75. Choose lossless for pixel art, exact hidden colors and texture masks stored in RGB. Lossy is useful for painted artwork or large backgrounds. Leave room between neighboring frames to limit color bleed.

## Reopen a sheet or reuse a layout

```python
from quicksprites import Atlas, Batch, Surface, arrange

loaded = Atlas.from_metadata(Path("sheet.webp").read_bytes(),
                             Path("sheet.json").read_bytes())
screen = Surface(128, 128)
loaded.draw(screen, "spark", 10, 4)
draws = Batch(128, 128)
loaded.draw(draws, "coin", 34, 20, opacity=192)
loaded.draw(draws, "spark", 68, 3, rotate=27.5, size=(12, 49),
            flip_x=True, filter="bilinear")
loaded.draw_many(draws, [("spark", 10, 52, 90), ("coin", 53, 16, -12.5)],
                 filter="bilinear")
draws.compile().render(screen)

layout = arrange(sprites, padding=1, extrude=1)
storage = Surface(*layout.size)
refresh = layout.bind(storage)
first = refresh()
coin.clear((41, 234, 177, 255))
layout.patch(first, {"coin": coin})
# Or repaint all frames in the same buffer.
second = refresh()
```

`Atlas.draw` reads the named sprite directly from the sheet. It can resize, flip and rotate the sprite by any finite angle. The center belongs to the original untrimmed image, so trimming and the packer's rotation do not change the pivot. The sampler sees transparent black in missing margins. It never uses colors from a neighboring sprite. The default `blend="over"` preserves the background at zero coverage.

`Atlas.draw_many` accepts `(name, x, y)` or `(name, x, y, clockwise_degrees)` for each draw. It borrows the sheet once for the list. The position marks the top left of the bounding box of the transformed, untrimmed frame. Pass a `Surface` to draw immediately or a `Batch` to replay or combine the list with other layers. Both calls skip invisible trimmed frames. For a resized or free-angle frame, `blend="copy"` replaces the full bounding box, including transparent corners. For an unscaled quarter turn it copies only the stored rectangle. Use `extract` when you need a separate upright image with restored blank margins.

`arrange` pins the sources and calculates the rectangles once. Editing source pixels affects the next render. The trim bounds are fixed, so arrange again if content expands outside them. A reused target is cleared before redrawing. In the example `first.image` and `second.image` both refer to `storage`. Call `layout.render()` to allocate separate sheets. `frames` is a read-only mapping for packed sheets. Its Python records are created from native rectangles on first lookup.

If only a few sprites change, use `layout.patch(atlas, changes)`. It updates the named frames and their extruded edges in place and leaves other pixels alone. Supply the original-size art and an atlas rendered by that layout. You can pass loaded surfaces or still WebPs. For trimmed frames the new visible pixels must fit inside the original trim rectangle. Patching changes only that sheet. The next full render still reads the original sources. Encoding a modified sheet still writes the complete WebP.

## Choose positions and layer translucent art

```python
from quicksprites import Batch, Surface, compose

gem = Surface(36, 20).clear((244, 83, 112, 220))
glow = Surface(32, 32).clear((255, 195, 74, 91))
sheet = compose(96, 64, [(gem, 3, 5), (gem, 60, 5, 90)])
sheet.blit(glow, 6, 8, blend="over", opacity=190, rotate=17,
           filter="bilinear")
detail = sheet.transformed(crop=(2, 4, 48, 48), flip_x=True,
                           size=(96, 96), rotate=270, filter="nearest")

# Compile once, then reuse the same target and buffers on every update.
batch = Batch(96, 64).extend([(gem, 0, 0), (gem, 60, 7, 90)])
batch.blit(glow, 9, 7, blend="over").compile()
target = Surface(96, 64)
paint = batch.bind(target, clear=(0, 0, 0, 0))
paint()
gem.clear((32, 179, 219, 255))
assert paint() is target
```

`compose` and `Batch.extend` accept an iterable of `(source, x, y)` or `(source, x, y, clockwise_degrees)`. Use `Batch.blit` for a custom crop, reflection, filter or size. `Surface.blit` draws immediately and returns the target. Layers apply in submission order, even when jobs run in parallel. A new target starts as transparent black. Existing targets retain untouched pixels unless you supply `clear`.

Use `batch.render(target, clear=...)` to select a different output or background each time. For a fixed output, `batch.bind(...)` returns a zero-argument function. It keeps a snapshot of the commands, the original buffers and that thread's renderer alive, even after `batch.reset()` or `release_workspace()`. It reads current source pixels every time. Edit the pixels in place and keep the function on its original thread. Bind again to change commands or switch buffers. Drop the function when you finish to release its references.

The default `blend="copy"` replaces all four channels for every pixel inside the rotated bounding rectangle. Free-angle rotation can introduce transparent corners. Use `blend="over"` to layer sprites and leave the underlying colors untouched where the source has zero coverage. Source alpha is multiplied by integer `opacity` (0 through 255) and rounded first. The compositor calculates source-over in the supplied channel space with a straight-alpha result and nearest-integer rounding. It performs no color conversion or gamma correction. The optional `extrude` on a draw requires an unclipped, fully opaque **operation** using `copy` and `opacity=255`. The image itself can contain transparency.

The crop rectangle selects the source pixels. The two flip options reflect them in local coordinates. `size=(width, height)` describes the size before rotation. The origin `(x, y)` places the top left of the resulting bounding box. Positive angles turn clockwise about the center. Drawing clips to the target.

- Right-angle rotations without resizing are exact pixel permutations. Invisible colors survive.
- Other transforms sample pixel centers. `filter="nearest"` is the default for pixel art. `filter="bilinear"` interpolates with 8 fractional bits on each axis, weighting colors by alpha to avoid fringes. Fully transparent interpolated pixels become transparent black. Right-angle scaling clamps samples to the source edges. Free-angle rotation samples transparent black outside the crop. Both resampling modes can change pixels. Bilinear filtering is intended for ordinary resizing, with no area filter for large reductions.

For repeated transforms, `batch.compile()` precomputes sample positions within a 16 MiB budget. Binding a new batch does this automatically. If you have compiled or rendered the batch already, `bind` keeps its existing cache. The renderer reads the current pixels on every call. Free-angle turns and transformed packed frames can cache a map per pixel. Several resize paths need just one entry per row and column. Unscaled quarter turns need no extra storage. Check `batch.sample_bytes` to see the memory cost. Give `compile(sample_limit=...)` a different budget in bytes, or set it to zero to skip tables. Calling `render` directly skips this setup. If you have already created a table, reset the batch before changing the budget.

## Reuse memory

`Surface(width, height, buffer, stride=...)` accepts a `bytearray`, a writable C-contiguous buffer such as a uint8 array, or immutable `bytes` for read-only access. The stride counts **bytes** between rows and defaults to `4 * width`. `pixels` gives a flat memoryview that can include row padding. `rgba()` makes a packed byte string. `bounds(threshold=0)` finds the smallest rectangle covering alpha above the threshold and returns `None` for an empty result.

`portion = image.view((x, y, width, height))` borrows the same buffer and stride. Drawing into a writable view changes its parent. The flat `portion.pixels` includes all bytes between rows, which can include neighboring pixels of the parent. Use `portion.rgba()` when sharing a packed crop. Overlap detection is conservative and includes the spaces between rows.

A `WebP(data)` checks the header and holds the original bytes until use. A fully visible, unmodified copy can decode directly to the target using its stride. Transformed or blended WebPs use scratch memory. A batch that holds compressed inputs decodes them on each render. Use `Surface.from_webp(data)` to decode once when the same images will be drawn repeatedly. `trim=True` needs decoded pixels before packing. Encoding reads the surface in place and returns owned compressed bytes to Python.

To reuse a writable output buffer, call `n = atlas.image.to_webp_into(storage, mode="lossy-compact", quality=85)`. The first `n` bytes hold the file. Write them before reusing the storage. The buffer must be separate from the source pixels. The [buffer guide](../docs/codec.md#using-buffers-directly) explains how to handle a short destination.

## Use PNG files and arrays

The package accepts straight, unpremultiplied RGBA bytes from any loader. For PNG assets, Pillow can do the file I/O. Pass still WebPs as bytes to keep them compressed until the layout renders.

```python
from pathlib import Path
from PIL import Image
from quicksprites import Surface, pack

def load_asset(path):
    if path.suffix.lower() == ".webp":
        return path.read_bytes()  # Still WebP, lossy or lossless.
    with Image.open(path) as image:
        rgba = image.convert("RGBA")
        return Surface(*rgba.size, rgba.tobytes())

paths = sorted(p for p in Path("art").iterdir()
               if p.is_file() and p.suffix.lower() in {".png", ".webp"})
atlas = pack({p.name: load_asset(p) for p in paths})
sheet = atlas.image
Image.frombuffer("RGBA", sheet.size, sheet.pixels, "raw", "RGBA",
                 sheet.stride, 1).save("sheet.png")
```

For writable NumPy data with shape `(height, width, 4)`, dtype `uint8` and C-contiguous storage, pass `Surface(width, height, array)`. Drawing into it updates the same array. To view an existing surface with any row stride, use `np.ndarray((s.height, s.width, 4), dtype=np.uint8, buffer=s.pixels, strides=(s.stride, 4, 1))`. The RGB values in a premultiplied source must be converted to straight color before drawing.

## Threading and limits

Give each calling thread a separate `Batch`. Keep the target exclusive and all inputs stable during each call, including through other views of their backing memory. Source and target memory ranges must be disjoint. Render errors during decoding can leave partial output. `threads=0` chooses a worker count according to the work. Set `threads=1` to disable parallelism. Explicit values from 1 to 16 cap workers. `release_workspace()` drops the calling thread's idle native workspaces. Strided surfaces, output images and stored batches still own their data.

Overlapping WebP layers can decode in parallel. Workers finish a group of inputs, then each owns a strip of the output and blends those layers in order. The shared workspace holds up to 8 MiB of decoded pixels plus up to 2,048 command records. Larger inputs use individual worker buffers. Codec memory, other worker buffers and the target are separate from that limit.

Supported dimensions are 1 to 16,384 per side for raw and lossless images, and 1 to 16,383 for lossy WebP. The default WebP limit is 32 million pixels per image. Supply `WebP(data, max_pixels=...)` to change it. Compressed inputs are limited to 256 MiB and each active WebP decoder has 512 MiB of workspace by default. Budget separately for the total size of decoded inputs, sheets, concurrent workers and intermediate images. This experimental build is for trusted inputs and does not support animation, embedded metadata round trips or color management.

## C applications

Include `quicksprites.h` and make `wll.h` available on the include path. Pass `NULL` for the optional codec if all inputs are raw. To enable VP8 and VP8L decoding, link QuickWebP and initialize `qs_webp_api api = QS_WEBP_API`. Pass `&api` to `qs_create`. Initialize all fields in `qs_command`, including the crop and requested size. A zero-initialized opacity means zero coverage.

```c
#include "quicksprites.h"

int draw_turn(qs_view src, qs_view dst) {
    qs_command op = {.src = src, .sw = src.width, .sh = src.height,
                     .width = src.width, .height = src.height,
                     .opacity = 255, .angle = 90};
    qs_context *ctx = qs_create(0, NULL);
    if (!ctx) return QS_NOMEM;
    int status = qs_blit(ctx, &op, &dst);
    qs_destroy(ctx);
    return status;
}
```

For repeated use keep a context per caller, compile once with `qs_compile` and submit with `qs_render`. The plan copies command descriptors and borrows pixel or WebP data. Optionally call `qs_cache_samples(plan, limit_in_bytes)` once before rendering to precompute sampling coordinates. The return value is the number of bytes reserved. Rendering works with or without these tables. Call `qs_free` when the plan is no longer in use and `qs_destroy` for the context. To encode, pass the target data, dimensions and stride to `wll_encoder_encode`.

To sample an already packed frame, pass a `qs_view` of its stored rectangle, retaining the sheet's actual row stride. Set `QS_FRAME`, plus `QS_STORED_90` if the packer turned it. Use `sx` and `sy` for the trim offset and `sw` and `sh` for the original untrimmed dimensions. Set `width` and `height` to the desired upright size before the requested rotation. This mode fills missing source pixels with transparent black.

For an automatic sheet, pass an array of `qs_view` descriptors, a `qs_options` value, and storage for the same number of `qs_frame` records to `qs_compile_atlas`. For a WebP descriptor set `stride=0`. Setting both source dimensions to zero selects header-based dimensions with the default pixel limit. For explicit dimensions enforce your own pixel budget first. To trim a compressed frame in C, decode it before submitting it. `qs_pack_fast` and `qs_pack` are available for rectangle placement alone.

## Reproduce the checks and timings

The normal build and the example use only Python and the two native libraries. The comparison suite needs additional tools on macOS. Run the [comparison build](../docs/benchmarks.md) to create the stock and tuned libraries, build QuickSprites and then run these commands from the same directory. The optional extra controls use Rust and uv. All benchmark dependencies stay outside the runtime.

```sh
python3 -m pip install Pillow numpy opencv-python-headless pyvips pyvips-binary pygame-ce skia-python
./workbench/build-sprite-controls.sh
./workbench/build-pack-controls.sh
PYTHON=python3 ./workbench/build-sprite-extras.sh
./tests/sanitize-sprites.sh
WITH_SPRITE_EXTRAS=1 PYTHON=python3 ./workbench/measure-sprites.sh .work/sprites/results
python3 workbench/analyze_sprites.py .work/sprites/results
```

Choose a new results directory for each run. Omit the extras build and `WITH_SPRITE_EXTRAS=1` to skip the isolated [Pillow-AllSIMD](https://pypi.org/project/pillow-allsimd/) and [fast_transpose](https://docs.rs/fast_transpose/) comparisons. The two Pillow distributions use separate import paths.

The scripts generate the input pixels before starting the timer. Each pass shuffles method order on every round. A result is the median of three pass medians. CPU time spent scheduling workers is included in elapsed time. The checks run before and after timing. The output files retain individual repetitions, software versions and hashes. Verify the following distinctions before interpreting a ratio.

- `atlas.json` starts with variable-size WebPs. The complete call chooses positions, rotates, copies edge pixels and writes both a lossless sheet and a JSON map in memory. The fixed-layout comparisons receive both the positions and the finished JSON for free. Their decoded sheets and frame maps must match exactly. Other entries time individual steps, including a one-frame patch. An overlapping scene with fractional angles measures drawing from a trimmed sheet, extracting each frame on demand and reusing a compiled plan. The reference samples upright originals with independent integer blending.
- `sprites-*.json` separates plain copies, quarter turns, nonoverlapping transparency, overlapping layers and two full WebP workflows using prescribed coordinates. The default QuickSprites measurement uses `bind` to reuse its plan and output. “Render” calls `batch.render` with the same output each time. “Fresh” includes reconstructing the plan and creating a target. Native Apple and libyuv controls also reuse buffers. For Apple blending the input channel rearrangement to ARGB and the return to RGBA happen outside the timer.
- A specialized C control for the nonoverlapping transparency case uses a masked row copy. Like the compositor it can take advantage of a completely transparent background. For the WebP workflows, each implementation receives the same sequence of compressed bytes. The native layered controls get enough scratch space for all decoded frames. They rotate them in parallel, then composite each band in order. Those WebP measurements include both channel rearrangements for Apple blending because callers supply and receive WebP bytes.
- `pack.json` measures rectangle placement alone at 36, 256 and 1,024 frames. It records both time and occupied area. It includes [stb_rect_pack](https://github.com/nothings/stb/blob/master/stb_rect_pack.h) and [rectpack2D](https://github.com/TeamHypersomnia/rectpack2D). A smaller used area can justify a slower placement method. The native skyline entry measures that algorithm alone. Python's `strategy="tight"` also tries the fast layout.
- `transform.json` measures resizing and a 33.75° turn with each filter. It separates a saved map, uncached rotation and a fresh output. The resize comparisons include libyuv and OpenCV's standard and exact interpolation settings. The extras add single-threaded and Rayon builds of [fast_image_resize](https://github.com/Cykooz/fast_image_resize) with alpha handling enabled. Sampling conventions and treatment of transparency vary across implementations. `turns.json` measures standalone 90°, 180° and 270° turns. `allsimd.json` repeats the fixed-layout cases with the alternate Pillow build.
- `thread-cpu.csv` records a separate C-only diagnostic for 12 sprite sizes. QuickSprites uses one worker and Apple vImage uses `kvImageDoNotTile`. Both reuse their input and output buffers. Each row gives the elapsed **CPU nanoseconds on the calling thread** across `loops` native draws. The summary divides by the loop count. This diagnostic separates CPU work from time waiting to be scheduled. It excludes Python and cannot predict how long the end-to-end operation takes.
- `summary.json` reports the fastest matching implementation and the fastest elapsed time separately. An empty exact comparison means that every alternative changed some output pixels. Even invisible RGB values count. The sheet, layer and resampling comparisons run on the CPU. The figures do not cover GPU pipelines, file I/O, network transfer or total game frame time.

The native blend check covers 65,536 pairs of alpha values and all 511 signed differences between 8-bit channels. For each difference, it tests both ends and a middle point of the range of possible colors in three channels. It repeats under the four standard rounding modes. It checks the active loop and an experimental fixed-point formula against a scalar integer implementation. The wrapper tests also cover mutable inputs, aliases, stride padding, clipping and trimmed frames.

The bilinear filter handles four pixels at a time on supported paths. An integer correction keeps the division in each channel exact. The filter check compares against independent 64-bit arithmetic in all four rounding modes. It checks four numerators at each of 16,711,680 possible positive weight totals and ten sample patterns across every pair of horizontal and vertical fractions. The native tests also run with the fast byte shuffles and matrix tiles disabled.
