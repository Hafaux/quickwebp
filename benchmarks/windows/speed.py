"""Measure Windows DLLs on trusted still WebPs or 8-bit PNGs."""

import argparse
import ctypes as C
import hashlib
import json
import os
import random
import sys
from contextlib import ExitStack
from pathlib import Path
from statistics import median

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from quickwebp import Codec, _library  # noqa: E402

BINARY = _library.parent

PTR, INT, SIZE = C.c_void_p, C.c_int, C.c_size_t
FAIL = (1 << 64) - 1
LIMIT = 32_000_000


def load_dll(name, timer=False):
    lib = C.CDLL(str(BINARY / name))
    api = {
        "create": (PTR, [INT]),
        "destroy": (None, [PTR]),
        "encode_image": (SIZE, [PTR, INT, PTR, INT, INT, C.POINTER(PTR)]),
        "release_image": (None, [INT, PTR]),
        "decode_image": (INT, [PTR, INT, PTR, SIZE, INT, INT, PTR]),
    }
    if timer:
        api.update(
            {
                "time_encode": (
                    C.c_uint64,
                    [PTR, PTR, PTR, INT, PTR, INT, INT, SIZE, INT],
                ),
                "time_decode": (
                    C.c_uint64,
                    [PTR, PTR, INT, PTR, SIZE, INT, INT, PTR, PTR, INT],
                ),
            }
        )
    for name, (result, args) in api.items():
        if hasattr(lib, "qw_create"):
            setattr(lib, name, getattr(lib, "qw_" + name))
        fn = getattr(lib, name)
        fn.restype = result
        fn.argtypes = args
    return lib


class Session:
    def __init__(self, stack, dll, mode, workers):
        self.lib = dll
        self.mode = mode
        self.ctx = dll.create(workers)
        if not self.ctx:
            raise RuntimeError("Could not start codec")
        self.borrowed = None
        stack.callback(self.close)

    def close(self):
        self.lib.destroy(self.ctx)
        self.borrowed = None

    def encode(self, rgba, w, h):
        address = PTR()
        n = self.lib.encode_image(self.ctx, self.mode, rgba, w, h, C.byref(address))
        if not n or not address:
            raise RuntimeError("Encoding failed")
        try:
            return C.string_at(address, n)
        finally:
            self.lib.release_image(self.mode, address)

    def save_ns(self, timer, rgba, w, h, n, count):
        return timer.time_encode(
            self.lib.encode_image,
            self.lib.release_image,
            self.ctx,
            self.mode,
            rgba,
            w,
            h,
            n,
            count,
        )

    def reference(self, webp, w, h):
        if self.mode != 1:
            raise RuntimeError("The reference must be the stock libwebp decoder")
        out = C.create_string_buffer(4 * w * h)
        if not self.lib.decode_image(self.ctx, self.mode, webp, len(webp), w, h, out):
            raise ValueError("libwebp could not decode a comparison file")
        return out.raw

    def open_ns(self, timer, rgba, w, h, webp, out, count):
        # WPD borrows these objects until the next open or context release.
        previous = self.borrowed
        self.borrowed = (webp, out)
        result = timer.time_decode(
            self.lib.decode_image,
            self.ctx,
            self.mode,
            webp,
            len(webp),
            w,
            h,
            out,
            rgba,
            count,
        )
        del previous
        return result


def examples():
    # Deliberately small deterministic smoke tests. Supply real images to measure.
    for width, height in [(47, 29), (513, 319)]:
        row = bytearray(width * 4)
        pixels = bytearray()
        for y in range(height):
            for x in range(width):
                v = (x ^ y) & 255
                a = 255 if x > width // 3 else (0 if y & 8 else v)
                row[x * 4 : x * 4 + 4] = bytes((x & 255, y & 255, v, a))
            pixels.extend(row)
        yield f"synthetic-{width}x{height}", width, height, bytes(pixels), None


def read_files(paths):
    if not paths:
        yield from examples()
        return
    with Codec(threads=1) as decoder:
        for path in paths:
            if path.suffix.lower() == ".png":
                try:
                    from PIL import Image
                except ImportError as exc:
                    raise SystemExit(
                        "PNG loading needs Pillow. WebP needs no packages."
                    ) from exc
                with Image.open(path) as im:
                    w, h = im.size
                    if (
                        im.format != "PNG"
                        or im.n_frames != 1
                        or w * h > LIMIT
                        or max(w, h) > 16384
                    ):
                        raise ValueError(
                            f"{path} must be a still PNG up to {LIMIT} pixels"
                        )
                    with path.open("rb") as file:
                        if file.read(25)[24] > 8:
                            raise ValueError(
                                f"Expected up to 8 bits per channel in {path}"
                            )
                    yield path.name, w, h, im.convert("RGBA").tobytes(), None
            else:
                data = path.read_bytes()
                w, h, pixels = decoder.decode(data, max_pixels=LIMIT)
                yield path.name, w, h, bytes(pixels), data


