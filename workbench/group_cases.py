"""Independent VP8L streams for checking changes of prefix-code group.

See https://developers.google.com/speed/webp/docs/webp_lossless_bitstream_specification
The expected pixels come from the writer's literal, cache and copy operations.
No production codec is involved in constructing them.
"""

import argparse
import ctypes
import json
from pathlib import Path

from corpus import bench
from results_dir import artifact
from transform_cases import REVERSE, Bits


def codebook(bits, size, symbols):
    """Emit a complete fixed-depth tree over selected symbols, with holes."""
    symbols = sorted(symbols)
    depth = len(symbols).bit_length() - 1
    assert 1 <= depth <= 8 and len(symbols) == 1 << depth
    assert len(set(symbols)) == len(symbols) and 0 <= symbols[0] <= symbols[-1] < size
    order = [17, 18, 0, 1, 2, 3, 4, 5, 16, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15]
    end = max(4, order.index(depth) + 1)
    bits.put(0, 1)
    bits.put(end - 4, 4)
    for symbol in order[:end]:
        bits.put(int(symbol in (0, depth)), 3)
    bits.put(0, 1)
    bits.put(sum(1 << x for x in symbols), size)
    return {value: REVERSE[index] >> (8 - depth) for index, value in enumerate(symbols)}


def prefix(value):
    v = value - 1
    if v < 2:
        return v, 0, 0
    extra = v.bit_length() - 2
    return 2 * extra + (v >> extra), v & ((1 << extra) - 1), extra


