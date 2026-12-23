"""Verify matching, partial repetitions, near misses, and window boundaries."""

import ctypes as C
import json
import random

from corpus import bench
from results_dir import artifact


def cases():
    rng = random.Random(962016)
    for k in (1, 2, 3, 4, 5, 7, 8, 11, 32, 127, 511, 512, 513):
        w = rng.choice([59, 67, 101, 173])
        h = max(118, 8 * k + k // 2)
        yield w, h, k, rng.randbytes(w * 4 * k)
    # First period just inside and outside the legal distance window.
    for w in (16382, 16383, 16384):
        yield w, 512, 64, rng.randbytes(w * 4 * 64)
    # Repeated prefixes and a narrow partial period.
    yield 513, 319, 11, rng.randbytes(4 * 513) * 10 + rng.randbytes(4 * 513)
    yield 1, 16384, 37, rng.randbytes(4 * 37)


def test():
    codecs = [bench.Codec(bench.tuned, 1, n) for n in (1, 2, 0)]
    refs = [bench.Codec(bench.stock, n) for n in (0, 1, 2)]
    results = []
    for w, h, k, unit in cases():
        src = bytearray((unit * (h // k + 1))[: 4 * w * h])
        out = C.create_string_buffer(len(src))
        for mutate in [None, -4, 4 * w * (h // 2) + 1] if w < 16000 else [None]:
            if mutate is not None:
                src[mutate] ^= 0x80
            img = (w, h, bytes(src))
            data = codecs[0].encode(img, True)
            if mutate is None and 1 < k <= 512 and k * w <= (1 << 20) - 120:
                assert len(data) < len(src) // 4, (w, h, k, len(data))
            for enc in codecs[1:]:
                assert enc.encode(img, True) == data
            for dec in refs + codecs:
                C.memset(out, 0xA5, len(src))
                dec.decode(img, data, out)
                assert out.raw == src, (w, h, k, mutate)
            results.append(
                dict(w=w, h=h, period=k, flipped_byte=mutate, size=len(data))
            )
            if mutate is not None:
                src[mutate] ^= 0x80
    print(len(results), "periodic and one-pixel near-match cases validated")
    artifact("periods.json").write_text(json.dumps(results, indent=2) + "\n")


if __name__ == "__main__":
    test()
