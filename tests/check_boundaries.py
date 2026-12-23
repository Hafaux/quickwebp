"""Deterministic RGBA round trips around SIMD, tile and queue boundaries."""

import random
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "benchmarks/native"))
from bench import codecs, validate  # noqa: E402


def cases(seed):
    rng = random.Random(seed)
    edges = [
        1,
        2,
        3,
        4,
        5,
        7,
        8,
        11,
        12,
        13,
        15,
        16,
        17,
        23,
        24,
        25,
        31,
        32,
        33,
        47,
        63,
        64,
        65,
        127,
        128,
        129,
        255,
        256,
        257,
        511,
        512,
        513,
    ]
    dims = [(w, h) for w in edges for h in (1, 5, 17, 33)] + [
        (511, 65),
        (512, 64),
        (513, 64),
        (769, 513),
        (16, 2049),
        (257, 129),
        (327, 325),
    ]
    dims += [(rng.randrange(1, 270), rng.randrange(1, 280)) for _ in range(40)]
    for i, (w, h) in enumerate(dims):
        n = w * h
        if i % 5 == 0:
            raw = rng.randbytes(4 * n)
        elif i % 5 == 1:
            raw = (rng.randbytes(3) + b"\x00") * n
        elif i % 5 == 2:
            raw = bytearray(rng.randbytes(4 * n))
            raw[3::4] = b"\xff" * n
            raw = bytes(raw)
        elif i % 5 == 3:
            raw = rng.randbytes(w * 4) * h
        else:
            raw = b"".join(rng.choices([rng.randbytes(4) for _ in range(8)], k=n))
        yield w, h, raw


def check(seed):
    enc, dec = codecs()
    for i, img in enumerate(cases(seed), 1):
        validate(img, enc, dec, i % 7 == 0)
    return i


if __name__ == "__main__":
    with ThreadPoolExecutor(3) as pool:
        print(sum(pool.map(check, [139, 230, 31])), "round trips passed")