def lossless_streams(name, files):
    for mode in ("Fast", "Compact"):
        if files[f"{mode} 1"] != files[f"{mode} auto"]:
            raise ValueError(f"{name} differed between {mode} worker settings")
    return {
        key: files[key]
        for key in (
            "WLL Fast",
            "Fast auto",
            "libwebp z0",
            "libwebp z0 MT",
            "Compact auto",
            "libwebp z6",
        )
        if key in files
    }


def lossy_streams(name, files, decoder, w, h, rgba):
    for mode in ("Quick", "Compact"):
        if files[f"{mode} 1"] != files[f"{mode} auto"]:
            raise ValueError(f"{name} differed between worker settings for {mode}")
    target = decoder.reference(files["libwebp m0"], w, h)
    alpha = rgba[3::4]
    for key, data in files.items():
        if data[:4] != b"RIFF" or data[8:12] != b"WEBP" or b"VP8 " not in data:
            raise ValueError(f"{name} is missing VP8 data for {key}")
        decoded = decoder.reference(data, w, h)
        if decoded[3::4] != alpha:
            raise ValueError(f"{name} changed transparency with {key}")
        if key in ("Quick 1", "Quick auto", "libwebp m0 MT") and decoded != target:
            raise ValueError(f"{name} differs from libwebp method 0 with {key}")
    return {
        k: files[k] for k in ("libwebp m0", "libwebp m4", "Quick auto", "Compact auto")
    }


