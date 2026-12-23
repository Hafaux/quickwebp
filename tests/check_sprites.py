"""Independent straight RGBA reference checks for QuickSprites. No packages required."""

import argparse
import gc
import json
import math
import random
import sys
from concurrent.futures import ThreadPoolExecutor
from itertools import product
from pathlib import Path

HERE = Path(__file__).resolve().parent
if (HERE / "quicksprites.py").is_file():
    sys.path.insert(0, str(HERE))
elif not sys.flags.isolated or sys.flags.no_site:
    if (HERE.parent / "quicksprites.py").is_file():
        sys.path.insert(0, str(HERE.parent))
    elif (HERE.parent / ".cache").is_dir():
        sys.path.insert(0, str(HERE.parent / "bindings/python"))
import quicksprites as qs  # noqa: E402
from quicksprites import Batch, Surface, WebP, compose, pack, release_workspace  # noqa: E402

CLEAR = bytes(4)


def fail(fn, *args, **kwargs):
    try:
        fn(*args, **kwargs)
    except (ValueError, TypeError, RuntimeError, BufferError):
        return
    raise AssertionError(f"Expected failure in {fn}")


def pixels(w, h, rng):
    data = bytearray(rng.randbytes(4 * w * h))
    for k in range(w * h):
        if k % 4 == 0:
            data[4 * k + 3] = rng.choice((0, 1, 2, 127, 128, 253, 254, 255))
    return bytes(data)


def pixel(data, w, x, y):
    i = 4 * (w * y + x)
    return data[i : i + 4]


