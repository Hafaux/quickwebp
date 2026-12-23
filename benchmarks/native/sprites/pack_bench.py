"""Interleave native atlas layouts with the same padded input rectangles."""

import argparse
import ctypes as C
import hashlib
import json
import platform
import random
import sys
import time
from pathlib import Path
from statistics import median

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "bindings/python"))
import quicksprites as qs  # noqa: E402

ROOT = Path(".work/sprites")
LIMIT = 4096
PAD = 2
SEEDS = (119421, 316991, 550911)


def inputs(count, kind, seed):
    r = random.Random(seed)

    def generate():
        if kind == "tiles":
            return (64, 64)
        if kind == "mixed":
            return (r.randint(5, 107), r.randint(7, 115))
        if kind == "long":
            size = (r.randint(8, 28), r.randint(99, 191))
            return size if r.randrange(2) else size[::-1]
        if kind == "frames":
            w, h = r.choice(((30, 21), (63, 29), (47, 64), (48, 101), (71, 26)))
            return w + r.randrange(-2, 3), h + r.randrange(-2, 3)
        raise ValueError(kind)

    return [generate() for i in range(count)]


def checked(func, items, sizes, w, h, rotate):
    if func():
        raise ValueError("No fit")
    a, b = w.value, h.value
    assert 0 < a <= LIMIT and 0 < b <= LIMIT
    pixels = 0
    used = np.zeros((b, a), np.uint8)
    turns = 0
    for rectangle, (sw, sh) in zip(items, sizes, strict=True):
        assert (rectangle.width, rectangle.height) == (sw, sh)
        assert rectangle.rotated in (0, 1)
        if rectangle.rotated:
            assert rotate
            sw, sh = sh, sw
            turns += 1
        x, y = rectangle.x - PAD, rectangle.y - PAD
        right, bottom = x + sw + PAD * 2, y + sh + PAD * 2
        assert x >= 0 and y >= 0 and right <= a and bottom <= b
        area = used[y:bottom, x:right]
        assert not area.any()
        area.fill(1)
        pixels += area.size
    return dict(
        width=a, height=b, rotated=turns, occupancy=pixels / (a * b), pixels=a * b
    )


def trials(sizes, rotate, rounds, seeds, extra=None):
    n = len(sizes)
    controls = C.CDLL(str((ROOT / "pack-controls.dylib").resolve())).measure_pack
    controls.restype = C.c_int
    controls.argtypes = [
        C.c_int,
        C.POINTER(qs._Item),
        C.c_int,
        C.c_int,
        C.c_int,
        C.c_int,
        C.POINTER(C.c_int),
        C.POINTER(C.c_int),
    ]
    candidates = {
        "QuickSprites fast": qs._pack_fast,
        "QuickSprites skyline": qs._pack,
        "stb_rect_pack": 0,
        "rectpack2D single": 1,
        "rectpack2D 128": 2,
        "rectpack2D 1": 3,
    }
    if extra:
        candidates.update(extra)
    funcs = {}
    output = {}

    def setup(method):
        items = (qs._Item * n)(*(qs._Item(w, h) for w, h in sizes))
        w, h = C.c_int(), C.c_int()
        if type(method) is int:
            args = (method, items, n, LIMIT, rotate, PAD, C.byref(w), C.byref(h))

            def place():
                return controls(*args)
        else:
            args = (items, n, LIMIT, LIMIT, rotate, PAD, False, C.byref(w), C.byref(h))

            def place():
                return method(*args)

        def verify():
            return checked(place, items, sizes, w, h, rotate)

        return place, verify

    for label, method in candidates.items():
        draw, verify = funcs[label] = setup(method)
        data = verify()
        start = time.perf_counter_ns()
        draw()
        loops = max(1, min(192, round(850000 / max(1, time.perf_counter_ns() - start))))
        output[label] = dict(**data, loops=loops, passes=[])
    keys = list(funcs)
    for seed in seeds:
        rng = random.Random(seed)
        for data in output.values():
            data["passes"].append([])
        for _ in range(rounds):
            rng.shuffle(keys)
            for name in keys:
                func = funcs[name][0]
                data = output[name]
                loops = data["loops"]
                start = time.perf_counter_ns()
                for _ in range(loops):
                    status = func()
                duration = time.perf_counter_ns() - start
                if status:
                    raise ValueError((name, "No fit"))
                data["passes"][-1].append(duration * 0.001 / loops)
    for name, (_, verify) in funcs.items():
        data = output[name]
        for k, v in verify().items():
            assert data[k] == v, (k, v)
        data["us"] = median(median(s) for s in data["passes"])
    return output


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--rounds", type=int, default=7)
    parser.add_argument("--counts", type=int, nargs="+", default=[36, 256, 1024])
    parser.add_argument("--short", action="store_true")
    args = parser.parse_args()
    if not __debug__:
        parser.error("Run with assertions enabled")
    seeds = SEEDS[:1] if args.short else SEEDS
    records = []
    files = [
        Path(__file__),
        Path("benchmarks/native/sprites/pack_controls.cpp"),
        Path("benchmarks/native/sprites/build-pack-controls.sh"),
        Path("src/sprites/pack.c"),
        ROOT / "pack-controls.dylib",
        Path(".cache/quicksprites.dylib"),
    ]
    report = dict(
        platform=platform.platform(),
        rounds=args.rounds,
        seeds=seeds,
        padding=PAD,
        limit=LIMIT,
        hashes={f.name: hashlib.sha256(f.read_bytes()).hexdigest() for f in files},
        records=records,
    )
    for rotate in (True,) if args.short else (False, True):
        for count in args.counts:
            for i, kind in enumerate(("tiles", "mixed", "long", "frames")):
                seed = 1214981 + i * 313 + count
                sizes = inputs(count, kind, seed)
                methods = trials(sizes, rotate, args.rounds, seeds)
                print(
                    kind,
                    count,
                    rotate,
                    [
                        (k, round(v["us"], 2), round(v["occupancy"] * 100, 1))
                        for k, v in sorted(methods.items(), key=lambda x: x[1]["us"])
                    ],
                    flush=True,
                )
                records.append(
                    dict(
                        kind=kind,
                        rotate=rotate,
                        count=count,
                        seed=seed,
                        methods=methods,
                    )
                )
                args.out.parent.mkdir(exist_ok=True, parents=True)
                args.out.write_text(json.dumps(report, indent=2) + "\n")


if __name__ == "__main__":
    main()
