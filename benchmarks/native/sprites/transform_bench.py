"""Compare one changed input surface with a reusable transform and fresh calls."""

import argparse
import ctypes as C
import hashlib
import json
import math
import platform
import random
import sys
import time
from pathlib import Path
from statistics import median

import cv2
import numpy as np
import sprite_bench as sb
from PIL import Image
from quicksprites import Batch, Surface


def reference(src, sw, sh, angle, linear):
    """Independent inverse map and alpha-weighted resampling, in strips."""
    r = math.radians(angle % 360)
    c, s = math.cos(r), math.sin(r)
    if angle % 90 == 0:
        c, s = round(c), round(s)
    ow = math.ceil(abs(c) * sw + abs(s) * sh)
    oh = math.ceil(abs(s) * sw + abs(c) * sh)
    h, w = src.shape[:2]
    rgba = np.zeros((oh, ow, 4), np.uint8)
    nearest = np.empty((oh, ow, 2), np.int16)
    u = np.arange(ow)[None, :] + 0.5 - 0.5 * ow
    for top in range(0, oh, 32):
        stop = min(oh, top + 32)
        v = np.arange(top, stop)[:, None] + 0.5 - 0.5 * oh
        x = (c * u + s * v) * (w / sw) + 0.5 * w
        y = (c * v - s * u) * (h / sh) + 0.5 * h
        block = rgba[top:stop]
        indices = nearest[top:stop]
        indices[:, :, 0] = np.floor(x)
        indices[:, :, 1] = np.floor(y)
        if not linear:
            good = (x >= 0) & (x < w) & (y >= 0) & (y < h)
            block[good] = src[indices[:, :, 1][good], indices[:, :, 0][good]]
            continue
        x -= 0.5
        y -= 0.5
        xx = np.floor(x).astype(np.int32)
        yy = np.floor(y).astype(np.int32)
        dx = np.floor((x - xx) * 256 + 0.5).astype(np.int64)
        dy = np.floor((y - yy) * 256 + 0.5).astype(np.int64)
        num = np.zeros((*x.shape, 3), np.int64)
        den = np.zeros(x.shape, np.int64)
        for i, j in ((0, 0), (1, 0), (0, 1), (1, 1)):
            a, b = xx + i, yy + j
            pixel = src[b.clip(0, h - 1), a.clip(0, w - 1)]
            weight = (dx if i else 256 - dx) * (dy if j else 256 - dy) * pixel[:, :, 3]
            if angle % 90:
                weight *= (a >= 0) & (a < w) & (b >= 0) & (b < h)
            num += pixel[:, :, :3] * weight[:, :, None]
            den += weight
        block[:, :, 3] = (den + 32768) >> 16
        safe = np.maximum(1, den)[:, :, None]
        block[:, :, :3] = (num + safe // 2) // safe
        block[block[:, :, 3] == 0] = 0
    return rgba, nearest


def native_scale(path, symbol, src, out, linear):
    func = getattr(C.CDLL(str(path.resolve())), symbol)
    func.restype = C.c_int
    func.argtypes = [C.c_void_p, C.c_void_p] + [C.c_uint32] * 5
    h, w = src.shape[:2]
    th, tw = out.shape[:2]
    args = (src.ctypes.data, out.ctypes.data, w, h, tw, th, int(linear))

    def run():
        if func(*args):
            raise RuntimeError(f"Failed {symbol} in {path.name}")
        return out

    return sb.Method(run, lambda data: data.tobytes())


def case(side, angle, linear, rounds, seeds, extras=False):
    frames, _, _ = sb.generate(side, 1, "copy", 51093 + side)
    src = frames[0][0][: side * 3 // 4].copy()
    h, w = src.shape[:2]
    tw, th = (w, h) if angle else (w * 3 // 2, h * 3 // 2)
    ref, map1 = reference(src, tw, th, angle, linear)
    oh, ow = ref.shape[:2]
    mode = "bilinear" if linear else "nearest"
    source = Surface(w, h, src)
    params = dict(size=(tw, th), rotate=angle, filter=mode)
    dst = Surface(ow, oh)

    def quick(threads, limit=16 << 20, *, bound=True):
        plan = (
            Batch(ow, oh, threads=threads)
            .blit(source, **params)
            .compile(sample_limit=limit)
        )
        paint = plan.bind(dst) if bound else lambda: plan.render(dst)
        return sb.Method(paint, lambda v: v.rgba())

    methods = {
        "QuickSprites": quick(0),
        "QuickSprites render": quick(0, bound=False),
        "QuickSprites 1": quick(1),
        "QuickSprites fresh": sb.Method(
            lambda: source.transformed(**params), lambda v: v.rgba()
        ),
    }
    if angle:
        methods["QuickSprites no map"] = quick(0, 0)
    pil = Image.fromarray(src)
    pil_mode = Image.Resampling.BILINEAR if linear else Image.Resampling.NEAREST
    out = np.empty_like(ref)
    if angle:
        r = math.radians(angle)
        c, s = math.cos(r), math.sin(r)
        # Pillow's inverse transform maps corner coordinates, OpenCV maps centers.
        matrix = (c, s, 0.5 * (w - c * ow - s * oh), -s, c, 0.5 * (h + s * ow - c * oh))

        def p():
            return pil.transform(
                (ow, oh), Image.Transform.AFFINE, matrix, resample=pil_mode
            )

        inverse = np.array(
            [
                [c, s, 0.5 * (w - 1 - c * (ow - 1) - s * (oh - 1))],
                [-s, c, 0.5 * (h - 1 + s * (ow - 1) - c * (oh - 1))],
            ],
            np.float64,
        )
        flags = cv2.WARP_INVERSE_MAP | (
            cv2.INTER_LINEAR if linear else cv2.INTER_NEAREST
        )

        def cv():
            return cv2.warpAffine(
                src,
                inverse,
                (ow, oh),
                dst=out,
                flags=flags,
                borderMode=cv2.BORDER_CONSTANT,
                borderValue=(0, 0, 0, 0),
            )
    else:

        def p():
            return pil.resize((ow, oh), resample=pil_mode)

        flags = cv2.INTER_LINEAR_EXACT if linear else cv2.INTER_NEAREST_EXACT

        def cv():
            return cv2.resize(src, (ow, oh), dst=out, interpolation=flags)

        def standard():
            return cv2.resize(
                src,
                (ow, oh),
                dst=out,
                interpolation=(cv2.INTER_LINEAR if linear else cv2.INTER_NEAREST),
            )

        methods["OpenCV standard"] = sb.Method(standard, lambda data: data.tobytes())
        methods["libyuv"] = native_scale(
            sb.ROOT / "controls.dylib", "scale_yuv", src, out, linear
        )
        if extras:
            for kind in ("serial", "parallel"):
                methods[f"fast_image_resize {kind}"] = native_scale(
                    sb.ROOT / f"resize-{kind}.dylib", "scale_rgba", src, out, linear
                )

    methods["Pillow"] = sb.Method(p, lambda v: v.tobytes())
    methods["OpenCV"] = sb.Method(cv, lambda v: v.tobytes())
    if not linear:

        def remap():
            return cv2.remap(
                src,
                map1,
                None,
                cv2.INTER_NEAREST,
                dst=out,
                borderMode=cv2.BORDER_CONSTANT,
                borderValue=(0, 0, 0, 0),
            )

        methods["OpenCV cached map"] = sb.Method(remap, lambda v: v.tobytes())
    stats = {}
    for name, obj in methods.items():
        check = sb.verify(obj, ref)
        if name.startswith("Quick") and check["pixels"]:
            raise ValueError((name, side, angle, mode, check))
        start = time.perf_counter_ns()
        obj.run()
        loops = max(
            1, min(100, round(2500000 / max(1, time.perf_counter_ns() - start)))
        )
        stats[name] = dict(check=check, loops=loops, passes=[])
    for seed in seeds:
        rng = random.Random(seed)
        keys = list(methods)
        for row in stats.values():
            row["passes"].append([])
        for _ in range(rounds):
            rng.shuffle(keys)
            for k in keys:
                func = methods[k].run
                row = stats[k]
                n = row["loops"]
                start = time.perf_counter_ns()
                for _ in range(n):
                    func()
                row["passes"][-1].append((time.perf_counter_ns() - start) * 1e-6 / n)
    for k, obj in methods.items():
        row = stats[k]
        if sb.verify(obj, ref) != row["check"]:
            raise ValueError(f"{k} changed its output")
        row["ms"] = median(median(x) for x in row["passes"])
    print(
        side,
        angle,
        mode,
        [
            (k, round(v["ms"], 4), v["check"]["pixels"])
            for k, v in sorted(stats.items(), key=lambda item: item[1]["ms"])
        ],
        flush=True,
    )
    return dict(
        input=[w, h],
        size=[tw, th],
        output=[ow, oh],
        mode=mode,
        angle=angle,
        rgba=sb.digest(ref.tobytes()),
        methods=stats,
    )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--sides", type=int, nargs="+", default=[64, 256, 1024])
    parser.add_argument("--rounds", type=int, default=7)
    parser.add_argument("--short", action="store_true")
    parser.add_argument(
        "--extras", action="store_true", help="Include both fast_image_resize builds"
    )
    args = parser.parse_args()
    seeds = sb.SEEDS[:1] if args.short else sb.SEEDS
    files = [
        Path(__file__),
        Path("benchmarks/native/sprites/sprite_bench.py"),
        Path("bindings/python/quicksprites.py"),
        Path("src/sprites/raster.c"),
        Path(".cache/quicksprites.dylib"),
        Path(".cache/_qs_collect.abi3.so"),
        sb.ROOT / "controls.dylib",
    ]
    if args.extras:
        files.extend(
            [
                sb.ROOT / "resize-serial.dylib",
                sb.ROOT / "resize-parallel.dylib",
                Path("benchmarks/native/sprites/rotation/Cargo.lock"),
                Path("benchmarks/native/sprites/rotation/src/lib.rs"),
            ]
        )
    results = dict(
        passes=seeds,
        rounds=args.rounds,
        platform=platform.platform(),
        python=sys.version.split()[0],
        pillow=Image.__version__,
        opencv=cv2.__version__,
        opencv_threads=cv2.getNumThreads(),
        fast_image_resize="6.2.0" if args.extras else None,
        hashes={p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in files},
        cases=[],
    )
    args.out.parent.mkdir(parents=True, exist_ok=True)
    for s in args.sides:
        if s < 4 or s > 2048:
            parser.error("Use a side from 4 to 2048 pixels")
        for angle in (0, 33.75):
            for linear in (False, True):
                results["cases"].append(
                    case(s, angle, linear, args.rounds, seeds, args.extras)
                )
                args.out.write_text(json.dumps(results, indent=2) + "\n")


if __name__ == "__main__":
    main()