def run_one(timer, encoders, decoders, image, rounds, rng, check_only, lossy):
    name, w, h, rgba, original = image
    if lossy and max(w, h) > 16383:
        raise ValueError(f"{name} exceeds the 16383-pixel VP8 dimension limit")
    out = C.create_string_buffer(w * h * 4)
    files = {key: codec.encode(rgba, w, h) for key, codec in encoders.items()}
    if lossy:
        streams = lossy_streams(name, files, decoders["libwebp"], w, h, rgba)
    else:
        streams = lossless_streams(name, files)
    if original is not None:
        streams["input"] = original
    times = {}
    hashes = {}
    count = 1 if check_only else min(128, max(1, 262144 // (w * h)))
    for label, payload in [("encode", None), *streams.items()]:
        task = "encode" if payload is None else "decode " + label
        codecs = encoders if payload is None else decoders
        if payload is not None:
            expected = decoders["libwebp"].reference(payload, w, h) if lossy else rgba
            hashes[label] = hashlib.sha256(expected).hexdigest()
            for key, codec in decoders.items():
                if codec.open_ns(timer, expected, w, h, payload, out, 1) == FAIL:
                    raise ValueError(f"Pixel mismatch in {name}, {label}, {key}")
            if label == "libwebp z0 MT":
                continue
        times[task] = {key: [] for key in codecs}
        order = list(codecs)
        for _ in range(rounds):
            rng.shuffle(order)
            for key in order:
                codec = codecs[key]
                if payload is None:
                    dt = codec.save_ns(timer, rgba, w, h, len(files[key]), count)
                else:
                    dt = codec.open_ns(timer, expected, w, h, payload, out, count)
                if dt == FAIL:
                    raise RuntimeError(f"Validation failed on {name}, {task}, {key}")
                times[task][key].append(dt / (1e6 * count))
    for key, codec in encoders.items():
        if codec.encode(rgba, w, h) != files[key]:
            raise RuntimeError(f"File changed while measuring {key}")
    print(f"Verified {name} ({w} x {h})", flush=True)
    return dict(
        name=name,
        width=w,
        height=h,
        sha256=hashlib.sha256(rgba).hexdigest(),
        decoded_sha256=hashes,
        encoded_sha256={k: hashlib.sha256(v).hexdigest() for k, v in files.items()},
        bytes={k: len(v) for k, v in files.items()},
        batch=count,
        ms=times,
    )


def report(rows):
    for task in dict.fromkeys(t for r in rows for t in r["ms"]):
        group = [r for r in rows if task in r["ms"]]
        print(f"\n{task}  ({len(group)} images, sum of per-image medians)")
        values = {
            key: sum(median(r["ms"][task][key]) for r in group)
            for key in group[0]["ms"][task]
        }
        for key in sorted(values, key=values.get):
            sizes = (
                f" {sum(r['bytes'][key] for r in group):12,d} bytes"
                if task == "encode"
                else ""
            )
            print(f"{key:18s} {values[key]:11.4f} ms{sizes}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("images", nargs="*", type=Path)
    parser.add_argument("--rounds", type=int, default=5)
    parser.add_argument("--lossy", action="store_true", help="compare VP8 stills")
    parser.add_argument(
        "--quality", type=int, help="lossy quality from 0 to 100, default 75"
    )
    parser.add_argument(
        "--z6", action="store_true", help="also measure libwebp level 6"
    )
    parser.add_argument(
        "--check-only", action="store_true", help="validate once and omit timings"
    )
    parser.add_argument("--json", type=Path, help="write all samples to a new file")
    args = parser.parse_args()
    if args.rounds < 1:
        parser.error("--rounds must be positive")
    if args.z6 and args.lossy:
        parser.error("--z6 is only available for lossless WebP")
    if args.quality is not None and (not args.lossy or not 0 <= args.quality <= 100):
        parser.error("--quality requires --lossy and an integer from 0 to 100")
    if args.lossy and args.quality is None:
        args.quality = 75
    if args.check_only and args.json:
        parser.error("Use --json only for real timings")
    if not args.images:
        print(
            "Using two synthetic checks. Supply real image paths for meaningful results."
        )
    if not (BINARY / "compare.dll").is_file():
        parser.error("This test needs compare.dll from the benchmark package")
    print("Selected", _library.relative_to(HERE))
    quick = load_dll("quickwebp.dll")
    ref = load_dll("compare.dll", timer=True)
    rng = random.Random(827491)
    with ExitStack() as stack:
        decoders = {
            "Quick 1": Session(stack, quick, 0, 1),
            "Quick auto": Session(stack, quick, 0, 0),
            "WPD 1": Session(stack, ref, 2, 1),
            "WPD auto": Session(stack, ref, 2, 0),
            "libwebp": Session(stack, ref, 1, 1),
        }
        if args.lossy:
            q = args.quality
            print(f"Comparing lossy WebP at quality {q}")
            encoders = {
                "Quick 1": Session(stack, quick, 256 + q, 1),
                "Quick auto": Session(stack, quick, 256 + q, 0),
                "Compact 1": Session(stack, quick, 512 + q, 1),
                "Compact auto": Session(stack, quick, 512 + q, 0),
                "libwebp m0": Session(stack, ref, 256 + q, 1),
                "libwebp m0 MT": Session(stack, ref, 256 + q, 2),
                "libwebp m4": Session(stack, ref, 512 + q, 2),
            }
            decoders["libwebp MT"] = Session(stack, ref, 4, 2)
            for t in (2, 3, 4, 6, 8):
                decoders[f"WPD {t}"] = Session(stack, ref, 2, t)
        else:
            decoders["WLL"] = Session(stack, ref, 0, 1)
            encoders = {
                "Fast 1": Session(stack, quick, 0, 1),
                "Fast auto": Session(stack, quick, 0, 0),
                "Compact 1": Session(stack, quick, 1, 1),
                "Compact auto": Session(stack, quick, 1, 0),
                "WLL Fast": Session(stack, ref, 0, 1),
                "libwebp z0": Session(stack, ref, 1, 1),
                "libwebp z0 MT": Session(stack, ref, 1, 2),
            }
            if args.z6:
                encoders["libwebp z6"] = Session(stack, ref, 7, 1)
        rows = [
            run_one(
                ref,
                encoders,
                decoders,
                image,
                1 if args.check_only else args.rounds,
                rng,
                args.check_only,
                args.lossy,
            )
            for image in read_files(args.images)
        ]
    match = (
        "Lossy matches libwebp method 0 after decoding. Both VP8 presets preserve alpha."
        if args.lossy
        else "Fast and Compact are each identical across worker counts."
    )
    print(f"Validated {len(rows)} images. {match} All pixels match.")
    if not args.check_only:
        report(rows)
        if args.json:
            result = dict(
                cpu=os.environ.get("PROCESSOR_IDENTIFIER"),
                logical_cpus=os.cpu_count(),
                codec=str(_library.relative_to(HERE)),
                python=sys.version,
                lossy=args.lossy,
                quality=args.quality,
                rounds=args.rounds,
                synthetic=not args.images,
                dlls={
                    k: hashlib.sha256((BINARY / k).read_bytes()).hexdigest()
                    for k in ("quickwebp.dll", "compare.dll")
                },
                images=rows,
            )
            with args.json.open("x", encoding="utf-8") as file:
                json.dump(result, file, indent=2)
                file.write("\n")


if __name__ == "__main__":
    main()
