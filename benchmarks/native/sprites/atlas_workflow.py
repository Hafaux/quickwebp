"""Build, save and reload rectangular game sheets, including their JSON maps."""

import argparse
import ctypes as C
import hashlib
import io
import json
import platform
import random
import sys
import time
from pathlib import Path
from statistics import median

import bench as codecs
import cv2
import numpy as np
import sprite_bench as bench
from PIL import Image
from quicksprites import Atlas, Batch, Surface, arrange, pack
from quickwebp import Codec
from transform_bench import reference as resample

SEEDS = bench.SEEDS


def dataset(side, across, seed):
    """Use independently sized rectangles. Blank margins contain hidden RGB."""
    rng = random.Random(seed)
    big = side * 5 // 4
    frames, _, _ = bench.generate(big, across, "turn", seed)
    data = {}
    for i, (rgba, *_) in enumerate(frames):
        w, h = rng.randint(side // 2, big), rng.randint(side // 2, big)
        x, y = (big - w) // 2, (big - h) // 2
        a = np.ascontiguousarray(rgba[y : y + h, x : x + w])
        a[:1, :, 3] = a[-1:, :, 3] = a[:, :1, 3] = a[:, -1:, 3] = 0
        data[f"pick-up-{i:04d}"] = Surface(w, h, a)
    return data


def edge_pixels(tile):
    w, h = tile.size
    out = Image.new("RGBA", (w + 2, h + 2))
    out.paste(tile, (1, 1))
    out.paste(tile.crop((0, 0, 1, h)), (0, 1))
    out.paste(tile.crop((w - 1, 0, w, h)), (w + 1, 1))
    out.paste(out.crop((0, 1, w + 2, 2)), (0, 0))
    out.paste(out.crop((0, h, w + 2, h + 1)), (0, h + 1))
    return out


def materialize(atlas):
    return atlas.image.to_webp(), json.dumps(
        atlas.metadata(), separators=(",", ":")
    ).encode()


def control(inputs, size, metadata, use_quick, codec, manifest):
    """Give the control the final layout, including all positions, for free."""
    dst = Image.new("RGBA", size)
    for name, f in metadata["frames"].items():
        blob = inputs[name]
        if use_quick:
            w, h, rgba = codec.decode(blob)
            tile = Image.frombuffer("RGBA", (w, h), rgba, "raw", "RGBA", 0, 1)
        else:
            tile = Image.open(io.BytesIO(blob)).convert("RGBA")
        if f["rotated"]:
            tile = tile.transpose(Image.Transpose.ROTATE_270)
        x, y, w, h = f["rect"]
        dst.paste(edge_pixels(tile), (x - 1, y - 1))
    if use_quick:
        data = codec.encode(dst.tobytes(), *size)
    else:
        stream = io.BytesIO()
        dst.save(stream, "WEBP", lossless=True, method=0, exact=True)
        data = stream.getvalue()
    return data, manifest.tobytes()


def opencv_control(inputs, size, metadata, codec, manifest):
    dest = np.empty((size[1], size[0], 4), dtype=np.uint8)
    sheet = Surface(*size, dest)

    def run():
        dest.fill(0)
        for key, f in metadata["frames"].items():
            width, height, rgba = codec.decode(inputs[key])
            tile = np.frombuffer(rgba, np.uint8).reshape(height, width, 4)
            if f["rotated"]:
                tile = cv2.rotate(tile, cv2.ROTATE_90_CLOCKWISE)
            x, y, w, h = f["rect"]
            cv2.copyMakeBorder(
                tile,
                1,
                1,
                1,
                1,
                cv2.BORDER_REPLICATE,
                dst=dest[y - 1 : y + h + 1, x - 1 : x + w + 1],
            )
        return sheet.to_webp(), manifest.tobytes()

    return run


class Tile(C.Structure):
    _fields_ = [("data", C.c_char_p), ("size", C.c_size_t)] + [
        (k, C.c_int) for k in ("x", "y", "w", "h", "rotated")
    ]


class NativeSheet:
    """Prepared layout, persistent decoder per worker, one scratch tile each."""

    def __init__(self, jobs, buffers, manifest, dec, mode, enc, level, method, count):
        self.draw = C.CDLL(str((bench.ROOT / "controls.dylib").resolve())).measure_sheet
        i, p = C.c_int, C.c_void_p
        self.draw.argtypes = [i, i, i, p, p, p, i, C.c_size_t, p, i, i, p]
        self.draw.restype = i
        self.enc = codecs.Codec(enc, level, 0)
        self.decoders = [codecs.Codec(dec, mode, 1) for _ in range(count)]
        handles = (p * count)(*(d.ctx for d in self.decoders))
        w, h, out, slot, scratch = buffers
        for d in self.decoders:
            # Retain borrowed input and output buffers through WPD shutdown.
            d._borrow = jobs, scratch
        self.params = (
            method,
            count,
            mode,
            dec.decode_image,
            handles,
            jobs,
            len(jobs),
            slot,
            out,
            w,
            h,
            scratch,
        )
        self.sheet = w, h, out
        self.manifest = manifest

    def __call__(self):
        if self.draw(*self.params):
            raise RuntimeError("The fixed-layout native assembler failed")
        return self.enc.encode(self.sheet, copy=True), self.manifest.tobytes()


def controls(blobs, size, metadata, manifest):
    order = list(metadata["frames"].items())
    if len(order) <= 24:
        # Give the native controls the same largest-first schedule.
        order.sort(
            key=lambda kv: (
                -(
                    len(blobs[kv[0]]) // 2
                    + (kv[1]["original_size"][0] * kv[1]["original_size"][1]) // 4
                )
            )
        )
    jobs = (Tile * len(blobs))(
        *(
            Tile(
                blobs[k],
                len(blobs[k]),
                *f["rect"][:2],
                *f["original_size"],
                f["rotated"],
            )
            for k, f in order
        )
    )
    w, h = size
    counts = (1, 4, 8, 12)
    slot = 4 * max(op.w * op.h for op in jobs)
    buffers = (
        w,
        h,
        C.create_string_buffer(4 * w * h),
        slot,
        C.create_string_buffer(max(counts) * slot),
    )
    ours, stock, rust = codecs.tuned, codecs.stock, codecs.challengers
    return {
        f"{label} {count} fixed layout": NativeSheet(
            jobs, buffers, manifest, dec, mode, enc, level, method, count
        )
        for label, dec, mode, enc, level, method in (
            ("QuickWebP + vImage", ours, 0, ours, 0, 0),
            ("QuickWebP + libyuv", ours, 0, ours, 0, 1),
            ("WPD + vImage + WLL", stock, 2, stock, 0, 0),
            ("WPD + libyuv + WLL", stock, 2, stock, 0, 1),
            ("WLL + vImage", stock, 0, stock, 0, 0),
            ("WPD + vImage + image-webp", stock, 2, rust, 1, 0),
            ("libwebp z0 + vImage", stock, 1, stock, 1, 0),
        )
        for count in counts
    }


def run_case(side, across, rounds, seeds, seed):
    inputs = dataset(side, across, seed)
    webps = {key: s.to_webp(threads=1) for key, s in inputs.items()}
    resident = arrange(inputs)
    raw = resident.render()
    size = raw.image.size
    rgba = raw.image.rgba()
    metadata = raw.metadata()
    # All fixed-layout controls may reuse the completed map. Charge only
    # for returning a fresh copy. The full QuickSprites call must construct it.
    manifest = memoryview(json.dumps(metadata, separators=(",", ":")).encode())
    reference = Image.new("RGBA", size)
    occupied = np.zeros((size[1], size[0]), np.uint8)
    for name, s in inputs.items():
        frame = raw.frames[name]
        assert s.rgba() == raw.extract(name).rgba()
        x, y, w, h = frame.rect
        assert x >= 2 and y >= 2 and x + w + 2 <= size[0] and y + h + 2 <= size[1]
        rect = occupied[y - 2 : y + h + 2, x - 2 : x + w + 2]
        assert not rect.any()
        rect.fill(1)
        tile = Image.frombytes("RGBA", s.size, s.rgba())
        if frame.rotated:
            tile = tile.transpose(Image.Transpose.ROTATE_270)
        reference.paste(edge_pixels(tile), (x - 1, y - 1))
    assert reference.tobytes() == rgba
    pinned = arrange(webps)
    output = Surface(*size)
    codec = Codec()
    # One rotated frame, if available. Before and after timing, deliberately
    # erase its stored pixels and edge gutter to catch incomplete refreshes.
    name = next((k for k in inputs if raw.frames[k].rotated), next(iter(inputs)))
    frame = raw.frames[name]
    dirty = (frame.x - 1, frame.y - 1, frame.width + 2, frame.height + 2)
    patch_raw = {name: inputs[name]}
    patch_webp = {name: webps[name]}
    pil_src = Image.frombytes("RGBA", inputs[name].size, inputs[name].rgba())
    pil_dst = reference.copy()

    def pillow_patch():
        src = (
            pil_src.transpose(Image.Transpose.ROTATE_270) if frame.rotated else pil_src
        )
        pil_dst.paste(edge_pixels(src), dirty[:2])
        return pil_dst

    # Recreate an overlapping scene with the same sprites drawn in a new
    # order and orientation. Check against a second render from the separate
    # upright inputs using the independent integer blend reference.
    placements = []
    independent = []
    live = []
    for i, (scene_name, source) in enumerate(inputs.items()):
        x, y = (i % across) * side // 2, (i // across) * side // 2
        q = (i * 17 + 2) % 4
        placements.append((scene_name, x, y, q * 90))
        live.append((source, x, y, q * 90))
        art = np.frombuffer(source.rgba(), np.uint8).reshape(
            source.height, source.width, 4
        )
        independent.append((art, x, y, q))
    extent = side * (across // 2 + 2)
    scene = bench.expected(independent, extent, True).tobytes()
    reused = Surface(extent, extent)
    standalone = Batch(extent, extent).extend(live, blend="over").compile()
    from_sheet = raw.draw_many(Batch(extent, extent), placements).compile()

    # Build a second scene from *trimmed* art at non-integer angles. Check
    # against the independent sampler and blend from the upright originals.
    # Neighboring extruded pixels must never bleed through a cutout edge.
    trimmed = pack(inputs, trim=True)
    spun = []
    free_scene = np.zeros((extent, extent, 4), np.uint8)
    for i, ((pixels, x, y, _), (key, *_)) in enumerate(
        zip(independent, placements, strict=True)
    ):
        angle = (13.375, -27.5, 46.25, 115.875)[i % 4]
        spun.append((key, x, y, angle))
        h, w = pixels.shape[:2]
        rotated, _ = resample(pixels, w, h, angle, True)
        rh, rw = rotated.shape[:2]
        bench.over(rotated, free_scene[y : y + rh, x : x + rw])
    free_scene = free_scene.tobytes()

    def named_angles():
        return trimmed.draw_many(Batch(extent, extent), spun, filter="bilinear")

    def upright_angles(extract):
        copies = [
            (trimmed.extract(k) if extract else inputs[k], x, y, a)
            for k, x, y, a in spun
        ]
        return Batch(extent, extent).extend(copies, filter="bilinear", blend="over")

    saved = named_angles().compile()
    ordinary = upright_angles(False).compile()

    def dynamic_scene():
        # Include command translation each time. Reuse the output buffer.
        batch = raw.draw_many(Batch(extent, extent), placements)
        return batch.render(reused, clear=bench.CLEAR)

    def compare():
        result = pack(inputs)
        return result.image, result.metadata()

    paint = pinned.bind(output)
    methods = {
        "scene fresh names": dynamic_scene,
        "scene reused names": from_sheet.bind(reused, clear=bench.CLEAR),
        "scene separate sources": standalone.bind(reused, clear=bench.CLEAR),
        "angled fresh names": lambda: named_angles().render(reused, clear=bench.CLEAR),
        "angled fresh extracts": lambda: upright_angles(True).render(
            reused, clear=bench.CLEAR
        ),
        "angled reused names": saved.bind(reused, clear=bench.CLEAR),
        "angled separate sources": ordinary.bind(reused, clear=bench.CLEAR),
        "choose positions": lambda: arrange(inputs),
        "patch one raw": lambda: resident.patch(raw, patch_raw),
        "patch one WebP": lambda: resident.patch(raw, patch_webp),
        "Pillow patch one raw": pillow_patch,
        "reuse raw layout": resident.bind(output),
        "build raw sheet": lambda: pack(inputs),
        "build raw sheet + map": compare,
        "reuse WebP layout": paint,
        "build from WebPs": lambda: pack(webps),
        "QuickSprites complete": lambda: pack(webps).export(),
        "QuickSprites reused": lambda: (paint().image.to_webp(), manifest.tobytes()),
        "QuickSprites Python JSON": lambda: materialize(pack(webps)),
        "QuickWebP + OpenCV fixed layout": opencv_control(
            webps, size, metadata, codec, manifest
        ),
        "Pillow fixed layout": lambda: control(
            webps, size, metadata, False, codec, manifest
        ),
        "QuickWebP + Pillow fixed layout": lambda: control(
            webps, size, metadata, True, codec, manifest
        ),
        **controls(webps, size, metadata, manifest),
    }

    def verify(key, fn):
        if key.startswith("angled "):
            assert fn().rgba() == free_scene, key
            return None
        if key.startswith("scene "):
            assert fn().rgba() == scene
            return None
        if key == "Pillow patch one raw":
            x, y, w, h = dirty
            pil_dst.paste((72, 0, 9, 147), (x, y, x + w, y + h))
            assert fn().tobytes() == rgba
            return None
        if key.startswith("patch one"):
            raw.image.view(dirty).clear((72, 0, 9, 147))
        result = fn()
        count = None
        if key == "choose positions":
            result = result.render()
        if isinstance(result, tuple):
            sheet, info = result
            if isinstance(sheet, bytes):
                count = len(sheet)
                # Independent decoder outside the clock.
                assert Image.open(io.BytesIO(sheet)).convert("RGBA").tobytes() == rgba
                assert info == manifest, key
                info = json.loads(info)
            result = Atlas.from_metadata(sheet, info)
        assert metadata == result.metadata()
        assert rgba == result.image.rgba()
        return count

    times = {}
    for k, f in methods.items():
        b = verify(k, f)
        start = time.perf_counter_ns()
        f()
        loops = max(1, min(48, round(3000000 / max(1, time.perf_counter_ns() - start))))
        times[k] = dict(bytes=b, loops=loops, passes=[])
    for runseed in seeds:
        order = list(methods)
        rng = random.Random(runseed)
        for t in times.values():
            t["passes"].append([])
        for _ in range(rounds):
            rng.shuffle(order)
            for k in order:
                row = times[k]
                call = methods[k]
                loops = row["loops"]
                start = time.perf_counter_ns()
                for _ in range(loops):
                    call()
                row["passes"][-1].append(
                    (time.perf_counter_ns() - start) * 1e-6 / loops
                )
    for k, t in times.items():
        assert t["bytes"] == verify(k, methods[k])
        t["ms"] = median(median(x) for x in t["passes"])
    codec.close()
    print(
        len(inputs),
        size,
        [(k, round(v["ms"], 4)) for k, v in times.items()],
        flush=True,
    )
    return dict(
        side=side,
        across=across,
        seed=seed,
        frames=len(inputs),
        sheet=size,
        scene_side=extent,
        scene_rgba=hashlib.sha256(scene).hexdigest(),
        angled_rgba=hashlib.sha256(free_scene).hexdigest(),
        angled_map_bytes=saved.sample_bytes,
        trimmed_rotated=sum(f.rotated for f in trimmed.frames.values()),
        patch=dict(name=name, rect=frame.rect, rotated=frame.rotated),
        rotated=sum(f.rotated for f in raw.frames.values()),
        padded_occupancy=float(occupied.mean()),
        rgba=hashlib.sha256(rgba).hexdigest(),
        map_sha256=hashlib.sha256(
            json.dumps(metadata, sort_keys=True).encode()
        ).hexdigest(),
        times=times,
    )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--rounds", type=int, default=5)
    parser.add_argument("--short", action="store_true")
    args = parser.parse_args()
    if not __debug__:
        parser.error("Enable assertions for pixel checks")
    cases = [(16, 6)] if args.short else [(16, 32), (64, 16), (256, 4)]
    seeds = SEEDS[:1] if args.short else SEEDS
    files = [
        Path(__file__),
        Path("benchmarks/native/sprites/sprite_bench.py"),
        Path("benchmarks/native/sprites/sprite_controls.c"),
        Path("benchmarks/native/sprites/transform_bench.py"),
        bench.ROOT / "controls.dylib",
        Path("bindings/python/quicksprites.py"),
        Path(".cache/quicksprites.dylib"),
        Path(".cache/tuned.dylib"),
        Path(".cache/stock.dylib"),
        Path("benchmarks/native/challengers/target/release/libchallengers.dylib"),
    ]
    if Path(".cache/_qs_collect.abi3.so").is_file():
        files.append(Path(".cache/_qs_collect.abi3.so"))
    results = dict(
        python=sys.version.split()[0],
        platform=platform.platform(),
        pillow=Image.__version__,
        opencv=cv2.__version__,
        sources={p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in files},
        rounds=args.rounds,
        seeds=seeds,
        cases=[],
    )
    for side, across in cases:
        row = run_case(side, across, args.rounds, seeds, 7712301 + side)
        results["cases"].append(row)
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(results, indent=2) + "\n")


if __name__ == "__main__":
    main()
