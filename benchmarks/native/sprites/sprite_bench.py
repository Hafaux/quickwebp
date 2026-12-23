"""Interleave CPU sprite draws and compare full RGBA output against integer math."""

import argparse
import ctypes as C
import hashlib
import io
import json
import os
import platform
import random
import sys
import time
from dataclasses import dataclass
from importlib.metadata import version
from pathlib import Path
from statistics import median

import numpy as np
from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "bindings/python"))
from quicksprites import Batch, Surface, WebP
from quickwebp import Codec

ROOT = Path(".work/sprites")
SEEDS = (61493, 411013, 225103)
CLEAR = (0, 0, 0, 0)


def digest(s):
    return hashlib.sha256(s).hexdigest()


def generate(side, across, kind, seed):
    """Distinct straight RGBA frames with opaque centers, soft edges and hidden RGB."""
    rng = np.random.default_rng(seed)
    y, x = np.mgrid[:side, :side]
    n = across**2
    mask = kind in ("layers", "over", "webp_layers")
    overlap = kind in ("layers", "webp_layers")
    dim = side * (across // 2 + 1 if overlap else across)
    frames = []
    for i in range(n):
        xx = 2 * x / side - 1 + rng.uniform(-0.12, 0.12)
        yy = 2 * y / side - 1 + rng.uniform(-0.12, 0.12)
        d = xx * xx + yy * yy if i % 2 else np.abs(xx) + np.abs(yy)
        a = np.uint8(np.clip((0.8 - d) * rng.integers(2, 12) * 255, 0, 255))
        if i % 4 == 0:
            a = np.uint8(a * 0.6)
        rgba = np.empty((side, side, 4), np.uint8)
        colors = rng.integers(0, 256, (3, 3))
        rgba[:, :, :3] = colors[(x * 3 // side + y * 3 // side) % 3]
        rgba[:, :, 0] += np.uint8(x * 101 // side)
        rgba[:, :, 1] += np.uint8(y * 79 // side)
        rgba[:, :, 3] = a
        tx = (i % across) * side
        ty = (i // across) * side
        if overlap:
            tx, ty = tx // 2, ty // 2
        q = 0 if kind in ("copy", "over") else int(rng.integers(0, 4))
        frames.append((rgba, tx, ty, q))
    return frames, dim, mask


def over(s, d):
    src = s.astype(np.uint32)
    dst = d.astype(np.uint32)
    a = src[:, :, 3]
    b = dst[:, :, 3] * (255 - a)
    den = a * 255 + b
    rgb = src[:, :, :3] * (255 * a[:, :, None]) + dst[:, :, :3] * b[:, :, None]
    safe = np.maximum(1, den)[:, :, None]
    blended = (rgb + safe // 2) // safe
    d[:, :, :3] = np.where((a == 0)[:, :, None], dst[:, :, :3], blended)
    d[:, :, 3] = (den + 127) // 255


def expected(frames, dim, blend):
    result = np.zeros((dim, dim, 4), np.uint8)
    for arr, x, y, q in frames:
        src = np.rot90(arr, -q)
        dst = result[y : y + len(src), x : x + len(src[0])]
        if blend:
            over(src, dst)
        else:
            dst[:] = src
    return result


@dataclass
class Method:
    run: object
    read: object


def input_hash(pinned):
    return digest(b"".join(hashlib.sha256(d).digest() for d in pinned))


def encoded_frames(frames):
    with Codec(threads=1) as codec:
        return tuple(
            codec.encode(s.tobytes(), s.shape[1], s.shape[0]) for s, *_ in frames
        )


def quick(
    frames,
    dim,
    blend,
    workers,
    rebuild=False,
    encoded=False,
    pinned=None,
    *,
    bound=True,
):
    mode = "over" if blend else "copy"
    sources = []
    for arr, x, y, q in frames:
        surface = Surface(arr.shape[1], arr.shape[0], arr)
        sources.append((surface, x, y, 90 * q))
    if encoded:
        coded = pinned if pinned is not None else encoded_frames(frames)
        sources = [
            (blob, x, y, q) for blob, (_, x, y, q) in zip(coded, sources, strict=True)
        ]

    def make():
        b = Batch(dim, dim, threads=workers)
        return b.extend(sources, blend=mode).compile()

    clear = CLEAR if blend else None
    if rebuild:

        def paint():
            return make().render(clear=clear)
    else:
        b = make()
        buf = Surface(dim, dim)
        if bound:
            paint = b.bind(buf, clear=clear)
        else:

            def paint():
                return b.render(buf, clear=clear)

    if encoded:
        return Method(
            lambda: paint().to_webp(threads=workers),
            lambda output: WebP(output).decode().rgba(),
        )
    return Method(paint, lambda output: output.rgba())


class Position(C.Structure):
    _fields_ = [("src", C.c_void_p), ("x", C.c_int), ("y", C.c_int), ("q", C.c_int)]


class Tile(C.Structure):
    _fields_ = [
        ("data", C.c_void_p),
        ("n", C.c_size_t),
        ("x", C.c_int),
        ("y", C.c_int),
        ("turns", C.c_int),
    ]


class ParallelWebP:
    """Use persistent decoder sessions and compare several CPU budgets.

    The bridge decodes packed frames. With distinct placements each worker
    rotates from scratch to the final sheet. Overlapping layers are staged
    together, rotated and then blended in order by horizontal bands.
    """

    def __init__(
        self,
        frames,
        dim,
        workers,
        library,
        decode_mode,
        encoder,
        level,
        method,
        pinned,
        buffers,
    ):
        self.library = library
        self.encoder = encoder
        self.level = level
        self.side = len(frames[0][0])
        self.dim = dim
        self.workers = workers
        self.mode = decode_mode
        self.method = method
        self.ctx = []
        self.enc = None
        self.draw = C.CDLL(str((ROOT / "controls.dylib").resolve())).measure_open
        pi, pv = C.c_int, C.c_void_p
        self.draw.argtypes = [pi, pi, pi, pv, pv, pv, pi, pi, pv, pi, pv]
        self.draw.restype = pi
        self.output, self.scratch = buffers
        self.pinned = pinned
        self.ops = (Tile * len(frames))(
            *(
                Tile(C.cast(data, pv), len(data), x, y, q)
                for data, (_, x, y, q) in zip(self.pinned, frames, strict=True)
            )
        )
        for _ in range(workers):
            c = library.create(1)
            if not c:
                raise MemoryError()
            self.ctx.append(c)
        self.decoders = (pv * workers)(*self.ctx)
        self.enc = encoder.create(0 if not level else 2)
        if not self.enc:
            raise MemoryError()

    def __del__(self):
        # WPD can retain a borrow through the end of the session.
        for c in getattr(self, "ctx", ()):
            self.library.destroy(c)
        if getattr(self, "enc", None):
            self.encoder.destroy(self.enc)

    def __call__(self):
        status = self.draw(
            self.method,
            self.workers,
            self.mode,
            self.library.decode_image,
            self.decoders,
            self.ops,
            len(self.ops),
            self.side,
            self.output,
            self.dim,
            self.scratch,
        )
        if status:
            raise ValueError("A pipeline control could not decode a frame")
        ptr = C.c_void_p()
        n = self.encoder.encode_image(
            self.enc, self.level, self.output, self.dim, self.dim, C.byref(ptr)
        )
        if not n:
            raise ValueError("A pipeline control could not encode the sheet")
        try:
            return C.string_at(ptr, n)
        finally:
            self.encoder.release_image(self.level, ptr)


def native(frames, dim, blend, method, workers):
    fn = C.CDLL(str((ROOT / "controls.dylib").resolve())).measure_draw
    fn.restype = C.c_int
    fn.argtypes = [
        C.c_int,
        C.c_int,
        C.c_int,
        C.c_void_p,
        C.c_int,
        C.c_int,
        C.c_void_p,
        C.c_int,
        C.c_int,
        C.c_void_p,
    ]
    data = [
        np.ascontiguousarray(s[:, :, [3, 0, 1, 2]]) if blend else s for s, *_ in frames
    ]
    positions = (Position * len(frames))(
        *(
            Position(s.ctypes.data, x, y, q)
            for s, (_, x, y, q) in zip(data, frames, strict=True)
        )
    )
    out = np.zeros((dim, dim, 4), np.uint8)
    side = len(data[0])
    scratch = C.create_string_buffer(4 * workers * side**2 if blend else 1)
    addr = out.ctypes.data

    def draw():
        err = fn(
            method, workers, blend, positions, len(data), side, addr, dim, dim, scratch
        )
        if err:
            raise ValueError((method, err))
        return out

    return Method(
        draw, lambda out: (out[:, :, [1, 2, 3, 0]] if blend else out).tobytes()
    )


def pillow(frames, dim, blend, encoded=False, hybrid=False, pinned=None):
    turns = (
        None,
        Image.Transpose.ROTATE_270,
        Image.Transpose.ROTATE_180,
        Image.Transpose.ROTATE_90,
    )
    data = [(Image.fromarray(s), (x, y), turns[q]) for s, x, y, q in frames]
    dst = Image.new("RGBA", (dim, dim))
    if not encoded:

        def draw():
            if blend:
                dst.paste(CLEAR, (0, 0, dim, dim))
            for s, pos, q in data:
                if q is not None:
                    s = s.transpose(q)
                if blend:
                    dst.alpha_composite(s, pos)
                else:
                    dst.paste(s, pos)
            return dst

        return Method(draw, lambda d: d.tobytes())
    codec = Codec()
    coded = pinned if pinned is not None else encoded_frames(frames)
    data = [(blob, pos, q) for blob, (_, pos, q) in zip(coded, data, strict=True)]

    def pipeline():
        if blend:
            dst.paste(CLEAR, (0, 0, dim, dim))
        for data_in, pos, q in data:
            if hybrid:
                w, h, rgba = codec.decode(data_in)
                s = Image.frombuffer("RGBA", (w, h), rgba, "raw", "RGBA", 0, 1)
            else:
                s = Image.open(io.BytesIO(data_in)).convert("RGBA")
            s = s if q is None else s.transpose(q)
            if blend:
                dst.alpha_composite(s, pos)
            else:
                dst.paste(s, pos)
        if hybrid:
            return codec.encode(dst.tobytes(), dim, dim)
        out = io.BytesIO()
        dst.save(out, "WEBP", lossless=True, method=0, exact=True)
        return out.getvalue()

    return Method(pipeline, lambda data: bytes(codec.decode(data)[2]))


def array_method(frames, dim, opencv):
    dst = np.zeros((dim, dim, 4), np.uint8)
    views = [(s, dst[y : y + len(s), x : x + len(s)], q) for s, x, y, q in frames]
    if opencv:
        import cv2

        def draw():
            for s, d, q in views:
                if q:
                    cv2.rotate(s, q - 1, dst=d)
                else:
                    cv2.copyTo(s, None, d)
            return dst
    else:
        views = [(np.rot90(s, -q), d) for s, d, q in views]

        def draw():
            for s, d in views:
                np.copyto(d, s)
            return dst

    return Method(draw, lambda d: d.tobytes())


def skia_method(frames, dim, blend):
    import skia

    out = np.zeros((dim, dim, 4), np.uint8)
    rgba = skia.kRGBA_8888_ColorType
    alpha = skia.kUnpremul_AlphaType
    surface = skia.Surface.MakeRasterDirect(
        skia.ImageInfo.Make(dim, dim, rgba, alpha), out
    )
    if surface is None:
        raise ValueError("Unpremultiplied surface unavailable")
    canvas = surface.getCanvas()
    recorder = skia.PictureRecorder()
    c = recorder.beginRecording(skia.Rect.MakeWH(dim, dim))
    paint = skia.Paint(
        BlendMode=skia.BlendMode.kSrcOver if blend else skia.BlendMode.kSrc
    )
    if blend:
        c.clear(skia.ColorTRANSPARENT)
    for s, x, y, q in frames:
        img = skia.Image.fromarray(s, colorType=rgba, alphaType=alpha, copy=True)
        c.save()
        c.translate(x + len(s) * 0.5, y + len(s) * 0.5)
        c.rotate(90 * q)
        c.drawImage(img, -len(s) * 0.5, -len(s) * 0.5, skia.SamplingOptions(), paint)
        c.restore()
    picture = recorder.finishRecordingAsPicture()

    def draw():
        canvas.drawPicture(picture)
        return surface

    return Method(draw, lambda _: out.tobytes())


def pygame_method(frames, dim, blend):
    import pygame

    pixels = bytearray(dim * dim * 4)
    dst = pygame.image.frombuffer(pixels, (dim, dim), "RGBA")
    objects = []
    for s, x, y, q in frames:
        src = pygame.image.frombuffer(s, (len(s), len(s)), "RGBA")
        if not blend:
            src.set_alpha(None)
        objects.append((src, (x, y), q))

    def draw():
        if blend:
            dst.fill(CLEAR)
        for s, pos, q in objects:
            dst.blit(pygame.transform.rotate(s, -90 * q) if q else s, pos)
        return dst

    return Method(draw, lambda _: bytes(pixels))


def vips_method(frames, across):
    import pyvips

    pyvips.cache_set_max(0)
    tiles = []
    for s, _, _, q in frames:
        v = pyvips.Image.new_from_memory(s, len(s), len(s), 4, "uchar")
        tiles.append(v.rot(("d0", "d90", "d180", "d270")[q]) if q else v)
    output = pyvips.Image.arrayjoin(tiles, across=across)
    return Method(output.write_to_memory, bytes)


def make_methods(frames, dim, blend, kind, opts, pinned=None):
    enc = kind in ("webp", "webp_layers")
    if enc and pinned is None:
        pinned = encoded_frames(frames)
    funcs = {
        "QuickSprites": quick(frames, dim, blend, 0, False, enc, pinned),
        "QuickSprites render": quick(
            frames, dim, blend, 0, False, enc, pinned, bound=False
        ),
        "QuickSprites 1": quick(frames, dim, blend, 1, False, enc, pinned),
        "QuickSprites fresh": quick(frames, dim, blend, 0, True, enc, pinned),
    }
    if opts.quick_only:
        return funcs
    funcs["Pillow"] = pillow(frames, dim, blend, enc, pinned=pinned)
    if enc:
        funcs["QuickWebP + Pillow"] = pillow(frames, dim, blend, True, True, pinned)
        import bench

        setups = [
            ("QuickWebP + vImage", bench.tuned, 0, bench.tuned, 0, 0),
            ("WPD + vImage + WLL", bench.stock, 2, bench.stock, 0, 0),
            ("WPD + vImage + QuickWebP", bench.stock, 2, bench.tuned, 0, 0),
            ("WLL + vImage", bench.stock, 0, bench.stock, 0, 0),
            ("libwebp z0 + vImage", bench.stock, 1, bench.stock, 1, 0),
        ]
        if not blend:
            setups.append(("QuickWebP + libyuv", bench.tuned, 0, bench.tuned, 0, 1))
        # Controls run sequentially. Share the output and decode scratch.
        # Overlapping layers get extra room for all decoded frames.
        threads = (1, 4, 8, 12)
        tiles = max(threads) + (len(frames) if blend else 0)
        buffers = (
            C.create_string_buffer(dim * dim * 4),
            C.create_string_buffer(tiles * 4 * len(frames[0][0]) ** 2),
        )
        for label, lib, m, enc_lib, level, how in setups:
            for n in threads:
                funcs[f"{label} {n}"] = Method(
                    ParallelWebP(
                        frames,
                        dim,
                        n,
                        lib,
                        m,
                        enc_lib,
                        level,
                        4 if blend else how,
                        pinned,
                        buffers,
                    ),
                    lambda data: WebP(data).decode().rgba(),
                )
        return funcs
    for n in (1, 4, 8, 12):
        funcs[f"vImage {n}"] = native(frames, dim, blend, 0, n)
        if kind == "over":
            funcs[f"Masked copy C {n}"] = native(frames, dim, False, 3, n)
        if not blend:
            funcs[f"libyuv {n}"] = native(frames, dim, False, 1, n)
            if kind == "copy":
                funcs[f"memcpy {n}"] = native(frames, dim, False, 2, n)
    if not blend:
        funcs["NumPy"] = array_method(frames, dim, False)
        funcs["OpenCV"] = array_method(frames, dim, True)
        funcs["libvips"] = vips_method(frames, opts.across)
    funcs["Pygame CE"] = pygame_method(frames, dim, blend)
    funcs["Skia"] = skia_method(frames, dim, blend)
    return funcs


def verify(method, expected):
    obj = method.run()
    data = method.read(obj)
    result = dict(bytes=len(obj) if isinstance(obj, bytes) else None)
    if len(data) != expected.size:
        raise ValueError("Unexpected output dimensions")
    actual = np.frombuffer(data, np.uint8).reshape(expected.shape)
    diff = np.abs(actual.astype(np.int16) - expected)
    result.update(
        pixels=int(np.count_nonzero(diff.any(axis=2))),
        visible_pixels=int(
            np.count_nonzero(
                diff.any(axis=2) & ((actual[:, :, 3] != 0) | (expected[:, :, 3] != 0))
            )
        ),
        max_error=int(diff.max()),
        alpha_error=int(diff[:, :, 3].max()),
    )
    return result


def measure(frames, dim, blend, kind, opts, *, methods=None, limit=48):
    ref = expected(frames, dim, blend)
    fingerprint = None
    if methods is None:
        pinned = encoded_frames(frames) if kind in ("webp", "webp_layers") else None
        if pinned:
            fingerprint = input_hash(pinned)
        funcs = make_methods(frames, dim, blend, kind, opts, pinned)
    else:
        funcs = methods
    checks = {}
    times = {}
    for name, obj in funcs.items():
        check = checks[name] = verify(obj, ref)
        if check["pixels"] and name.startswith("QuickSprites"):
            raise ValueError((kind, name, check))
        start = time.perf_counter_ns()
        obj.run()
        elapsed = time.perf_counter_ns() - start
        loops = max(1, min(limit, round(3e6 / max(elapsed, 1))))
        times[name] = dict(loops=loops, passes=[])
    for seed in SEEDS[: opts.passes]:
        rng = random.Random(seed)
        keys = list(funcs)
        for result in times.values():
            result["passes"].append([])
        for _ in range(opts.rounds):
            rng.shuffle(keys)
            for key in keys:
                call = funcs[key].run
                row = times[key]
                reps = row["loops"]
                start = time.perf_counter_ns()
                for _ in range(reps):
                    call()
                duration = (time.perf_counter_ns() - start) * 1e-6 / reps
                row["passes"][-1].append(duration)
    for name, obj in funcs.items():
        if verify(obj, ref) != checks[name]:
            raise ValueError((name, "Output changed during measurement"))
        row = times[name]
        row["ms"] = median(median(v) for v in row["passes"])
    print(
        kind,
        dim,
        [
            (k, round(v["ms"], 4), checks[k]["pixels"])
            for k, v in sorted(times.items(), key=lambda i: i[1]["ms"])
        ],
        flush=True,
    )
    return dict(
        side=opts.side,
        across=opts.across,
        dimension=dim,
        kind=kind,
        pixels=dim * dim,
        seed=opts.seed,
        rgba=digest(ref.tobytes()),
        webp_input_hash=fingerprint,
        checks=checks,
        timings=times,
    )


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--out", type=Path, required=True)
    cli.add_argument("--side", type=int, default=64)
    cli.add_argument("--across", type=int, default=16)
    cli.add_argument("--rounds", type=int, default=7)
    cli.add_argument("--passes", type=int, default=3)
    cli.add_argument("--quick-only", action="store_true")
    cli.add_argument("--seed", type=int, default=2013129)
    cli.add_argument(
        "--tasks",
        nargs="+",
        choices=("copy", "turn", "over", "layers", "webp", "webp_layers"),
        default=("copy", "turn", "over", "layers", "webp", "webp_layers"),
    )
    opt = cli.parse_args()
    if not (
        1 <= opt.passes <= 3
        and opt.rounds > 0
        and opt.side > 0
        and opt.across >= 2
        and opt.side * opt.across <= 4096
    ):
        cli.error("Use positive settings and a sheet up to 4096 pixels per side")
    os.environ["PYGAME_HIDE_SUPPORT_PROMPT"] = "1"
    packages = ["Pillow", "numpy"]
    if not opt.quick_only:
        packages += [
            "pyvips",
            "pyvips-binary",
            "opencv-python-headless",
            "skia-python",
            "pygame-ce",
        ]
    files = [
        Path(__file__),
        Path("bindings/python/quicksprites.py"),
        Path(".cache/quicksprites.dylib"),
        Path(".cache/tuned.dylib"),
        Path("include/quickwebp/quicksprites.h"),
        *sorted(Path("src/sprites").glob("*.[ch]")),
        Path("bindings/python/collect.c"),
    ]
    if Path(".cache/_qs_collect.abi3.so").is_file():
        files.append(Path(".cache/_qs_collect.abi3.so"))
    if not opt.quick_only:
        files += [
            ROOT / "controls.dylib",
            Path("benchmarks/native/sprites/sprite_controls.c"),
            Path(".cache/stock.dylib"),
        ]
    result = dict(
        python=sys.version.split()[0],
        platform=platform.platform(),
        rounds=opt.rounds,
        versions={k: version(k) for k in packages},
        seeds=SEEDS[: opt.passes],
        source_hash={p.name: digest(p.read_bytes()) for p in files},
        results=[],
    )
    opt.out.parent.mkdir(parents=True, exist_ok=True)
    for task in opt.tasks:
        frames, dim, blend = generate(opt.side, opt.across, task, opt.seed)
        result["results"].append(measure(frames, dim, blend, task, opt))
        opt.out.write_text(json.dumps(result, indent=2) + "\n")


if __name__ == "__main__":
    main()
