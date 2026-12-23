"""Independent small VP8L writer and scalar pixel model for valid transform orders.

See https://developers.google.com/speed/webp/docs/webp_lossless_bitstream_specification
The writer deliberately uses literals only. It never calls a production encoder.
"""

import ctypes
import itertools
import json
import struct

from corpus import bench
from results_dir import artifact

PREDICT, COLOR, SUB_GREEN, INDEX = range(4)
CTE = (0xE7, 0x13, 0x2D, 255)
STEP = (37, 147, 19, 131)
BLACK = (0, 0, 0, 255)
REVERSE = tuple(int(f"{n:08b}"[::-1], 2) for n in range(256))


class Bits:
    def __init__(self):
        self.data = bytearray()
        self.pending = self.length = 0

    def put(self, value, width):
        if not 0 <= value < 1 << width:
            raise ValueError((value, width))
        self.pending |= value << self.length
        self.length += width
        while self.length >= 8:
            self.data.append(self.pending & 255)
            self.pending >>= 8
            self.length -= 8

    def uniform(self, value):
        self.put(5, 3)  # Simple code with one eight-bit symbol.
        self.put(value, 8)

    def metadata(self, pixel):
        self.put(0, 1)  # Disable color cache.
        r, g, b, a = pixel
        for symbol in (g, r, b, a, 0):
            self.uniform(symbol)

    def literals(self, pixels):
        self.put(0, 3)  # No more transforms, no color cache, one prefix group.
        for channel in range(4):
            self.put(0, 1)  # Normal code lengths.
            self.put(8, 4)
            for i in range(12):
                self.put(int(i in (2, 11)), 3)  # Symbols 0 and 8.
            self.put(0, 1)
            self.put((1 << 256) - 1, 256)
            if channel == 0:
                self.put(0, 24)  # No backward copies.
        self.uniform(0)
        for r, g, b, a in pixels:
            for x in (g, r, b, a):
                self.put(REVERSE[x], 8)

    def finish(self):
        self.put(0, -self.length % 8)
        n = len(self.data)
        padded = bytes(self.data) + bytes(n % 2)
        return (
            struct.pack("<4sI8sI", b"RIFF", 12 + len(padded), b"WEBPVP8L", n) + padded
        )


