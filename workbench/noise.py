"""Deterministic high-entropy frames. Exercise single-pixel exceptions."""

import ctypes as C
import json
import random
from collections import Counter
from io import BytesIO
from statistics import median

from corpus import bench
from native_timer import decode_ms, encode_ms
from PIL import Image
from results_dir import artifact


def noise(seed, w, h, channels, alpha):
    rng = random.Random(seed)
    n = w * h
    data = bytearray(rng.randbytes(4 * n))
    if channels == 1:
        data[0::4] = data[2::4] = data[1::4]
    if channels != 4:
        data[3::4] = bytes([alpha]) * n
    return data


def verify():
    encs = {k: bench.Codec(bench.tuned, 1, k) for k in (0, 1, 2)}
    decs = {f"Quick {k}": codec for k, codec in encs.items()}
    for k, j in [("WLL", 0), ("libwebp", 1), ("WPD", 2)]:
        decs[k] = bench.Codec(bench.stock, j)
    decs.update(
        {
            "zenwebp": bench.Codec(bench.challengers, 0),
            "image-webp": bench.Codec(bench.challengers, 1),
        }
    )
    stats = Counter()
    for i, (w, h) in enumerate(
        [(213, 157), (224, 159), (511, 523), (1537, 413), (16383, 3), (7, 5041)]
    ):
        for ch in (1, 3, 4):
            for alpha in (0, 1, 253, 255) if ch != 4 else (255,):
                pixels = noise(6187 + i * 19 + ch, w, h, ch, alpha)
                out = C.create_string_buffer(4 * w * h)
                offsets = [None]
                if ch != 4:
                    offsets += [7, 4 * (w - 1) + 3, -1]
                if ch == 1:
                    offsets += [4, 4 * (w * h // 2) + 2, -4]
                for pos in offsets:
                    if pos is not None:
                        pixels[pos] ^= 137
                    img = (w, h, bytes(pixels))
                    stream = encs[0].encode(img, True)
                    assert bool(stream[24] & 16) == (min(pixels[3::4]) < 255)
                    for k in (1, 2):
                        assert encs[k].encode(img, True) == stream, (ch, w, h, pos, k)
                    for name, dec in decs.items():
                        C.memset(out, 0xA5, len(out))
                        try:
                            dec.decode(img, stream, out)
                        except Exception as exc:
                            raise ValueError((ch, w, h, pos, name)) from exc
                        assert out.raw == pixels, (ch, w, h, pos, name)
                        stats[name] += 1
                    with Image.open(BytesIO(stream)) as im:
                        assert im.convert("RGBA").tobytes() == pixels
                    stats["Pillow"] += 1
                    if pos is not None:
                        stats["single-byte changes"] += 1
                        pixels[pos] ^= 137
                    else:
                        stats["originals"] += 1
                        stats["fixed width"] += 0 <= len(stream) - w * h * ch < 64
                    stats["total"] += 1
    print(stats)
    return dict(stats)


def measure():
    probs = []
    for w, h in [(513, 517), (2047, 1025), (3840, 2160)]:
        for ch in (1, 3, 4):
            pix = bytes(noise(64280 + ch, w, h, ch, 255))
            img = w, h, pix
            out = C.create_string_buffer(len(pix))
            encs = {
                k: bench.Codec(lib, mode, workers)
                for (k, lib, mode, workers) in [
                    ("WLL Fast", bench.stock, 0, 1),
                    ("Fast 1", bench.tuned, 0, 1),
                    ("Fast auto", bench.tuned, 0, 0),
                    ("Compact auto", bench.tuned, 1, 0),
                    ("Compact 1", bench.tuned, 1, 1),
                ]
            }
            decs = {
                k: bench.Codec(lib, mode, workers)
                for (k, lib, mode, workers) in [
                    ("WPD auto", bench.stock, 2, 0),
                    ("Quick auto", bench.tuned, 0, 0),
                    ("Quick 1", bench.tuned, 0, 1),
                    ("libwebp", bench.stock, 1, 1),
                ]
            }
            streams = {k: v.encode(img, True) for k, v in encs.items()}
            key = "Compact auto"
            for preset in ("Fast", "Compact"):
                if streams[preset + " 1"] != streams[preset + " auto"]:
                    raise ValueError((w, h, ch, preset, "different worker output"))
            for v in [streams[key], streams["Fast auto"], streams["WLL Fast"]]:
                for decoder in ("libwebp", "Quick 1", "Quick auto"):
                    decode_ms(decs[decoder], img, v, out, 1)
            funcs = {
                k: (lambda v=v, k=k: encode_ms(v, img, len(streams[k]), 1))
                for k, v in encs.items()
            }
            funcs.update(
                {
                    k: (lambda v=v: decode_ms(v, img, streams[key], out, 1))
                    for k, v in decs.items()
                }
            )
            times = {k: [] for k in funcs}
            keys = list(funcs)
            rng = random.Random(8265)
            for i in range(8):
                rng.shuffle(keys)
                for k in keys:
                    t = funcs[k]()
                    if i:
                        times[k].append(t)
            probs.append(
                dict(
                    width=w,
                    height=h,
                    channels=ch,
                    sizes={k: len(v) for k, v in streams.items()},
                    ms=times,
                )
            )
            print(w, h, ch, {k: round(median(v), 3) for k, v in times.items()})
    return probs


if __name__ == "__main__":
    stats = verify()
    values = measure()
    artifact("noise.json").write_text(
        json.dumps(dict(verify=stats, measure=values), indent=2) + "\n"
    )
