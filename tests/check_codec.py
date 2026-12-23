"""Exercise the local codec with synthetic images and optional reference files."""

import argparse
import hashlib
import random
import sys
import unittest
from concurrent.futures import ThreadPoolExecutor
from itertools import repeat
from pathlib import Path

HERE = Path(__file__).resolve().parent
if (HERE / "quickwebp.py").is_file():
    sys.path.insert(0, str(HERE))
elif not sys.flags.isolated or sys.flags.no_site:
    if (HERE.parent / "quickwebp.py").is_file():
        sys.path.insert(0, str(HERE.parent))
    elif (HERE.parent / ".cache").is_dir():
        sys.path.insert(0, str(HERE.parent / "bindings/python"))
import quickwebp  # noqa: E402


def gradient_masks(codec):
    """Construct both encodings of a gradient-filtered ALPH chunk."""

    def chunk(tag, payload):
        length = len(payload).to_bytes(4, "little")
        return tag + length + payload + b"\0" * (len(payload) & 1)

    w, h = 135, 66
    color = codec.encode(b"\x33\x55\x77\xff" * (w * h), w, h)
    assert color[12:16] == b"VP8 "
    header = (
        b"\x10\0\0\0" + (w - 1).to_bytes(3, "little") + (h - 1).to_bytes(3, "little")
    )
    prefix = b"WEBP" + chunk(b"VP8X", header)
    alpha = bytearray(w * h)
    residual = bytearray(w * h)
    for y in range(h):
        for x in range(w):
            i = y * w + x
            alpha[i] = (x * 53 + (y // 21 if x < 97 else y * x) * 47) & 255
            if not y:
                pred = alpha[i - 1] if x else 0
            elif not x:
                pred = alpha[i - w]
            else:
                pred = alpha[i - 1] + alpha[i - w] - alpha[i - w - 1]
            residual[i] = (alpha[i] - min(255, max(0, pred))) & 255
    plane = bytearray(b"\0\0\0\xff" * (w * h))
    plane[1::4] = residual
    vp8l = codec.encode(bytes(plane), w, h, lossless=True)
    assert vp8l[12:16] == b"VP8L" and vp8l[20] == 0x2F
    # ALPH already has dimensions, so omit the five-byte VP8L header.
    compressed = vp8l[25 : 20 + int.from_bytes(vp8l[16:20], "little")]
    expected = bytearray(codec.decode(color)[2])
    expected[3::4] = alpha
    for mask in (b"\x0c" + residual, b"\x0d" + compressed):
        payload = prefix + chunk(b"ALPH", mask) + color[12:]
        data = b"RIFF" + len(payload).to_bytes(4, "little") + payload
        assert codec.decode(data) == (w, h, expected)
        yield data


def alpha_mapping(codec):
    original = bytes((i * 13 + 19) & 255 for i in range(256 * 4))
    source = bytearray(original)
    source[3::4] = bytes(range(256))
    before = bytes(source)
    table = bytes(255 - i if i != 127 else 0 for i in range(256))
    for effort in (0, 1):
        exact = codec.encode(source, 16, 16, effort=effort, quality=100)
        for settings, expected in (
            (dict(alpha_lut=memoryview(table)), table),
            (
                dict(alpha_levels=4),
                bytes(((i * 3 + 127) // 255) * 85 for i in range(256)),
            ),
            (dict(alpha_levels=256), bytes(range(256))),
            (dict(alpha_lut=b"\xff" * 256), b"\xff" * 256),
        ):
            mapped = codec.encode(
                source, 16, 16, effort=effort, quality=100, **settings
            )
            manual = bytearray(source)
            manual[3::4] = expected
            assert mapped == codec.encode(manual, 16, 16, effort=effort, quality=100)
            assert codec.decode(mapped)[2][3::4] == expected
            assert exact == codec.encode(before, 16, 16, effort=effort, quality=100)
            assert source == before
    for settings in (
        dict(alpha_lut=table[:255]),
        dict(alpha_lut=table + b"x"),
        dict(alpha_levels=0),
        dict(alpha_levels=257),
        dict(alpha_lut=table, alpha_levels=4),
    ):
        with unittest.TestCase().assertRaises(ValueError):
            codec.encode(source, 16, 16, **settings)
    for settings in (
        dict(alpha_levels=True),
        dict(alpha_lut=1024),
        dict(alpha_lut=memoryview(before)[::4]),
    ):
        with unittest.TestCase().assertRaises(TypeError):
            codec.encode(source, 16, 16, **settings)
    with unittest.TestCase().assertRaises(ValueError):
        codec.encode(source, 16, 16, lossless=True, alpha_lut=table)


def lossy(codec):
    # Golden hashes of RGBA after encoding with libwebp 1.6.0 method 0 and
    # decoding with WebPDecodeRGBAInto. This also checks the x64 SIMD ports.
    cases = (
        (1, 1, 0, "7d344164a9a6284ee81dc0624a9c13457bf53284e1f6e2861f13f0b2ecdc4713"),
        (
            7,
            19,
            100,
            "298dbb612af44dd021463bd476baa475281f36c33223632935e4c6df60092dc0",
        ),
        (
            32,
            40,
            25,
            "6c4081aa37b3f7e67c338d2f0b26bd3a7f6484ccf5d8aeb3de65a54c0647ecf0",
        ),
        (
            191,
            113,
            90,
            "ad5321eca8d74d90459dc8d8843297d401ac65b67f3ccf5b6b0c775feae0b1d5",
        ),
        (
            269,
            131,
            53,
            "98462db6e6bce37d199c01a80c8261929c6f2c23caac66814fab5c378c31d648",
        ),
        (
            389,
            319,
            75,
            "fe4aab81cf0a8edc373f9088d2c31ff8a268b80949b4e2cc92fac70f9f554e2a",
        ),
        (
            257,
            201,
            60,
            "90555e30299c8cf694d6da9690612d2009c19a955abd76911fffcfa608aa13a3",
        ),
        (
            193,
            173,
            85,
            "ec063bc75685f70f9cacfaeba8579b364f5879e9af0bb58e8f9fa641d1d44666",
        ),
    )
    results = []
    for j, (w, h, quality, expected) in enumerate(cases):
        raw = bytearray(random.Random(1420 + j).randbytes(w * h * 4))
        if not j % 2:
            raw[3::4] = b"\xff" * (w * h)
        if j == 5:
            raw[3::4] = bytes((x // 12 * 30) & 255 for x in range(w)) * h
        if j >= 6:
            # One non-opaque pixel after several completely opaque stripes.
            # Exercise the final SIMD group and an unpaired scalar edge.
            raw[3::4] = b"\xff" * (w * h)
            index = w * h - (2 if j == 6 else w + 1)
            raw[index * 4 + 3] = 0 if j == 6 else 254
        data = codec.encode(bytes(raw), w, h, quality=quality)
        if quality == 75:
            assert data == codec.encode(bytes(raw), w, h)
        assert data[:4] == b"RIFF" and data[8:12] == b"WEBP" and b"VP8 " in data
        assert len(data) == int.from_bytes(data[4:8], "little") + 8
        out = bytearray(len(raw)) + b"\xc3" * 7
        assert codec.decode_into(data, out) == (w, h)
        assert out[-7:] == b"\xc3" * 7
        assert out[:-7][3::4] == raw[3::4]
        assert hashlib.sha256(out[:-7]).hexdigest() == expected, (j, w, h, quality)
        assert codec.decode(data) == (w, h, out[:-7])
        with unittest.TestCase().assertRaises(ValueError):
            codec.decode(data, max_pixels=w * h - 1)
        results.append(data)
        # Also verify higher effort: valid VP8, exact alpha, deterministic across threads.
        cdata = codec.encode(bytes(raw), w, h, effort=1, quality=quality)
        if quality == 75:
            assert cdata == codec.encode(bytes(raw), w, h, effort=1)
        assert cdata[:4] == b"RIFF" and cdata[8:12] == b"WEBP" and b"VP8 " in cdata
        assert len(cdata) == int.from_bytes(cdata[4:8], "little") + 8
        out[:] = b"\x00" * (len(raw)) + b"\xc3" * 7
        assert codec.decode_into(cdata, out) == (w, h)
        assert out[-7:] == b"\xc3" * 7
        assert out[:-7][3::4] == raw[3::4]
        assert codec.decode(cdata) == (w, h, out[:-7])
        results.append(cdata)
    results.extend(gradient_masks(codec))
    alpha_mapping(codec)
    for effort in (0, 1):
        for quality in (-1, 101, 2**40):
            with unittest.TestCase().assertRaises(ValueError):
                codec.encode(b"RGBA", 1, 1, effort=effort, quality=quality)
        for quality in (False, 50.0, "75"):
            with unittest.TestCase().assertRaises(TypeError):
                codec.encode(b"RGBA", 1, 1, effort=effort, quality=quality)
        with unittest.TestCase().assertRaises(ValueError):
            codec.encode(b"RGBA" * 16384, 1, 16384, effort=effort)
    for settings in (dict(effort=-1), dict(effort=2), dict(lossless=True, effort=3)):
        with unittest.TestCase().assertRaises(ValueError):
            codec.encode(b"RGBA", 1, 1, **settings)
    for settings in (
        dict(lossless=1),
        dict(effort=False),
        dict(effort=1.0),
        dict(quality=None),
    ):
        with unittest.TestCase().assertRaises(TypeError):
            codec.encode(b"RGBA", 1, 1, **settings)
    assert b"VP8 " in codec.encode(b"RGBA", 1, 1, quality=100)
    assert b"VP8L" in codec.encode(b"RGBA", 1, 1, lossless=True, quality=0)
    return results


def roundtrip(codec, rgba, w, h):
    modes = {}
    out = bytearray(len(rgba) + 37)
    for effort in range(3):
        webp = codec.encode(rgba, w, h, lossless=True, effort=effort)
        assert codec.decode(webp) == (w, h, rgba)
        out[:] = b"\x95" * len(out)
        assert codec.decode_into(webp, out) == (w, h)
        assert out[:-37] == rgba and out[-37:] == b"\x95" * 37
        modes[effort] = webp
    return modes


def test(threads, lossy_only=False):
    cases = []
    with quickwebp.Codec(threads=threads) as codec:
        cases.extend(lossy(codec))
        if lossy_only:
            return cases
        for i, (w, h) in enumerate(
            [
                (1, 1),
                (3, 17),
                (15, 19),
                (31, 101),
                (65, 257),
                (512, 513),
                (641, 295),
                (1523, 79),
            ]
        ):
            # Include partially and fully transparent colors.
            row = bytes(((j * (137 + 2 * i)) ^ (j >> 4)) & 255 for j in range(4 * w))
            pixels = row * h
            cases.append(roundtrip(codec, pixels, w, h))
        with unittest.TestCase().assertRaises(ValueError):
            codec.decode_into(cases[-1][0], bytearray(3))
        with unittest.TestCase().assertRaises(ValueError):
            codec.decode(cases[-1][1], max_pixels=64)
        with unittest.TestCase().assertRaises(RuntimeError):
            with ThreadPoolExecutor(1) as pool:
                pool.submit(codec.encode, b"ABCD", 1, 1).result()
    with unittest.TestCase().assertRaises(RuntimeError):
        codec.decode(cases[-1][0])
    return cases


def interchange(path):
    checked = 0
    with quickwebp.Codec() as codec:
        for line in path.read_text().splitlines():
            w, h, src, fast, compact = line.split()
            modes = roundtrip(codec, Path(src).read_bytes(), int(w), int(h))
            if (
                modes[0] != Path(fast).read_bytes()
                or modes[1] != Path(compact).read_bytes()
            ):
                raise ValueError(f"Different bitstream for {src}")
            checked += 1
    print("Both encoders matched the external reference files for", checked, "images.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    scope = parser.add_mutually_exclusive_group()
    scope.add_argument("--reference", type=Path)
    scope.add_argument(
        "--lossy-only", action="store_true", help="check both VP8 presets"
    )
    parser.add_argument("--expect-isa", choices=("sse2", "ssse3", "avx2"))
    args = parser.parse_args()
    if not __debug__:
        parser.error("Run without -O so the checks are enabled")
    if args.expect_isa:
        base = quickwebp._ROOT
        if (base / "_quickwebp").is_dir():
            base /= "_quickwebp"
        if sys.platform == "linux":
            if base.name != "_quickwebp":
                base /= ".cache"
            folders = {
                "sse2": "",
                "ssse3": "glibc-hwcaps/x86-64-v2",
                "avx2": "glibc-hwcaps/x86-64-v3",
            }
            expected = base / folders[args.expect_isa] / "libquickwebp.so"
        elif sys.platform == "win32":
            folder = base if args.expect_isa == "sse2" else base / args.expect_isa
            expected = folder / "quickwebp.dll"
        else:
            parser.error("--expect-isa applies to Windows and Linux x86-64 builds")
        if quickwebp._library != expected:
            raise RuntimeError(f"Expected {args.expect_isa}, got {quickwebp._library}")
    print(sys.version, flush=True)
    print(
        "Selected",
        quickwebp._library.relative_to(quickwebp._ROOT),
        flush=True,
    )
    with ThreadPoolExecutor(3) as pool:
        cases = list(pool.map(test, (0, 1, 2, 3, 16), repeat(args.lossy_only)))
    assert all(c == cases[0] for c in cases)
    if args.lossy_only:
        print("Verified both VP8 presets across five worker settings.")
        fingerprint = hashlib.sha256()
        for data in cases[0]:
            fingerprint.update(data)
        print(f"Fixture files SHA-256  {fingerprint.hexdigest()}")
        return
    print(
        "Verified five encoding settings, libwebp pixel hashes, parallel callers, output padding "
        "and ownership in five worker configurations.",
        flush=True,
    )
    if args.reference:
        interchange(args.reference)


if __name__ == "__main__":
    main()