def avg(p, q):
    return tuple((a + b) // 2 for a, b in zip(p, q))


def clip(x):
    return min(max(0, x), 255)


def estimate(mode, rows, i, w):
    if i == 0:
        return BLACK
    if i < w:
        return rows[i - 1]
    if i % w == 0:
        return rows[i - w]
    left, top = rows[i - 1], rows[i - w]
    tl, tr = rows[i - w - 1], rows[i - w + 1]
    if mode < 5:
        return (BLACK, left, top, tr, tl)[mode]
    if mode == 5:
        return avg(avg(left, tr), top)
    if mode <= 9:
        return avg(*((left, tl), (left, top), (tl, top), (top, tr))[mode - 6])
    if mode == 10:
        return avg(avg(left, tl), avg(top, tr))
    if mode == 11:

        def distance(q):
            return sum(abs(a - b) for a, b in zip(q, tl))

        return left if distance(top) < distance(left) else top
    if mode == 12:
        return tuple(clip(a + b - c) for a, b, c in zip(left, top, tl))
    if mode == 13:
        return tuple(clip(x + int((x - y) / 2)) for x, y in zip(avg(left, top), tl))
    raise ValueError(mode)


def delta(x, coeff):
    def signed(n):
        return (n + 128) % 256 - 128

    return signed(x) * signed(coeff) // 32


def transform(op, source, width, mode, inverse=False):
    sign = 1 if inverse else -1
    dest = []
    for i, pixel in enumerate(source):
        r, g, b, a = pixel
        if op == SUB_GREEN:
            dest.append(((r + sign * g) % 256, g, (b + sign * g) % 256, a))
        elif op == COLOR:
            changed = (r + sign * delta(g, CTE[2])) % 256
            diff = delta(g, CTE[1]) + delta(changed if inverse else r, CTE[0])
            dest.append((changed, g, (b + sign * diff) % 256, a))
        elif op == PREDICT:
            pred = estimate(mode, dest if inverse else source, i, width)
            dest.append(tuple((p + sign * q) % 256 for p, q in zip(pixel, pred)))
        else:
            raise ValueError(op)
    return dest


def fixture(order, w, h, mode, depth):
    bits = Bits()
    bits.put(0x2F, 8)
    bits.put(w - 1, 14)
    bits.put(h - 1, 14)
    bits.put(1, 4)  # Alpha hint, version zero.
    for op in order:
        bits.put(1, 1)
        bits.put(op, 2)
        if op in (PREDICT, COLOR):
            bits.put(0, 3)  # 4 by 4 region.
            bits.metadata((0, mode, 0, 255) if op == PREDICT else CTE)
        elif op == INDEX:
            bits.put((1 << depth) - 1, 8)
            bits.metadata(STEP)
    if INDEX in order:
        # Construct the picture at the point where it has a small palette.
        # Work backward to get the input, then forward from the packed indices.
        split = order.index(INDEX)
        per_byte = 8 // depth
        width = (w + per_byte - 1) // per_byte
        pixels, encoded = [], []
        for y in range(h):
            row = bytearray(width)
            for x in range(w):
                k = ((x * 53 + y * 151) ^ (x * y // 3)) % (1 << depth)
                pixels.append(tuple((step * (k + 1)) % 256 for step in STEP))
                row[x // per_byte] |= k << (depth * (x % per_byte))
            encoded.extend((0, v, 0, 255) for v in row)
        for op in reversed(order[:split]):
            pixels = transform(op, pixels, w, mode, True)
        remaining = order[split + 1 :]
    else:
        width = w
        pixels = [
            tuple((i * j + (i // w) * (j + 2) + (i >> 2)) % 256 for j in STEP)
            for i in range(w * h)
        ]
        encoded, remaining = pixels, order
    for op in remaining:
        encoded = transform(op, encoded, width, mode)
    bits.literals(encoded)
    return (w, h, bytes(itertools.chain.from_iterable(pixels))), bits.finish()


def cases():
    for length in range(5):
        for order in itertools.permutations(range(4), length):
            for depth in (1, 2, 4, 8) if INDEX in order else (8,):
                name = "".join("pcgi"[x] for x in order) or "literal"
                yield f"{name}-{depth}", *fixture(order, 27, 21, 11, depth)
    for mode in range(14):
        for w, h in ((1, 9), (33, 1), (17, 7), (73, 37)):
            yield f"mode{mode}-{w}x{h}", *fixture((PREDICT,), w, h, mode, 8)


def check(lib, directory=None):
    if directory is not None:
        directory.mkdir(parents=True, exist_ok=True)
    codecs = [("libwebp", bench.Codec(bench.stock, 1))]
    codecs.extend((str(n), bench.Codec(lib, 0, n)) for n in (1, 2, 0))
    count = pixels = 0
    examples = []
    for name, image, buf in cases():
        w, h, raw = image
        out = ctypes.create_string_buffer(len(raw))
        for kind, codec in codecs:
            ctypes.memset(out, 0x5A, len(raw))
            try:
                codec.decode(image, buf, out)
            except ValueError as exc:
                raise ValueError((name, kind, "decode")) from exc
            if out.raw != raw:
                i = next(i for i, (x, y) in enumerate(zip(out.raw, raw)) if x != y)
                raise ValueError((name, kind, i, raw[i], out.raw[i]))
        if directory is not None:
            rgba = directory / f"{name}.rgba"
            webp = directory / f"{name}.webp"
            rgba.write_bytes(raw)
            webp.write_bytes(buf)
            examples.append((w, h, rgba, webp))
        count += 1
        pixels += w * h
    return dict(
        orders=65, cases=count, pixels=pixels, decodes=count * len(codecs)
    ), examples


if __name__ == "__main__":
    report, _ = check(bench.tuned)
    print(report)
    artifact("transforms.json").write_text(json.dumps(report, indent=2) + "\n")