def composite(src, dst, opacity, over):
    a = (src[3] * opacity + 127) // 255
    if not over:
        return bytes(src[:3]) + bytes([a])
    if not a:
        return dst
    weight = dst[3] * (255 - a)
    full = a * 255 + weight
    rgb = bytes(
        (2 * (src[i] * 255 * a + dst[i] * weight) + full) // (2 * full)
        for i in range(3)
    )
    return rgb + bytes([(full + 127) // 255])


def reference(
    target, size, source, dims, left, top, angle, fx, fy, crop, opacity, over
):
    """Push source pixels forward. The native renderer samples backward."""
    w, h = size
    sx, sy, sw, sh = crop
    for j in range(sh):
        for i in range(sw):
            x = sw - 1 - i if fx else i
            y = sh - 1 - j if fy else j
            a, b = sw, sh
            for _ in range((angle // 90) % 4):
                x, y = b - 1 - y, x
                a, b = b, a
            x += left
            y += top
            if 0 <= x < w and 0 <= y < h:
                n = 4 * (w * y + x)
                p = pixel(source, dims[0], sx + i, sy + j)
                target[n : n + 4] = composite(p, target[n : n + 4], opacity, over)


def pack_rows(pixels, w, h, pitch):
    data = bytearray([0xE3]) * (pitch * h + 4)
    for y in range(h):
        data[1 + y * pitch : 1 + y * pitch + 4 * w] = pixels[
            4 * w * y : 4 * w * (y + 1)
        ]
    return data


def turns(rng, short):
    count = 0
    sizes = [(1, 1), (3, 7), (4, 4), (27, 36), (33, 11), (64, 65), (128, 19), (5, 47)]
    for w, h in sizes[:4] if short else sizes:
        raw = pixels(w, h, rng)
        pitch = w * 4 + 7
        backing = pack_rows(raw, w, h, pitch)
        sprite = Surface(w, h, memoryview(backing)[1:], stride=pitch)
        assert sprite.rgba() == raw
        for angle, fx, fy, over in product(
            [0, 90, -90, 180], (False, True), (False, True), (False, True)
        ):
            whole = (0, 0, w, h)
            sub = (min(1, w - 1), 0, max(1, w - 2), max(1, h - 2))
            for crop, opacity in ((whole, 255), (sub, 147), (whole, 0)):
                ax, ay = (h, w) if angle % 180 else (w, h)
                dw, dh = ax + 3, ay + 2
                x, y = (1, 1) if opacity == 255 else (-1, -2)
                img = pixels(dw, dh, rng)
                exp = bytearray(img)
                reference(
                    exp, (dw, dh), raw, (w, h), x, y, angle, fx, fy, crop, opacity, over
                )
                step = dw * 4 + 3
                store = pack_rows(img, dw, dh, step)
                dst = Surface(dw, dh, memoryview(store)[1:], stride=step)
                dst.blit(
                    sprite,
                    x,
                    y,
                    rotate=angle,
                    flip_x=fx,
                    flip_y=fy,
                    crop=crop,
                    opacity=opacity,
                    blend="over" if over else "copy",
                )
                if store != pack_rows(exp, dw, dh, step):
                    raise AssertionError((w, h, angle, fx, fy, crop, opacity, over))
                count += 1
        assert backing == pack_rows(raw, w, h, pitch)
    return count


def all_alpha(rng):
    # All source and destination alpha pairs. Test the vector and tail paths.
    w, h = 257, 256
    a = bytearray(rng.randbytes(w * h * 4))
    b = bytearray(rng.randbytes(w * h * 4))
    a[3::4] = bytes(range(256)) * 257
    b[3::4] = bytes(y for y in range(256) for _ in range(w))
    # Make the first 256 columns of each row a complete sweep.
    for y in range(256):
        a[y * w * 4 + 3 : (y * w + 256) * 4 : 4] = bytes(range(256))
    for value in (255, 129, 1):
        wanted = b"".join(
            composite(a[i : i + 4], b[i : i + 4], value, True)
            for i in range(0, len(a), 4)
        )
        d = Surface(w, h, bytearray(b))
        d.blit(Surface(w, h, bytes(a)), blend="over", opacity=value)
        assert d.rgba() == wanted
    for alpha in (0, 255):
        b[3::4] = bytes([alpha]) * (w * h)
        wanted = b"".join(
            composite(a[i : i + 4], b[i : i + 4], 255, True)
            for i in range(0, len(a), 4)
        )
        d = Surface(w, h, bytearray(b))
        d.blit(Surface(w, h, a), blend="over")
        assert d.rgba() == wanted
    return 256 * 256


def linear(data, w, h, x, y, clamp):
    ix, iy = math.floor(x - 0.5), math.floor(y - 0.5)
    dx, dy = [int((z - 0.5 - math.floor(z - 0.5)) * 256 + 0.5) for z in (x, y)]
    weights = []
    for i, j in product((0, 1), repeat=2):
        sx, sy = ix + i, iy + j
        if clamp:
            sx = min(max(0, sx), w - 1)
            sy = min(max(0, sy), h - 1)
        if 0 <= sx < w and 0 <= sy < h:
            p = pixel(data, w, sx, sy)
            weights.append(
                (p, (dx if i else 256 - dx) * (dy if j else 256 - dy) * p[3])
            )
    den = sum(v for _, v in weights)
    if den < 32768:
        return CLEAR
    rgb = bytes((sum(p[k] * v for p, v in weights) + den // 2) // den for k in range(3))
    return rgb + bytes([(den + 32768) // 65536])


def transforms(rng):
    raw = pixels(13, 11, rng)
    source = Surface(13, 11, raw)
    count = 0
    for angle, method in product(
        (0, 90, 180, 270, 23.75, -41.25, 314.5), ("nearest", "bilinear")
    ):
        result = source.transformed(
            rotate=angle, filter=method, size=(23, 18), flip_x=True
        )
        a = math.radians(angle % 360)
        c, s = math.cos(a), math.sin(a)
        if angle % 90 == 0:
            c, s = round(c), round(s)
        w, h = (
            math.ceil(abs(c) * 23 + abs(s) * 18),
            math.ceil(abs(s) * 23 + abs(c) * 18),
        )
        assert result.size == (w, h)
        out = result.rgba()
        for y in range(h):
            for x in range(w):
                u, v = x + 0.5 - w / 2, y + 0.5 - h / 2
                i = 6.5 - (u * c + v * s) * (13 / 23)
                j = 5.5 + (v * c - u * s) * (11 / 18)
                if method == "nearest":
                    ref = (
                        pixel(raw, 13, math.floor(i), math.floor(j))
                        if 0 <= i < 13 and 0 <= j < 11
                        else CLEAR
                    )
                else:
                    ref = linear(raw, 13, 11, i, j, angle % 90 == 0)
                assert pixel(out, w, x, y) == ref, (angle, method, x, y)
        count += 1
    # Red hidden at alpha zero cannot stain a visible green edge.
    s = Surface(2, 1, b"\xff\0\0\0\0\xff\0\xff")
    mid = s.transformed(size=(3, 1), filter="bilinear").rgba()[4:8]
    assert mid == b"\0\xff\0\x80"
    return count


def sampled_transforms(rng, short):
    """Check cropped, clipped sampling including both sides of 128-pixel blocks."""
    sizes = (
        (1, 1, 7, 5),
        (13, 1, 19, 4),
        (1, 23, 2, 31),
        (239, 9, 131, 12),
        (21, 135, 9, 132),
        (31, 23, 17, 11),
        (17, 11, 45, 27),
        (9, 3, 259, 5),
        (16, 28, 8, 7),
        (27, 7, 7, 25),
    )
    count = 0
    for i, (w, h, tw, th) in enumerate(sizes[:4] if short else sizes):
        iw, ih = w + 3, h + 3
        raw = bytearray(pixels(iw, ih, rng))
        # Try fully opaque and empty neighborhoods as well as soft edges.
        for y in range(ih):
            for x in range(iw):
                group = (x // 5 + y // 5) % 3
                if group != 0:
                    raw[(y * iw + x) * 4 + 3] = 255 if group == 1 else 0
        crop = b"".join(
            raw[(iw * y + 1) * 4 : (iw * y + 1 + w) * 4] for y in range(2, h + 2)
        )
        source = Surface(iw, ih, raw)
        for angle, method in product(
            (0, 90, 180, 270, 17.375, 294.5), ("nearest", "bilinear")
        ):
            fx, fy = (bool(count & 1), bool((count // 2 + i) % 2))
            c, s = math.cos(math.radians(angle)), math.sin(math.radians(angle))
            if angle % 90 == 0:
                c, s = round(c), round(s)
            a, b = (
                math.ceil(abs(c) * tw + abs(s) * th),
                math.ceil(abs(s) * tw + abs(c) * th),
            )
            x0, y0 = (-2 if i % 2 else 1), (-1 if i % 3 else 1)
            dw, dh = a + 2, b + 1
            opacity = 193 if (i + count) % 3 else 255
            over = bool((count // 2 + i) % 2)
            data = pixels(dw, dh, rng)
            expected = bytearray(data)
            for y in range(max(y0, 0), min(dh, y0 + b)):
                for x in range(max(x0, 0), min(dw, x0 + a)):
                    u, v = x - x0 + 0.5 - a / 2, y - y0 + 0.5 - b / 2
                    xx = w / 2 + ((u * c + v * s) * (w / tw)) * (-1 if fx else 1)
                    yy = h / 2 + ((v * c - u * s) * (h / th)) * (-1 if fy else 1)
                    if method == "nearest":
                        ref = (
                            pixel(crop, w, int(xx), int(yy))
                            if 0 <= xx < w and 0 <= yy < h
                            else CLEAR
                        )
                    else:
                        ref = linear(crop, w, h, xx, yy, angle % 90 == 0)
                    k = 4 * (dw * y + x)
                    expected[k : k + 4] = composite(ref, data[k : k + 4], opacity, over)
            target = Surface(dw, dh, bytearray(data))
            target.blit(
                source,
                x0,
                y0,
                rotate=angle,
                filter=method,
                size=(tw, th),
                crop=(1, 2, w, h),
                flip_x=fx,
                flip_y=fy,
                opacity=opacity,
                blend="over" if over else "copy",
            )
            if target.rgba() != expected:
                raise AssertionError((w, h, tw, th, method, angle, fx, fy, over))
            if angle % 90:
                options = dict(
                    rotate=angle,
                    filter=method,
                    size=(tw, th),
                    crop=(1, 2, w, h),
                    flip_x=fx,
                    flip_y=fy,
                    opacity=opacity,
                    blend="over" if over else "copy",
                )
                item = source if i % 2 else source.to_webp(threads=1)
                plan = Batch(dw, dh).blit(item, x0, y0, **options)
                assert plan.compile(sample_limit=1).sample_bytes == 0
                assert plan.compile().sample_bytes > 0
                assert plan.render(Surface(dw, dh, bytearray(data))).rgba() == expected
                assert plan.reset().sample_bytes == 0
            count += 1
    return count


def atlases(rng, short):
    count = 0
    turns = 0
    for n in (3, 16) if short else (1, 9, 47, 133, 257):
        raw = {}
        sprites = {}
        for i in range(n):
            key = str(i)
            w, h = rng.randint(1, 65), rng.randint(1, 52)
            raw[key] = pixels(w, h, rng)
            s = Surface(w, h, raw[key])
            sprites[key] = (
                s
                if i % 3 == 0
                else s.to_webp(mode="compact" if i % 3 == 1 else "fast", threads=1)
            )
        for rotate, pot, strategy in product(
            (False, True), (False, True), ("fast", "tight")
        ):
            sheet = pack(
                sprites,
                allow_rotate=rotate,
                power_of_two=pot,
                extrude=2,
                padding=1,
                strategy=strategy,
            )
            json.dumps(sheet.metadata())
            image = sheet.image
            width, height = image.size
            if strategy == "fast":
                previous = width * height
            else:
                assert width * height <= previous
            if pot:
                assert not width & (width - 1) and not height & (height - 1)
            img = image.rgba()
            used = []
            for key, frame in sheet.frames.items():
                assert sheet.extract(key).rgba() == raw[key], (key, frame)
                x, y, w, h = frame.rect
                assert not frame.rotated or rotate
                turns += frame.rotated
                assert 3 <= x <= width - w - 3 and 3 <= y <= height - h - 3
                for a, b, c, d in used:
                    assert (
                        x + w + 6 <= a
                        or a + c + 6 <= x
                        or y + h + 6 <= b
                        or b + d + 6 <= y
                    )
                used.append(frame.rect)
                for q in (-2, -1, w, w + 1):
                    for z in (-2, 0, h // 2, h - 1, h + 1):
                        assert pixel(img, width, x + q, y + z) == pixel(
                            img,
                            width,
                            x + min(max(q, 0), w - 1),
                            y + min(max(z, 0), h - 1),
                        )
                assert pixel(img, width, x - 3, y - 3) == CLEAR
            for mode in ("fast", "compact"):
                check = Surface.from_webp(image.to_webp(mode=mode))
                assert check.rgba() == img
            count += 1
    assert turns
    a = Surface(6, 9)
    a.blit(Surface(2, 2).clear((4, 5, 6, 127)), 1, 4)
    t = pack({"a": a, "b": Surface(1, 2).clear((8, 7, 6, 0))}, trim=True)
    assert (
        t.frames["a"].source_rect == (1, 4, 2, 2) and t.extract("a").rgba() == a.rgba()
    )
    assert (
        t.frames["b"].source_rect == (0, 0, 0, 0) and t.extract("b").rgba() == CLEAR * 2
    )
    assert a.bounds(127) is None and a.bounds(126) == (1, 4, 2, 2)
    raw = pixels(9, 17, rng)
    tight = pack(
        {"forced": Surface(9, 17, raw)}, max_size=(17, 9), padding=0, extrude=0
    )
    assert tight.frames["forced"].rotated and tight.extract("forced").rgba() == raw
    return count, turns


def batches(rng, short):
    w, h = 355, 342
    images = [Surface(97, 113, pixels(97, 113, rng)) for _ in range(5)]
    compressed = [s.to_webp(threads=1) for s in images]
    expected = bytearray(4 * w * h)
    commands = []
    for k in range(8 if short else 36):
        i = k % 5
        x, y = rng.randint(-48, 320), rng.randint(-64, 320)
        rotate = k % 4 * 90
        over = bool(k % 3)
        opacity = rng.choice((0, 64, 173, 255, 255))
        commands.append((i, x, y, rotate, over, opacity))
        reference(
            expected,
            (w, h),
            images[i].rgba(),
            images[i].size,
            x,
            y,
            rotate,
            False,
            False,
            (0, 0, 97, 113),
            opacity,
            over,
        )
    for workers, webp in product((0, 1, 2, 8, 16), (True, False)):
        plan = Batch(w, h, threads=workers)
        for i, x, y, rotate, over, opacity in commands:
            src = compressed[i] if webp else images[i]
            plan.blit(
                src,
                x,
                y,
                rotate=rotate,
                blend="over" if over else "copy",
                opacity=opacity,
            )
        dst = Surface(w, h).clear((255, 255, 255, 255))
        plan.compile()
        for _ in range(2):
            assert plan.render(dst, clear=(0, 0, 0, 0)).rgba() == expected
        plan.reset()
        assert plan.render(dst).rgba() == expected
    mutable = Surface(3, 5)
    plan = Batch(4, 6).blit(mutable).compile()
    mutable.clear((1, 2, 3, 4))
    assert plan.render().rgba()[:4] == bytes([1, 2, 3, 4])
    del mutable
    gc.collect()
    assert plan.render().rgba()[:4] == bytes([1, 2, 3, 4])
    with ThreadPoolExecutor(4) as pool:
        pool.submit(fail, plan.render).result()
        results = list(
            pool.map(lambda i: Surface.from_webp(compressed[i % 5]).rgba(), range(20))
        )
    assert all(value == images[i % 5].rgba() for i, value in enumerate(results))
    return len(commands)


def extend_checks(rng):
    a = Surface(15, 17, pixels(15, 17, rng))
    b = Surface(13, 7, pixels(13, 7, rng))
    compressed = b.to_webp()
    draws = [
        (a, -2, 1, 90),
        (b, 9, 8),
        (compressed, 1, -3, 43.5),
        (WebP(compressed), 14, 13, -270),
    ]
    for mode, opacity in product(("copy", "over"), (0, 1, 128, 255)):
        kwargs = dict(blend=mode, opacity=opacity)
        expected = Surface(22, 23)
        for src, x, y, *angle in draws:
            expected.blit(src, x, y, rotate=angle[0] if angle else 0, **kwargs)
        result = compose(22, 23, iter(draws), **kwargs)
        assert result.rgba() == expected.rgba()
        batch = Batch(22, 23).extend(draws[:1], **kwargs).compile()
        batch.blit(b, 9, 8, **kwargs).extend(draws[2:], **kwargs).compile()
        assert batch.render().rgba() == expected.rgba()
        for invalid in [
            (a, 2**31, 1),
            (b, 1, 1, math.inf),
            (a, False, 3),
            (None, 1, 2),
            (a, 0),
            (a, 1, 1, "90"),
        ]:
            fail(batch.extend, [draws[0], invalid])
            assert batch.render().rgba() == expected.rgba()
    source = Surface(1, 1).clear((17, 42, 18, 0))
    batch = Batch(3, 3).extend([(source, 1, 1)], extrude=1)
    Surface.__init__(source, 2, 2)
    gc.collect()
    assert batch.render().rgba() == bytes((17, 42, 18, 0)) * 9
    assert batch.reset().extend([]).render().rgba() == bytes(36)
    fail(Batch(1, 1).extend([(b"", 0, 0)]).compile)
    fail(Batch(2, 2).extend([(b"not an image", 0, 0)]).render)
    fail(batch.extend, [(a, 0, 2**80)])
    fail(batch.extend, [(b, 0, 1.2)])
    fail(batch.extend, [(b, 1, 1, True)])
    assert compose(13, 7, [[b, 0, 0]]).rgba() == b.rgba()
    return 8


def clear_checks(rng):
    # Include layouts with overlap and holes whose summed area equals that
    # of the target. An area comparison alone must not elide the initial fill.
    frames = [Surface(15, 15, pixels(15, 15, rng)) for _ in range(12)]
    count = 0
    for mode, color, layout in product(
        ("copy", "over"), ((0, 0, 0, 0), (1, 21, 33, 0), (99, 51, 5, 194)), range(6)
    ):
        want = Surface(60, 45).clear(color)
        store = Surface(60, 45).clear((210, 121, 119, 113))
        batch = Batch(60, 45)
        draws = []
        for i, src in enumerate(frames):
            x, y = 15 * (i % 4), 15 * (i // 4)
            if layout == 1 and i == 5:
                x -= 1
            if layout == 2 and i == 6:
                y -= 1
            if layout == 3:
                x -= 3
            if layout == 4 and i == 11:
                continue
            if layout == 5:
                x = 45 - x
            draws.append((src, x, y, i % 4 * 90))
            reference(
                want.pixels,
                want.size,
                src.rgba(),
                src.size,
                x,
                y,
                i % 4 * 90,
                False,
                False,
                (0, 0, 15, 15),
                255,
                mode == "over",
            )
        batch.extend(draws, blend=mode)
        assert batch.render(store, clear=color).rgba() == want.rgba()
        count += 1
    for angle in (0, 90, 180, 270):
        source = frames[0]
        # A full-coverage scaled or faded layer still needs a cleared base.
        for kwargs in ({"size": (60, 60)}, {"opacity": 154}):
            n = 60 if "size" in kwargs else 15
            dst = Surface(n, n).clear((1, 2, 3, 200))
            plan = Batch(n, n).blit(source, rotate=angle, blend="over", **kwargs)
            assert plan.render(dst, clear=(0, 0, 0, 0)).rgba() == plan.render().rgba()
            count += 1
    return count


def layouts(rng):
    a = Surface(19, 31, bytearray(pixels(19, 31, rng)))
    b = Surface(73, 24, pixels(73, 24, rng))
    frame = Surface(35, 51).blit(a, 2, 7)
    count = 0
    for trim, strategy in product((False, True), ("fast", "tight")):
        layout = qs.arrange(
            {"one": a, "two": b.to_webp(), "three": frame, "empty": Surface(1, 2)},
            trim=trim,
            strategy=strategy,
        )
        first = layout.render()
        out = Surface(*layout.size, stride=layout.size[0] * 4 + 7).clear(
            (7, 13, 71, 200)
        )
        assert layout.render(out).image.rgba() == first.image.rgba()
        repaint = layout.bind(out)
        out.clear((26, 1, 55, 33))
        assert repaint().image is out and out.rgba() == first.image.rgba()
        metadata = json.loads(json.dumps(first.metadata()))
        loaded = qs.Atlas.from_metadata(out.to_webp(), metadata)
        assert dict(loaded.frames) == dict(layout.frames)
        for key in loaded.frames:
            assert loaded.extract(key).rgba() == first.extract(key).rgba()
            target = Surface(72, 40).clear((121, 13, 71, 114))
            buf = target.copy()
            ref = target.copy().blit(
                first.extract(key), -2, 3, blend="over", opacity=141
            )
            assert loaded.draw(target, key, -2, 3, opacity=141).rgba() == ref.rgba()
            batch = Batch(72, 40)
            assert (
                loaded.draw(batch, key, -2, 3, opacity=141).render(buf).rgba()
                == ref.rgba()
            )
        assert loaded.extract("three").rgba() == frame.rgba()
        metadata["frames"]["one"]["rect"][0] += first.image.width
        fail(qs.Atlas.from_metadata, first.image, metadata)
        a.clear((count + 7, 111, 200, 189))
        assert layout.render(out).extract("one").rgba() == a.rgba()
        assert repaint().extract("one").rgba() == a.rgba()
        count += 1
    source = Surface(47, 24, stride=191).clear((1, 2, 3, 4))
    src = source.view((4, 5, 21, 11))
    src.clear((213, 113, 14, 0))
    assert source.transformed(crop=(4, 5, 21, 11)).rgba() == src.rgba()
    assert source.view((3, 4, 1, 1)).rgba() == bytes([1, 2, 3, 4])
    assert Surface.from_webp(src.to_webp(mode="compact")).rgba() == src.rgba()
    fail(src.blit, source)
    fail(source.view, (0, 0, 50, 12))
    fail(Surface(47, 24, source.rgba()).view((0, 0, 7, 9)).clear)
    del source
    gc.collect()
    assert src.view((3, 4, 1, 1)).rgba() == bytes([213, 113, 14, 0])
    return count


def bounds_checks(rng, short):
    count = 0
    for w in (1, 2, 3, 4, 5, 7, 15, 16, 17, 31, 32, 33, 63, 64, 65, 123):
        for h in (1, 7) if short else (1, 2, 5, 7, 35):
            step = w * 4 + rng.randrange(12)
            parent = Surface(w + 2, h + 2, stride=step + 8).clear((7, 13, 91, 255))
            s = parent.view((1, 1, w, h))
            for kind in range(5):
                s.clear((77, 133, 253, 0))
                buf = s.pixels
                n = (0, 1, 2, 1 + w * h // 8, w * h)[kind]
                for i in range(n):
                    x, y = rng.randrange(w), rng.randrange(h)
                    buf[y * s.stride + x * 4 + 3] = rng.randrange(256)
                for alpha in (0, 1, 127, 254, 255):
                    coords = [
                        (x, y)
                        for y in range(h)
                        for x in range(w)
                        if buf[y * s.stride + 4 * x + 3] > alpha
                    ]
                    expected = None
                    if coords:
                        xs, ys = zip(*coords)
                        expected = (
                            min(xs),
                            min(ys),
                            max(xs) - min(xs) + 1,
                            max(ys) - min(ys) + 1,
                        )
                    assert s.bounds(alpha) == expected, (w, h, kind, alpha, expected)
                    count += 1
    return count


def ordered_rows(rng):
    # Force many workers and partial first/last rows. Include an almost
    # sorted draw list with an out-of-order lower or upper edge.
    frames = [Surface(49, 49, pixels(49, 49, rng)) for _ in range(5)]
    count = 0
    for mode in ("copy", "over"):
        for mixed in (0, 1, 2, 3):
            ops = [
                (frames[i % 5], (i % 9) * 47 - 20, (i // 9) * 41 - 15, (i % 4) * 90)
                for i in range(18 * 9)
            ]
            if mixed == 1:
                ops[40], ops[135] = ops[135], ops[40]
            elif mixed == 2:
                ops[48] = (frames[0].view((0, 0, 49, 11)), *ops[48][1:3], 0)
            elif mixed == 3:
                ops.reverse()
            seed = Surface(397, 706, stride=1597).clear((13, 29, 111, 203))
            expected = seed.copy()
            for src, x, y, deg in ops:
                expected.blit(src, x, y, rotate=deg, blend=mode, threads=1)
            batch = Batch(*seed.size, threads=12).extend(ops, blend=mode)
            assert batch.render(seed).rgba() == expected.rgba()
            assert (
                batch.render(seed, clear=(13, 29, 111, 203)).rgba() == expected.rgba()
            )
            count += 2
    return count


def atlas_draws(rng):
    shapes = [(21, 8), (20, 38), (11, 6), (26, 16), (15, 29)]
    sprites = {}
    for i, (w, h) in enumerate(shapes):
        tile = Surface(w, h, bytearray(pixels(w, h, rng)))
        tile.pixels[3] = tile.pixels[-1] = 255
        sprites[str(i)] = Surface(w + 6, h + 9).blit(tile, 2, 6)
    sprites["empty"] = Surface(1, 9)
    rows = [
        (str(i % 5), i % 8 * 15 - 9, i // 8 * 11 - 10, ((i % 7) - 3) * 90)
        for i in range(120)
    ]
    rows.extend([("empty", 0, 0), ["1", 17, 27]])
    count = 0
    for trim in (False, True):
        sheet = pack(sprites, trim=trim)
        obj = qs.Atlas.from_metadata(sheet.image.to_webp(), sheet.metadata())
        assert sheet.metadata() == obj.metadata()
        for mode, opacity in product(("copy", "over"), (87, 255)):
            expected = Surface(123, 181).clear((81, 71, 61, 51))
            buf = expected.copy()
            single = expected.copy()
            direct = expected.copy()
            for entry in rows:
                name, x, y = entry[:3]
                angle = entry[3] if len(entry) == 4 else 0
                art = sprites[name].transformed(rotate=angle)
                bounds = art.bounds() if trim else (0, 0, *art.size)
                if bounds:
                    u, v, _, _ = bounds
                    expected.blit(
                        art, x + u, y + v, crop=bounds, blend=mode, opacity=opacity
                    )
                sheet.draw(
                    single, name, x, y, rotate=angle, blend=mode, opacity=opacity
                )
            settings = dict(blend=mode, opacity=opacity)
            assert sheet.draw_many(direct, iter(rows), **settings) is direct
            batch = Batch(*buf.size)
            assert obj.draw_many(batch, rows, **settings) is batch
            batch.compile()
            assert (
                batch.render(buf).rgba()
                == direct.rgba()
                == single.rgba()
                == expected.rgba()
            )
            count += 3
        batch = Batch(20, 30).blit(sprites["1"]).compile()
        ref = batch.render().rgba()
        for bad in (
            ("2", 1, 5, float("inf")),
            ("2",),
            ("0", 2**31, 8),
            ("0", False, 8),
            (1, 0, 0),
        ):
            fail(sheet.draw_many, batch, [rows[0], bad])
            assert ref == batch.render().rgba()
        try:
            sheet.draw_many(batch, [("unknown", 0, 0)])
        except KeyError:
            pass
        else:
            raise AssertionError("Expected a missing frame error")
        fail(sheet.draw_many, sheet.image, [("1", 0, 0)])
        # Plans pin the sheet even after its Python owner disappears.
        batch = sheet.draw_many(Batch(123, 181), rows)
        ref = batch.render().rgba()
        del sheet
        gc.collect()
        assert batch.render().rgba() == ref
    return count


def frame_transforms(rng, short):
    """Direct sampling must match restoring the full upright source first."""
    sheet = Surface(113, 81, stride=465).clear((255, 17, 91, 255))
    frames = {}
    original = {}
    shapes = [(0, 0, 23, 14), (3, 2, 17, 9), (0, 8, 2, 6), (22, 0, 1, 1)]
    for i, rect in enumerate(shapes):
        x, y, w, h = rect
        art = Surface(w, h, pixels(w, h, rng))
        for turn in (False, True):
            name = f"{i}-{turn}"
            a, b = 2 + i * 27, 1 + int(turn) * 37
            sheet.blit(art, a, b, rotate=90 * turn)
            dims = (h, w) if turn else (w, h)
            frames[name] = dict(
                rect=(a, b, *dims),
                rotated=turn,
                original_size=(23, 14),
                source_rect=rect,
            )
            original[name] = Surface(23, 14).blit(art, x, y)
    atlas = qs.Atlas.from_metadata(sheet, dict(width=113, height=81, frames=frames))
    count = 0
    angles = (
        (27.125, 90)
        if short
        else (0, 90, -90.0, 180, 27.125, 45, 330.0, -126.875, 734.5)
    )
    sizes = (None, (25, 31)) if short else (None, (41, 22), (11, 6), (1, 3))
    for name in frames:
        image = original[name]
        assert atlas.extract(name).rgba() == image.rgba()
        for angle, sz, mode, flip in product(
            angles, sizes, ("nearest", "bilinear"), range(2 if short else 4)
        ):
            blend = "over" if (count // 2) % 2 else "copy"
            color = (
                (22, 51, 214, 177)
                if blend == "over" or angle % 90 or sz
                else (0, 0, 0, 0)
            )
            opts = dict(
                rotate=angle,
                size=sz,
                filter=mode,
                flip_x=bool(flip & 1),
                flip_y=bool(flip & 2),
                opacity=(121, 255, 255)[count % 3],
                blend=blend,
            )
            x, y = (-5, 4) if count % 3 else (7, -2)
            want = Surface(51, 48).clear(color).blit(image, x, y, **opts).rgba()
            got = Surface(51, 48).clear(color)
            atlas.draw(got, name, x, y, **opts)
            assert got.rgba() == want, (name, angle, sz, mode, flip, blend)
            batch = Batch(51, 48)
            atlas.draw(batch, name, x, y, **opts)
            assert batch.compile().bind(got, clear=color)().rgba() == want, (
                name,
                angle,
                sz,
                mode,
                flip,
            )
            count += 1
    for mode in ("nearest", "bilinear"):
        rows = [
            (name, rng.randrange(-8, 105), rng.randrange(-5, 62), angle)
            for angle in (85.5, -1e-40, 90, 270, -25.5, 32.125, 0)
            for name in frames
        ]
        ref = Surface(115, 89)
        for name, x, y, angle in rows:
            ref.blit(
                original[name],
                x,
                y,
                rotate=angle,
                filter=mode,
                blend="over",
                opacity=183,
            )
        actual = Surface(115, 89)
        atlas.draw_many(actual, rows, filter=mode, opacity=183)
        assert actual.rgba() == ref.rgba()
        live = [(original[k], x, y, a) for k, x, y, a in rows]
        assert (
            compose(115, 89, live, filter=mode, blend="over", opacity=183).rgba()
            == ref.rgba()
        )
        batch = atlas.draw_many(Batch(115, 89), rows, filter=mode, opacity=183)
        assert batch.compile().render().rgba() == ref.rgba()
    fail(atlas.draw_many, actual, rows, filter="invalid")
    fail(Batch(115, 89).extend, live, filter="invalid")
    fail(atlas.draw, actual, name, rotate=math.inf)
    fail(atlas.draw, actual, name, size=(0, 30))
    fail(atlas.draw, actual, name, flip_x=0)
    fail(atlas.draw, actual, name, filter="invalid")
    fail(atlas.draw, sheet, name, rotate=25.125)
    return count


def patch_checks(rng):
    shapes = [(47, 21), (15, 55), (27, 38), (8, 24), (51, 17), (3, 5)]
    inputs = {
        str(i): Surface(w, h, bytearray(pixels(w, h, rng)))
        for i, (w, h) in enumerate(shapes)
    }
    gamma = Surface(15, 55, bytearray(pixels(15, 55, rng)))
    count = 0
    for bleed in (0, 1, 3):
        opts = dict(extrude=bleed, padding=2)
        layout = qs.arrange(inputs, **opts)
        sheet = layout.render(Surface(*layout.size, stride=layout.size[0] * 4 + 3))
        meta = sheet.metadata()
        original = sheet.image.rgba()
        saved = layout.render()
        live = dict(inputs)
        # Alternate one changed image with sparse updates from both raw and
        # compressed sources. A full rebuild must be indistinguishable.
        for changes in (
            {"1": gamma},
            {
                "0": Surface(47, 21).clear((2, 0, 1, 0)).to_webp(),
                "4": Surface(51, 17).clear((17, 23, 36, 128)),
            },
            inputs,
        ):
            live.update(changes)
            assert layout.patch(sheet, changes) is sheet
            ref = pack(live, **opts)
            assert meta == sheet.metadata() == ref.metadata()
            assert sheet.image.rgba() == ref.image.rgba()
            assert saved.image.rgba() == original == layout.render().image.rgba()
            count += 1
        fail(layout.patch, sheet, {"1": gamma, "0": Surface(3, 3)})
        fail(layout.patch, pack(inputs, **opts), {"1": gamma})
        fail(layout.patch, sheet, {"5": sheet.image.view((0, 0, 3, 5))})
        assert sheet.image.rgba() == original
        assert layout.patch(sheet, {}) is sheet
    inside = Surface(9, 13).clear((37, 71, 21, 255))
    cropped = Surface(15, 21).blit(inside, 2, 5)
    layout = qs.arrange({"cropped": cropped, "blank": Surface(13, 11)}, trim=True)
    sheet = layout.render()
    before = sheet.image.rgba()
    fail(layout.patch, sheet, {"cropped": Surface(15, 21).clear((1, 1, 1, 1))})
    fail(layout.patch, sheet, {"blank": Surface(13, 11).clear((0, 0, 0, 1))})
    assert before == sheet.image.rgba()
    new = Surface(15, 21).blit(inside.view((0, 0, 7, 9)), 3, 6)
    layout.patch(
        sheet, {"cropped": new.to_webp(), "blank": Surface(13, 11).clear((1, 2, 3, 0))}
    )
    assert sheet.extract("cropped").rgba() == new.rgba()
    assert sheet.extract("blank").rgba() == bytes(13 * 11 * 4)
    assert layout.patch(sheet, {"cropped": Surface(15, 21)}).image.rgba() == bytes(
        len(before)
    )
    return count + 2


def cached_geometry(rng):
    a = Surface(251, 127, bytearray(pixels(251, 127, rng)))
    b = Surface(210, 107, pixels(210, 107, rng)).to_webp(mode="compact")
    for f in ("nearest", "bilinear"):

        def commands():
            return (
                Batch(374, 299)
                .blit(a, -70, 18, rotate=3.5, filter=f)
                .blit(
                    b, 100, -13, size=(172, 204), rotate=-21.8, filter=f, blend="over"
                )
                .blit(
                    a,
                    59,
                    132,
                    crop=(13, 5, 157, 92),
                    rotate=311.75,
                    flip_y=True,
                    filter=f,
                    blend="over",
                    opacity=194,
                )
            )

        plain = commands().compile(sample_limit=0)
        planned = commands().compile()
        limit = planned.sample_bytes - 1
        assert limit > 0
        partial = commands().compile(sample_limit=limit)
        assert 0 < partial.sample_bytes <= limit
        fresh = commands()
        repaint = fresh.bind(Surface(*fresh.size), clear=(0, 0, 0, 0))
        direct = plain.bind(Surface(*plain.size), clear=(0, 0, 0, 0))
        assert fresh.sample_bytes == planned.sample_bytes
        assert plain.sample_bytes == 0
        for color in ((41, 7, 111, 250), (7, 8, 2, 0)):
            a.clear(color)
            expected = plain.render().rgba()
            assert planned.render().rgba() == partial.render().rgba() == expected
            assert repaint().rgba() == direct().rgba() == expected
        planned.reset()
        assert planned.sample_bytes == 0
    fail(Batch(1, 1).compile, sample_limit=-1)
    return 4


def bound_draws(rng):
    """Keep inputs alive independently of a batch, including through resets."""
    data = bytearray(pixels(43, 35, rng))
    src = Surface(43, 35, data)
    blob = Surface(9, 17, pixels(9, 17, rng)).to_webp()
    buf = bytearray(b"\xda" * (57 * 4 * 56))
    dst = Surface(54, 51, memoryview(buf)[1:], stride=57 * 4)
    original = dst.rgba()

    def build(src, blob):
        return (
            Batch(*dst.size)
            .blit(src, 4, 5, rotate=270, flip_y=True)
            .extend([(blob, 9, 11, 90)], blend="over")
            .blit(src, 22, -9, rotate=42, filter="bilinear", opacity=117, blend="over")
        )

    batch = build(src, blob).compile()
    color = (15, 19, 51, 0)
    paint = batch.bind(dst, clear=color)
    fail(batch.bind, Surface(14, 15))
    fail(batch.bind, Surface(*dst.size, original))
    fail(batch.bind, dst, clear=(0, 0, 0, 257))
    fail(paint, dst)
    with ThreadPoolExecutor(1) as pool:
        pool.submit(fail, batch.bind, dst).result()
        pool.submit(fail, paint).result()
    assert dst.rgba() == original
    expected = build(src, blob).render(clear=color).rgba()
    batch.reset().blit(Surface(1, 1))
    del batch
    release_workspace()
    gc.collect()
    assert paint() is dst and dst.rgba() == expected
    src.clear((191, 44, 219, 217))
    changed = build(src, blob).render(clear=color).rgba()
    assert expected != changed
    src.__init__(1, 1)
    del src, blob
    release_workspace()
    gc.collect()
    fail(data.extend, b"+")
    assert paint() is dst and dst.rgba() == changed
    assert buf[0] == 0xDA
    for row in range(dst.height):
        end = 1 + row * dst.stride + 4 * dst.width
        assert buf[end : end + 12] == b"\xda" * 12
    # Rebinding the Python object should never redirect a native write.
    dst.__init__(*dst.size)
    fail(paint)
    assert not any(dst.rgba())
    del paint
    gc.collect()
    data.extend(b"+")
    buf.extend(b"+")
    dst.clear(color)
    fail(Batch(*dst.size).blit(dst).bind(dst, clear=(0, 0, 0, 0)))
    assert Batch(*dst.size).bind(dst)().rgba() == bytes(color) * (54 * 51)
    assert Batch(*dst.size).bind(dst, clear=(0, 0, 0, 0))().rgba() == bytes(
        len(original)
    )
    return 13


def zero_base(rng, short):
    """Sample odd edges of streaming tiles on unaligned, padded surfaces."""
    sizes = [(16, 16), (39, 48), (33, 17), (65, 63), (4, 7), (123, 32)]
    count = 0
    for w, h in sizes[:2] if short else sizes:
        raw = pixels(w, h, rng)
        stride = 4 * w + 11
        src = Surface(w, h, memoryview(pack_rows(raw, w, h, stride))[1:], stride=stride)
        for angle, fx, fy in product((0, 90, 180, 270), (False, True), (False, True)):
            dw, dh = (h, w) if angle % 180 else (w, h)
            want = bytearray(dw * dh * 4)
            reference(
                want,
                (dw, dh),
                raw,
                (w, h),
                0,
                0,
                angle,
                fx,
                fy,
                (0, 0, w, h),
                255,
                True,
            )
            pitch = dw * 4 + 13
            memory = pack_rows(b"\xff" * len(want), dw, dh, pitch)
            target = Surface(dw, dh, memoryview(memory)[1:], stride=pitch)
            plan = Batch(dw, dh).blit(
                src, rotate=angle, flip_x=fx, flip_y=fy, blend="over"
            )
            assert plan.bind(target, clear=(0, 0, 0, 0))().rgba() == want
            assert memory == pack_rows(want, dw, dh, pitch)
            assert plan.render().rgba() == want
            count += 1
    return count


def staged_layers(rng, short):
    """Mix decoded pixels and compressed frames across two staging windows."""
    n = 137 if short else 2063
    frames = [Surface(w, h, pixels(w, h, rng)) for w, h in [(9, 8), (13, 11), (20, 15)]]
    blobs = [s.to_webp(threads=1) for s in frames]
    shape = (65, 56)
    color = (11, 33, 125, 179)
    expected = bytearray(bytes(color) * (shape[0] * shape[1]))
    plan = Batch(*shape, threads=8)
    for i in range(n):
        k = i % len(frames)
        frame = frames[k]
        x, y = rng.randrange(-3, 60), rng.randrange(-2, 53)
        angle, fx, fy = (i % 4) * 90, bool(i & 4), bool(i & 8)
        crop = (1, 1, frame.width - 1, frame.height - 2)
        over, opacity = bool(i % 11), (93, 229, 255)[i % 3]
        reference(
            expected,
            shape,
            frame.rgba(),
            frame.size,
            x,
            y,
            angle,
            fx,
            fy,
            crop,
            opacity,
            over,
        )
        plan.blit(
            frame if i % 5 == 0 else blobs[k],
            x,
            y,
            rotate=angle,
            flip_x=fx,
            flip_y=fy,
            crop=crop,
            opacity=opacity,
            blend="over" if over else "copy",
        )
    draw = plan.bind(Surface(*shape), clear=color)
    plan.reset()
    for _ in range(3):
        assert draw().rgba() == expected
    return n


def buffer_alignment():
    for w, h, stride in ((16, 16, 64), (64, 64, 256), (49, 57, 256)):
        for _ in range(8):
            target = Surface(w, h, stride=stride)
            assert target._view.data % 64 == 0
            assert len(target.pixels) == (h - 1) * stride + w * 4
            assert not any(target.pixels)
            assert target.clear((9, 127, 3, 0)).rgba() == bytes((9, 127, 3, 0)) * (
                w * h
            )
    src = Surface(64, 64, random.Random(8011).randbytes(64 * 64 * 4))
    for angle in (90, 180, 270):
        expected = src.transformed(rotate=angle).rgba()
        for offset in range(64):
            buf = bytearray(b"\xdd" * (64 * 64 * 4 + 64))
            target = Surface(64, 64, memoryview(buf)[offset:])
            target.blit(src, rotate=angle)
            assert buf == b"\xdd" * offset + expected + b"\xdd" * (64 - offset)
    return 3 * (64 + 8)


def invalid():
    s = Surface(2, 3)
    fail(Surface, 0, 1)
    fail(Surface, 3, 2, b"")
    fail(Surface, 8, 8, stride=31)
    fail(s.blit, s)
    fail(Batch(2, 3).blit(s).render, s, clear=(1, 2, 3, 4))
    assert s.rgba() == bytes(24)
    fail(Batch(2, 3).blit(s).render, Surface(1, 1))
    fail(Surface(2, 3, bytes(24)).clear)
    fail(s.blit, s, rotate=math.nan)
    fail(s.transformed, crop=(1, 2, 2, 3))
    fail(s.transformed, opacity=256)
    fail(s.transformed, filter="x")
    fail(s.blit, Surface(1, 1), extrude=1)
    fail(s.blit, Surface(1, 1), x=2**31)
    fail(WebP, s.to_webp(), max_pixels=5)
    fail(s.to_webp, mode="lossy", quality=101)
    fail(s.to_webp, mode="compact", quality=60)
    fail(s.to_webp, mode="lossy", quality=True)
    fail(pack, {"x": s}, max_size=(2, 2))
    fail(pack, {"x": s}, strategy="unknown")
    fail(pack, {})
    fail(s.clear, (1, 2, 3))
    fail(Batch, 1, 2, threads=17)
    assert Batch(2, 3).blit(s, -(2**31), 2**31 - 1).render().rgba() == s.rgba()
    b = bytearray(16)
    p = Batch(2, 2).blit(Surface(2, 2, b))
    fail(b.extend, b"X")
    p.reset()
    b.extend(b"X")


def export_checks(lossy_only=False):
    # A view with both an unaligned base and row padding should encode
    # exactly like its packed copy. Compositing a VP8 source must sample the
    # same pixels as explicitly decoding the source before drawing.
    backing = bytearray(random.Random(83).randbytes(205 * 37))
    view = Surface(49, 37, memoryview(backing)[1:], stride=205).view((3, 5, 43, 29))
    packed = Surface(43, 29, view.rgba())
    for mode, quality in product(("lossy", "lossy-compact"), (0, 75, 100)):
        blob = view.to_webp(mode=mode, quality=quality)
        assert blob == packed.to_webp(mode=mode, quality=quality, threads=1)
        with qs._webp.Codec() as codec:
            assert blob == codec.encode(view.rgba(), 43, 29, mode=mode, quality=quality)
        decoded = Surface.from_webp(blob)
        assert decoded.rgba()[3::4] == view.rgba()[3::4]
        for angle in (0, 90, 153):
            cmd = dict(rotate=angle, opacity=178)
            a = Batch(61, 58).blit(blob, 3, 7, **cmd).render()
            b = Batch(61, 58).blit(decoded, 3, 7, **cmd).render()
            assert a.rgba() == b.rgba()
    table = bytes(255 - i for i in range(256))
    mapped = view.to_webp(mode="lossy", alpha_lut=table)
    assert mapped == packed.to_webp(mode="lossy", alpha_lut=table)
    target = bytearray(len(mapped) + 2)
    size = view.to_webp_into(memoryview(target)[1:-1], mode="lossy", alpha_lut=table)
    assert size == len(mapped) and target == b"\0" + mapped + b"\0"
    try:
        view.to_webp_into(backing)
    except ValueError as exc:
        assert "overlap" in str(exc)
    else:
        raise AssertionError("Overlapping sheet output accepted")
    assert Surface.from_webp(mapped).rgba()[3::4] == view.rgba()[3::4].translate(table)
    exact = view.to_webp(mode="lossy")
    assert Surface.from_webp(exact).rgba()[3::4] == view.rgba()[3::4]
    atlas = qs.pack({"test": view})
    mapped, metadata = atlas.export(mode="lossy-compact", alpha_levels=2)
    assert metadata == atlas.metadata_json()
    assert set(Surface.from_webp(mapped).rgba()[3::4]) == {0, 255}
    names = (
        "",
        "hero",
        'frame "3"/b\\ack',
        "\x00\n\r\b\f\t\x1f\x7f",
        "Добро утро",
        "松🌲",
        "e\u0301",
        "é",
        "\ud800",
        "\udc00",
        "tile_" + "x" * 12345,
    )
    rng = random.Random(51081)
    sprites = {}
    for i, name in enumerate(names):
        w, h = 2 * i + 5, 24 - i
        image = Surface(w, h).clear((123, 17, 81, 0))
        if i:
            image.view((1, 2, w - 3, h - 4)).clear(tuple(rng.randbytes(3)) + (i,))
        sprites[name] = image
    checks = 0
    for trim, rotate in product((False, True), repeat=2):
        atlas = pack(sprites, trim=trim, allow_rotate=rotate)
        obj = atlas.metadata()
        answer = json.dumps(obj, separators=(",", ":")).encode("ascii")
        for mode in () if lossy_only else ("fast", "compact"):
            blob, buf = atlas.export(mode=mode, threads=1)
            assert buf == answer == atlas.metadata_json()
            assert blob == atlas.image.to_webp(mode=mode, threads=1)
            for value in (buf, bytearray(buf), buf.decode(), obj):
                copy = qs.Atlas.from_metadata(blob, value)
                assert copy.metadata_json() == answer
                assert copy.image.rgba() == atlas.image.rgba()
                for key in names:
                    assert copy.extract(key).rgba() == atlas.extract(key).rgba()
                checks += 1
        for mode in ("lossy", "lossy-compact"):
            blob, buf = atlas.export(mode=mode, quality=87)
            assert buf == answer
            assert blob == atlas.image.to_webp(mode=mode, quality=87, threads=1)
            copy = qs.Atlas.from_metadata(blob, buf)
            for key in names:
                assert copy.extract(key).rgba()[3::4] == atlas.extract(key).rgba()[3::4]
            checks += 1
        public = qs.Atlas(atlas.image, dict(atlas.frames))
        assert public.metadata_json() == answer
    if lossy_only:
        return checks
    # Exercise all decimal widths, including the largest allowed coordinate.
    frames = {}
    for w in (1, 9, 10, 99, 100, 999, 1000, 9999, 10000, 16384):
        frames[str(w)] = dict(
            rect=[16384 - w, 0, w, 1],
            rotated=True,
            original_size=[1, 16384],
            source_rect=[0, 16384 - w, 1, w],
        )
    obj = dict(width=16384, height=1, frames=frames)
    atlas = qs.Atlas.from_metadata(Surface(16384, 1), obj)
    assert atlas.metadata_json() == json.dumps(obj, separators=(",", ":")).encode()
    fail(qs.Atlas.from_metadata, atlas.image, b"[1]")
    fail(qs.Atlas.from_metadata, atlas.image, b"{")
    writer = getattr(getattr(qs._collect, "__self__", None), "write_json", None)
    if writer:
        assert writer((), b"", 3, 5) == b'{"width":3,"height":5,"frames":{}}'
        fail(writer, ('"a"',), b"", 1, 1)
        fail(writer, (42,), bytes(44), 1, 1)
        fail(writer, ('"a"',), b"\xff" * 44, 1, 1)
        fail(writer, (), b"", 16385, 1)
    return checks


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--short", action="store_true")
    parser.add_argument(
        "--lossy-only", action="store_true", help="check VP8 sprite export and import"
    )
    parser.add_argument("--require-accelerator", action="store_true")
    parser.add_argument("--json", type=Path)
    opt = parser.parse_args()
    if not __debug__:
        parser.error("Run with assertions enabled")
    if opt.require_accelerator and not (
        getattr(getattr(qs._collect, "__self__", None), "frames", None)
        and getattr(qs._collect.__self__, "write_json", None)
        and qs._bound_renderer()
    ):
        parser.error("Missing CPython batch accelerator")
    if opt.lossy_only:
        checks = export_checks(lossy_only=True)
        print(
            f"Verified both VP8 presets on strided surfaces and {checks} atlas exports."
        )
        return
    rng = random.Random(441892)
    report = {
        "buffer_alignment": buffer_alignment(),
        "orthogonal": turns(rng, opt.short),
        "alpha_pairs": all_alpha(rng),
        "scaled_and_rotated": transforms(rng),
        "sampled_transforms": sampled_transforms(random.Random(994091), opt.short),
        "atlases_and_rotated_frames": atlases(rng, opt.short),
        "overlapping_layers": batches(rng, opt.short),
        "bulk_lists": extend_checks(rng),
        "backgrounds": clear_checks(rng),
        "layouts": layouts(rng),
        "patches": patch_checks(random.Random(194423)),
        "named_placements": atlas_draws(random.Random(9135)),
        "frame_transforms": frame_transforms(random.Random(51738), opt.short),
        "trim_bounds": bounds_checks(random.Random(233983), opt.short),
        "stripe_order": ordered_rows(random.Random(32498)),
        "cached_geometry": cached_geometry(rng),
        "bound_draws": bound_draws(random.Random(1122)),
        "exports": export_checks(),
        "staged_layers": staged_layers(random.Random(251438), opt.short),
        "zero_base": zero_base(random.Random(5291), opt.short),
        "direct_binding": qs._bound_renderer() is not None,
        "accelerated": qs._collect is not None,
    }
    if qs._collect is not None:
        native = qs._collect
        try:
            qs._collect = None
            report["fallback_lists"] = extend_checks(rng)
            report["fallback_layouts"] = layouts(rng)
            report["fallback_patches"] = patch_checks(random.Random(11237))
            report["fallback_placements"] = atlas_draws(random.Random(41191))
            report["fallback_frame_transforms"] = frame_transforms(
                random.Random(51738), True
            )
            report["fallback_bound_draws"] = bound_draws(random.Random(1122))
            report["fallback_exports"] = export_checks()
        finally:
            qs._collect = native
    invalid()
    release_workspace()
    print("All sprite checks passed", report)
    if opt.json:
        opt.json.write_text(json.dumps(report, indent=2) + "\n")


if __name__ == "__main__":
    main()
