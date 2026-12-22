"""Exercise the local codec with synthetic images and optional reference files."""

import argparse
import sys
import unittest
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE if (HERE / "quickwebp.py").is_file() else HERE.parent
sys.path.insert(0, str(ROOT))
import quickwebp  # noqa: E402


def roundtrip(codec, rgba, w, h):
    modes = {}
    out = bytearray(len(rgba) + 37)
    for mode in ("fast", "compact"):
        webp = codec.encode(rgba, w, h, mode=mode)
        assert codec.decode(webp) == (w, h, rgba)
        out[:] = b"\x95" * len(out)
        assert codec.decode_into(webp, out) == (w, h)
        assert out[:-37] == rgba and out[-37:] == b"\x95" * 37
        modes[mode] = webp
    return modes


def test(threads):
    cases = []
    with quickwebp.Codec(threads=threads) as codec:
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
            codec.decode_into(cases[-1]["fast"], bytearray(3))
        with unittest.TestCase().assertRaises(ValueError):
            codec.decode(cases[-1]["compact"], max_pixels=64)
        with unittest.TestCase().assertRaises(RuntimeError):
            with ThreadPoolExecutor(1) as pool:
                pool.submit(codec.encode, b"ABCD", 1, 1).result()
    with unittest.TestCase().assertRaises(RuntimeError):
        codec.decode(cases[0]["fast"])
    return cases


def interchange(path):
    checked = 0
    with quickwebp.Codec() as codec:
        for line in path.read_text().splitlines():
            w, h, src, fast, compact = line.split()
            modes = roundtrip(codec, Path(src).read_bytes(), int(w), int(h))
            if (
                modes["fast"] != Path(fast).read_bytes()
                or modes["compact"] != Path(compact).read_bytes()
            ):
                raise ValueError(f"Different bitstream for {src}")
            checked += 1
    print("Both encoders matched the external reference files for", checked, "images.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--reference", type=Path)
    parser.add_argument("--expect-isa", choices=("sse2", "ssse3", "avx2"))
    args = parser.parse_args()
    if not __debug__:
        parser.error("Run without -O so the checks are enabled")
    if args.expect_isa:
        folder = ROOT if args.expect_isa == "sse2" else ROOT / args.expect_isa
        if quickwebp._library != folder / "quickwebp.dll":
            raise RuntimeError(f"Expected {args.expect_isa}, got {quickwebp._library}")
    print(sys.version, flush=True)
    print(
        "Selected",
        quickwebp._library.relative_to(ROOT),
        flush=True,
    )
    with ThreadPoolExecutor(3) as pool:
        cases = list(pool.map(test, (0, 1, 2, 3, 16)))
    assert all(c == cases[0] for c in cases)
    print(
        "Verified both modes, parallel callers, output padding and ownership in five worker configurations.",
        flush=True,
    )
    if args.reference:
        interchange(args.reference)


if __name__ == "__main__":
    main()