def fixture(w, h, tile_bits, groups, cache_bits, seed):
    bits = Bits()
    bits.put(0x2F, 8)
    bits.put(w - 1, 14)
    bits.put(h - 1, 14)
    bits.put(1, 4)
    bits.put(0, 1)
    bits.put(int(bool(cache_bits)), 1)
    if cache_bits:
        bits.put(cache_bits, 4)
    bits.put(int(groups > 1), 1)
    if groups > 1:
        bits.put(tile_bits - 2, 3)
    tile = 1 << tile_bits
    columns = (w + tile - 1) // tile
    rows = (h + tile - 1) // tile
    order = [(x + 3 * y + x // 3) % groups for y in range(rows) for x in range(columns)]
    assert max(order) + 1 == groups
    if groups > 1:
        bits.put(0, 1)
        meta = codebook(bits, 280, range(groups))
        for value in (0, 0, 255, 0):
            bits.uniform(value)
        for group in order:
            bits.put(meta[group], groups.bit_length() - 1)

    ncache = 1 << cache_bits if cache_bits else 0
    cache = [0] * ncache
    slots = [j * (ncache - 1) // (min(ncache, 64) - 1) for j in range(min(ncache, 64))]
    greens = 232 - len(slots)
    tables = []
    for group in range(groups):
        # The alphabets really change. Alpha can be any byte, even on adjacent tiles.
        a = (0, 255, 1, 254, 31, 128, 200, 17)[(group + seed) % 8]
        green = codebook(
            bits,
            280 + ncache,
            [*range(greens), *range(256, 280), *(280 + x for x in slots)],
        )
        rd, bd = 3 + group % 6, 3 + (3 * group + seed) % 6
        red = sorted({(x * 41 + group * 17) % 256 for x in range(1 << rd)})
        blue = sorted({(x * 27 + group * 31) % 256 for x in range(1 << bd)})
        codebook(bits, 256, red)
        codebook(bits, 256, blue)
        bits.uniform(a)
        distance = codebook(bits, 40, range(32))
        tables.append((a, green, red, blue, distance, rd, bd))

    raw = bytearray()
    position = 0
    last_slot = 0
    while position < w * h:
        y, x = divmod(position, w)
        group = order[(y >> tile_bits) * columns + (x >> tile_bits)]
        alpha, green, red, blue, distance, rd, bd = tables[group]
        seed = (1664525 * seed + 1013904223) & 0xFFFFFFFF
        count = 1
        if position and (
            position % 65521 == 13 or seed & 127 < 3 or x % tile == tile - 1
        ):
            # Cross multiple groups and rows. Codes 1 and 2 mean up and left.
            count = min(
                w * h - position,
                4096 if position % 65521 == 13 else 1 + (seed >> 16) % 19,
            )
            length, extra, size = prefix(count)
            bits.put(green[256 + length], 8)
            bits.put(extra, size)
            dist = (1, min(w, position), 1 + (seed >> 10) % min(65000, position))[
                seed % 3
            ]
            symbol, extra, size = prefix(
                2 if dist == 1 else 1 if dist == w else 120 + dist
            )
            bits.put(distance[symbol], 5)
            bits.put(extra, size)
            pixel = None
        elif ncache and ((seed >> 15) & 3) == 0:
            # Include untouched entries, the highest slot and recent colors.
            slot = (
                last_slot
                if last_slot in slots and seed & 1
                else slots[(seed >> 8) % len(slots)]
            )
            bits.put(green[280 + slot], 8)
            pixel = cache[slot]
        else:
            g = (seed >> 9) % greens
            ri = (seed >> 22) % len(red)
            bi = (seed >> 1) % len(blue)
            bits.put(green[g], 8)
            bits.put(REVERSE[ri] >> (8 - rd), rd)
            bits.put(REVERSE[bi] >> (8 - bd), bd)
            pixel = alpha << 24 | red[ri] << 16 | g << 8 | blue[bi]
        for _ in range(count):
            if pixel is None:
                i = (position - dist) * 4
                r, g, b, a = raw[i : i + 4]
                color = (a << 24) | (r << 16) | (g << 8) | b
            else:
                color = pixel
                a, r, g, b = (
                    color >> 24,
                    (color >> 16) & 255,
                    (color >> 8) & 255,
                    color & 255,
                )
            if ncache:
                last_slot = ((color * 0x1E35A7BD) & 0xFFFFFFFF) >> (32 - cache_bits)
                cache[last_slot] = color
            raw.extend((r, g, b, a))
            position += 1
    return (w, h, bytes(raw)), bits.finish()


def cases():
    # Single-group decodes can postpone cache insertion until the next hit.
    for i in [1, 8, 11]:
        yield f"single-cache-{i}", *fixture(521, 281, 7, 1, i, 151 + i)
    for i, cache_bits in enumerate([0, *range(1, 12)]):
        w, h = (513 + i, 261 - i) if i < 9 else (769 + i, 513)
        groups = (2, 4, 8)[i % 3]
        yield (
            f"groups-{groups}-cache-{cache_bits}",
            *fixture(w, h, 7, groups, cache_bits, i + 1),
        )
    for tile_bits in (4, 5, 6, 7, 8, 9):
        yield (
            f"tile-{tile_bits}",
            *fixture(1025, 577, tile_bits, 4, 0 if tile_bits % 2 else 8, tile_bits),
        )


def check(lib, directory=None):
    if directory is not None:
        directory.mkdir(parents=True, exist_ok=True)
    codecs = [("libwebp", bench.Codec(bench.stock, 1, 1))]
    codecs.extend((str(n), bench.Codec(lib, 0, n)) for n in (1, 2, 4, 8, 12, 16, 0))
    records = []
    count = pixels = 0
    for name, image, data in cases():
        w, h, expected = image
        out = ctypes.create_string_buffer(len(expected))
        for mode, codec in codecs:
            ctypes.memset(out, 0xED, len(expected))
            try:
                codec.decode(image, data, out)
            except ValueError as exc:
                raise AssertionError((name, mode)) from exc
            if out.raw != expected:
                at = next(
                    i for i, (a, b) in enumerate(zip(out.raw, expected)) if a != b
                )
                raise AssertionError((name, mode, at))
        if directory is not None:
            rgba = directory / f"{name}.rgba"
            webp = directory / f"{name}.webp"
            rgba.write_bytes(expected)
            webp.write_bytes(data)
            records.append((w, h, rgba, webp))
        count += 1
        pixels += w * h
    return dict(images=count, pixels=pixels, decodes=count * len(codecs)), records


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--lib", default="tuned")
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    report, _ = check(bench.library(args.lib), args.output)
    result = json.dumps(report, indent=2)
    artifact("group-cases.json").write_text(result + "\n")
    print(result)
