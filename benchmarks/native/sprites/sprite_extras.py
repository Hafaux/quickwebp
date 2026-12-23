"""Measure isolated turns and an alternate Pillow build as separate controls."""

import argparse
import ctypes as C
import json
import platform
import sys
from importlib.metadata import distribution
from pathlib import Path
from types import SimpleNamespace

import numpy as np
import sprite_bench as sb
from PIL import Image

ROTATOR = sb.ROOT / "rotation/release/librotation_control.dylib"
SEED = 808413


def options(side, across, rounds, passes):
    return SimpleNamespace(
        side=side, across=across, rounds=rounds, passes=passes, seed=SEED
    )


def turns(side, q, opts):
    import cv2

    opts.seed = SEED + side
    src = np.random.default_rng(opts.seed).integers(
        256, size=(side, side, 4), dtype=np.uint8
    )
    dst = np.empty_like(src)
    cvdst = np.empty_like(src)
    frames = [(src, 0, 0, q)]
    fn = C.CDLL(str(ROTATOR.resolve())).rotate_square
    fn.restype = C.c_int
    fn.argtypes = [C.c_void_p, C.c_void_p, C.c_size_t, C.c_uint]
    args = (src.ctypes.data, dst.ctypes.data, side, q)

    def rust():
        if fn(*args):
            raise ValueError("fast_transpose rejected valid input")
        return dst

    def opencv():
        return cv2.rotate(src, q - 1, dst=cvdst)

    image = Image.fromarray(src)
    how = (
        None,
        Image.Transpose.ROTATE_270,
        Image.Transpose.ROTATE_180,
        Image.Transpose.ROTATE_90,
    )[q]
    art = sb.Surface(side, side, src)
    controls = {
        "QuickSprites": sb.quick(frames, side, False, 0),
        "QuickSprites render": sb.quick(frames, side, False, 0, bound=False),
        "QuickSprites 1": sb.quick(frames, side, False, 1),
        "QuickSprites fresh": sb.Method(
            lambda: art.transformed(rotate=q * 90), lambda s: s.rgba()
        ),
        "Pillow": sb.Method(lambda: image.transpose(how), lambda s: s.tobytes()),
        "OpenCV": sb.Method(opencv, lambda s: s.tobytes()),
        "NumPy": sb.array_method(frames, side, False),
        "vImage": sb.native(frames, side, False, 0, 1),
        "libyuv": sb.native(frames, side, False, 1, 1),
        "fast_transpose": sb.Method(rust, lambda s: s.tobytes()),
    }
    result = sb.measure(
        frames, side, False, f"turn-{q * 90}", opts, methods=controls, limit=1024
    )
    for name, row in result["checks"].items():
        if row["pixels"]:
            raise ValueError((name, "Non-exact right-angle rotation", row))
    return result


def allsimd(side, across, kind, opts):
    webp = kind.startswith("webp")
    frames, dim, blend = sb.generate(side, across, kind, opts.seed)
    pinned = sb.encoded_frames(frames) if webp else None
    controls = {
        "QuickSprites": sb.quick(frames, dim, blend, 0, False, webp, pinned),
        "QuickSprites render": sb.quick(
            frames, dim, blend, 0, False, webp, pinned, bound=False
        ),
        "QuickSprites 1": sb.quick(frames, dim, blend, 1, False, webp, pinned),
        "QuickSprites fresh": sb.quick(frames, dim, blend, 0, True, webp, pinned),
        "Pillow-AllSIMD": sb.pillow(frames, dim, blend, webp, pinned=pinned),
    }
    if webp:
        controls["QuickWebP + Pillow-AllSIMD"] = sb.pillow(
            frames, dim, blend, True, True, pinned
        )
    result = sb.measure(frames, dim, blend, kind, opts, methods=controls)
    if pinned:
        result["webp_input_hash"] = sb.input_hash(pinned)
    return result


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("mode", choices=("turns", "allsimd"))
    cli.add_argument("--out", type=Path, required=True)
    cli.add_argument("--rounds", type=int, default=7)
    cli.add_argument("--short", action="store_true")
    args = cli.parse_args()
    args.out.parent.mkdir(parents=True, exist_ok=True)
    passes = 1 if args.short else 3
    files = [
        Path(__file__),
        Path(sb.__file__),
        Path("bindings/python/quicksprites.py"),
        Path(".cache/quicksprites.dylib"),
        Path(".cache/tuned.dylib"),
        Path(".cache/_qs_collect.abi3.so"),
    ]
    packages = {"numpy": np.__version__}
    if args.mode == "turns":
        import cv2

        files.extend(
            [
                ROTATOR,
                Path("benchmarks/native/sprites/rotation/src/lib.rs"),
                Path("benchmarks/native/sprites/rotation/Cargo.lock"),
                sb.ROOT / "controls.dylib",
            ]
        )
        packages.update(
            Pillow=Image.__version__, OpenCV=cv2.__version__, fast_transpose="0.2.8"
        )
        cases = [
            (side, 1, q)
            for side in ([32] if args.short else (16, 64, 256, 1024, 2048))
            for q in (1, 2, 3)
        ]
    else:
        fork = distribution("pillow-allsimd")
        if not Path(fork.locate_file("PIL/Image.py")).samefile(Image.__file__):
            raise ValueError(
                "Place the separate Pillow-AllSIMD install first on PYTHONPATH"
            )
        packages["pillow-allsimd"] = fork.version
        files += [Path(Image.__file__), Path(Image.core.__file__)]
        cases = [
            (side, across, k)
            for side, across in (
                [(16, 6)] if args.short else ((16, 32), (64, 16), (256, 4))
            )
            for k in ("copy", "turn", "over", "layers", "webp", "webp_layers")
        ]
    result = dict(
        python=sys.version.split()[0],
        platform=platform.platform(),
        rounds=args.rounds,
        versions=packages,
        seeds=sb.SEEDS[:passes],
        files={f.name: sb.digest(f.read_bytes()) for f in files},
        results=[],
    )
    for side, across, key in cases:
        opts = options(side, across, args.rounds, passes)
        if args.mode == "turns":
            data = turns(side, key, opts)
        else:
            opts.seed = 2013129  # same input as the default multi-tool measurements
            data = allsimd(side, across, key, opts)
        result["results"].append(data)
        args.out.write_text(json.dumps(result, indent=2) + "\n")


if __name__ == "__main__":
    main()
