"""Large valid frames and awkward aspect ratios, generated in memory."""

import ctypes as C
import json
import random

from corpus import bench
from results_dir import artifact


def synthetic():
    # Boundaries in the same file between random, flat and nearly flat
    # regions make the byte distribution across strips highly uneven.
    rng = random.Random(9203)
    for w, h in [
        (63, 16384),
        (16384, 63),
        (1025, 2049),
        (257, 8191),
        (2081, 1909),
        (3840, 2160),
    ]:
        n = w * h
        line = rng.randbytes(4 * w)
        data = bytearray(line * h)
        for start, end in (
            (17, n // 7),
            (n // 3, n // 3 + 575),
            (n // 2, 13 * n // 16),
            (n - 8217, n - 181),
        ):
            data[4 * start : 4 * end] = rng.randbytes(4 * (end - start))
        data[4 * (n // 4) : 4 * (n // 2)] = b"\0\x80\x37\0" * ((n // 2) - (n // 4))
        yield "mixed", (w, h, bytes(data))
    for k in (1, 3, 4):
        w, h = 2047, 1025
        raw = bytearray(rng.randbytes(4 * w * h))
        if k < 4:
            raw[3::4] = b"\xff" * (w * h)
        if k == 1:
            raw[0::4] = raw[2::4] = raw[1::4]
        yield f"noise{k}", (w, h, bytes(raw))
    for k in (2, 4, 16):
        w, h = 1281, 855
        pal = [rng.randbytes(4) for _ in range(k)]
        data = b"".join(rng.choices(pal, k=65797))
        yield (
            f"palette{k}",
            (w, h, (data * ((4 * w * h) // len(data) + 1))[: 4 * w * h]),
        )
    for w, h in [(4096, 4096), (16384, 257)]:
        yield "flat", (w, h, b"\x11\x77\x33\0" * (w * h))
    # A full 32 MP input just under the default Python output limit.
    w, h = 8000, 4000
    stripes = rng.randbytes(4 * w * 4)
    yield "rows", (w, h, stripes * (h // 4))


def check():
    formats = {"fast": 0, "compact": 1}
    codecs = {
        (name, n): bench.Codec(bench.tuned, mode, n)
        for name, mode in formats.items()
        for n in (1, 2, 0)
    }
    stock = bench.Codec(bench.stock, 0)
    ref = bench.Codec(bench.stock, 1)
    results = []
    for label, img in synthetic():
        w, h, raw = img
        output = C.create_string_buffer(4 * w * h)
        sizes = {}
        for name in formats:
            source = (
                stock.encode(img, True)
                if name == "fast"
                else codecs[name, 1].encode(img, True)
            )
            sizes[name] = len(source)
            for n in (1, 2, 0):
                enc = codecs[name, n]
                if name == "fast" or n != 1:
                    assert enc.encode(img, True) == source, (label, w, h, name, n)
                C.memset(output, 0xA9, len(output))
                enc.decode(img, source, output)
                assert output.raw == raw, (label, w, h, name, n)
            C.memset(output, 0x52, len(output))
            ref.decode(img, source, output)
            assert output.raw == raw, (label, w, h, name, "libwebp")
        results.append(dict(kind=label, w=w, h=h, bytes=sizes))
        print(label, w, h, sizes, flush=True)
    artifact("large.json").write_text(json.dumps(results, indent=2) + "\n")


if __name__ == "__main__":
    check()
