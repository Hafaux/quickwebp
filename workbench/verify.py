"""Cross-check valid lossless WebPs, with extra focus on work partition boundaries."""

import ctypes as C
import json
import random
import sys
import time
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from io import BytesIO
from struct import pack

from corpus import bench, load
from PIL import Image
from results_dir import artifact


def patterns(seed):
    rng = random.Random(seed)
    edges = (
        1,
        2,
        3,
        4,
        5,
        7,
        8,
        9,
        15,
        16,
        17,
        31,
        32,
        33,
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
        769,
        1025,
        2049,
        4095,
        4096,
        4097,
        8193,
        16384,
    )
    shapes = [(w, h) for w in edges for h in (1, 5, 33) if w * h < 500000]
    shapes.extend(
        [
            (1, 16384),
            (4, 16384),
            (17, 8191),
            (31, 2801),
            (63, 1245),
            (64, 1197),
            (65, 1793),
            (301, 701),
            (441, 683),
            (511, 1025),
            (1003, 301),
            (16384, 17),
        ]
    )
    shapes.extend(
        (w, n // w + offset)
        for n in (4096, 16384, 32768, 65536, 131072, 262144)
        for w in (128, 257)
        for offset in (-1, 0, 1)
    )
    shapes.extend((rng.randint(21, 521), rng.randint(17, 523)) for _ in range(60))
    for j, (w, h) in enumerate(shapes):
        n = w * h
        idx = (j + seed) % 13
        if idx in (0, 1):  # full entropy, or opaque
            raw = bytearray(rng.randbytes(4 * n))
            if idx:
                raw[3::4] = b"\xff" * n
        elif idx == 2:
            raw = rng.randbytes(4 * w) * h
        elif idx == 3:
            raw = bytearray(rng.randbytes(n * 4))
            raw[3::4] = bytes(n)
        elif idx == 4:
            g = rng.randbytes(n)
            raw = bytearray(n * 4)
            raw[0::4] = raw[1::4] = raw[2::4] = g
            raw[3::4] = b"\xff" * n
        elif idx == 5:
            raw = rng.randbytes(4) * n
        elif idx == 6:
            raw = bytearray(n * 4)
            raw[3::4] = rng.randbytes(n)
        elif idx < 10:
            k = rng.choice((2, 3, 4, 5, 8, 15, 16, 17, 31, 257))
            palette = [rng.randbytes(4) for _ in range(k)]
            raw = b"".join(rng.choices(palette, k=n))
        elif idx == 10:
            raw = bytearray((b"\x11\x33\x55\xff") * n)
            for x in range(3, n, 509):
                raw[x * 4 : x * 4 + 4] = rng.randbytes(4)
        elif idx == 11:
            line = bytearray(rng.randbytes(4 * w))
            for k in range(3, 4 * w, 4):
                line[k] = 255
            raw = bytearray(line * h)
            for k in range(0, n, 4091):
                raw[4 * k : 4 * k + 4] = rng.randbytes(4)
        else:
            raw = bytearray()
            while len(raw) < 4 * n:
                raw.extend(
                    rng.randbytes(4)
                    * rng.choice(
                        (1, 2, 3, 4, 5, 62, 63, 64, 65, 4094, 4095, 4096, 4097)
                    )
                )
            del raw[4 * n :]
        yield f"{seed}/{j}/p{idx}", (w, h, bytes(raw))
    for w, h in [(513, 259), (129, 513), (769, 681)]:
        n = w * h
        for c in [b"\0\0\0\xff", b"\0\0\0\0", b"\xf1\x11\x25\0", b"\x80" * 4]:
            yield f"{seed}/flat-{w}-{c.hex()}", (w, h, c * n)
    for k in (2, 3, 4, 5, 15, 16, 17):
        palette = [rng.randbytes(3) + bytes([i * 13 % 256]) for i in range(k)]
        for w in (1, 7, 9, 17, 67, 513):
            h = min(201, 42000 // w + 1)
            raw = b"".join(rng.choices(palette, k=w * h))
            yield f"{seed}/index{k}-{w}", (w, h, raw)


def extended(data, w, h):
    chunk = data[12:]
    flags = 0x10 if data[24] & 16 else 0
    ext = (
        b"VP8X"
        + pack("<I", 10)
        + pack("<I", flags)
        + (w - 1).to_bytes(3, "little")
        + (h - 1).to_bytes(3, "little")
    )
    unknown = b"TEST" + pack("<I", 3) + b"abc\0"
    riff = b"WEBP" + ext + unknown + chunk
    return b"RIFF" + pack("<I", len(riff)) + riff


def verify_batch(items, full=False, seed=1):
    lib = bench.library("tuned")
    fast = bench.Codec(bench.stock, 0)
    others = {
        "libwebp": bench.Codec(bench.stock, 1),
        "wpd": bench.Codec(bench.stock, 2, 1),
        "wll": fast,
    }
    if full:
        others.update(
            {
                "zen": bench.Codec(bench.challengers, 0),
                "rust": bench.Codec(bench.challengers, 1),
            }
        )
    codecs = {n: bench.Codec(lib, 0, n) for n in (1, 2, 0)}
    compact = {n: bench.Codec(lib, 1, n) for n in codecs}
    z0 = bench.Codec(bench.stock, 1)
    z6 = bench.Codec(bench.stock, 7)
    rust = bench.Codec(bench.challengers, 1)
    rng = random.Random(seed)
    stats = Counter()
    for i, (name, img, files) in enumerate(items):
        w, h, raw = img
        out = C.create_string_buffer(len(raw))
        expected = fast.encode(img, True)
        encoded = compact[1].encode(img, True)
        assert encoded[:4] == b"RIFF" and int.from_bytes(
            encoded[4:8], "little"
        ) + 8 == len(encoded)
        stats["cases"] += 1
        stats["pixels"] += w * h
        for n in codecs:
            assert codecs[n].encode(img, True) == expected, ("WLL bytes", name, w, h, n)
            assert compact[n].encode(img, True) == encoded, (
                "compact bytes",
                name,
                w,
                h,
                n,
            )
            stats["verified_encodes"] += 2
        tests = dict(files)
        tests["fast"] = expected
        tests["compact"] = encoded
        if not files:
            if max(w, h) < 16384 and i % 5 == 1:
                tests["z0"] = z0.encode(img, True)
            if max(w, h) < 16384 and i % 29 == 0:
                tests["z6"] = z6.encode(img, True)
            if i % 5 == 4:
                tests["rust"] = rust.encode(img, True)
        for src, data in tests.items():
            for k, decoder in codecs.items():
                C.memset(out, 0xA5, len(raw))
                decoder.decode(img, data, out)
                assert out.raw == raw, ("pixels", name, src, w, h, k)
                stats["native_decodes"] += 1
        for src, data in [("fast", expected), ("compact", encoded)]:
            for k, decoder in others.items():
                C.memset(out, 0xBE, len(raw))
                try:
                    decoder.decode(img, data, out)
                except Exception as e:
                    raise ValueError((name, src, k, w, h)) from e
                assert out.raw == raw, ("external pixels", name, src, w, h, k)
                stats["external_decodes"] += 1
            if full or i % 13 == 0:
                with Image.open(BytesIO(data)) as original:
                    assert (
                        original.size == (w, h)
                        and original.convert("RGBA").tobytes() == raw
                    )
                stats["pillow_decodes"] += 1
            if full or i % 7 == 0:
                for payload in [extended(data, w, h), data[12:], data[20:]]:
                    k = rng.choice(list(codecs))
                    C.memset(out, 0xAA, len(raw))
                    codecs[k].decode(img, payload, out)
                    assert out.raw == raw, ("container", name, src, w, h, k)
                    stats["alternate_containers"] += 1
    return stats


def generated(seed):
    print("checking deterministic images", seed, flush=True)
    stats = verify_batch(((name, img, {}) for name, img in patterns(seed)), seed=seed)
    print(seed, stats, flush=True)
    return stats


def verify(groups):
    t = time.monotonic()
    stats = verify_batch(
        ((g + "/" + n, i, f) for g, n, i, f in load(groups)), full=True
    )
    print("all external inputs", stats, flush=True)
    with ThreadPoolExecutor(3) as pool:
        for counts in pool.map(generated, (7, 29, 381)):
            stats.update(counts)
    print(stats, round(time.monotonic() - t, 2), "seconds")
    artifact("verification.json").write_text(
        json.dumps({"pools": groups, **stats}, indent=2) + "\n"
    )


if __name__ == "__main__":
    verify(sys.argv[1:] or ["gallery", "kodak", "misc"])
