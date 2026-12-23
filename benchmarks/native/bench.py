"""Shared codec adapters for the comparisons. Run from the project root."""

import ctypes as C
import os
from pathlib import Path

from PIL import Image

ptr, integer, size = C.c_void_p, C.c_int, C.c_size_t
# The frozen .fast files belong to WLL. Keep independent Fast output in
# its own slot alongside Compact, even if a particular image happens to match.
QUICK_MODES = {"quick_fast": 0, "compact": 1}
WORKERS = (1, 2, 0)


def library(name):
    lib = C.CDLL(str(Path(os.path.normpath(Path(".cache", name + ".dylib"))).resolve()))
    for fn, result, args in [
        ("create", ptr, [integer]),
        ("destroy", None, [ptr]),
        ("encode_image", size, [ptr, integer, ptr, integer, integer, C.POINTER(ptr)]),
        ("release_image", None, [integer, ptr]),
        ("decode_image", integer, [ptr, integer, ptr, size, integer, integer, ptr]),
    ]:
        # Current bridge symbols are private to QuickWebP. Reference builds
        # and earlier releases use the shorter adapter names.
        if hasattr(lib, "qw_create"):
            setattr(lib, fn, getattr(lib, "qw_" + fn))
        getattr(lib, fn).restype = result
        getattr(lib, fn).argtypes = args
    return lib


stock, tuned = library("stock"), library("tuned")


challengers = library("../benchmarks/native/challengers/target/release/libchallengers")
challengers.payload.argtypes = [ptr]
challengers.payload.restype = ptr


class Codec:
    def __init__(self, lib, mode, threads=1):
        self.lib, self.mode = lib, mode
        self.threads = threads
        self.ctx = lib.create(threads)
        if not self.ctx:
            raise RuntimeError("initialization failed")

    def __del__(self):
        if self.ctx:
            self.lib.destroy(self.ctx)

    def encode(self, image, copy=False):
        w, h, raw = image
        out = ptr()
        n = self.lib.encode_image(self.ctx, self.mode, raw, w, h, C.byref(out))
        if not n:
            raise ValueError("encode failed")
        result = n
        if copy:
            payload = self.lib.payload(out) if self.lib is challengers else out
            result = C.string_at(payload, n)
        self.lib.release_image(self.mode, out)
        return result

    def decode(self, image, data, out):
        w, h, _ = image
        # WPD borrows these until the next open or context destruction.
        _previous = getattr(self, "_borrow", None)
        self._borrow = (data, out)
        if not self.lib.decode_image(self.ctx, self.mode, data, len(data), w, h, out):
            raise ValueError("decode failed")


def quick_encoders(lib=tuned):
    return {
        kind: {n: Codec(lib, mode, n) for n in WORKERS}
        for kind, mode in QUICK_MODES.items()
    }


def checked_encode(image, workers, label):
    """Require a complete VP8L file and identical bytes at every worker count."""
    data = workers[1].encode(image, True)
    chunk = int.from_bytes(data[16:20], "little")
    if (
        len(data) < 25
        or data[:4] != b"RIFF"
        or int.from_bytes(data[4:8], "little") + 8 != len(data)
        or data[8:16] != b"WEBPVP8L"
        or 20 + chunk + (chunk & 1) != len(data)
        or data[20] != 0x2F
    ):
        raise ValueError((label, "invalid VP8L file"))
    for n in WORKERS:
        if workers[n].encode(image, True) != data:
            raise ValueError((label, image[:2], n, "different worker output"))
    return data


def codecs(extra=False):
    enc, dec = (
        {
            "WLL Fast": Codec(stock, 0),
            **quick_encoders(),
            "libwebp z0": Codec(stock, 1),
        },
        {
            "WLL": Codec(stock, 0),
            "WPD 1": Codec(stock, 2),
            "WPD auto": Codec(stock, 2, 0),
            "WPD 2": Codec(stock, 2, 2),
            "libwebp": Codec(stock, 1),
            "Tuned 1": Codec(tuned, 0),
            "Tuned 2": Codec(tuned, 0, 2),
            "Tuned auto": Codec(tuned, 0, 0),
        },
    )

    if extra:
        for i, k in enumerate(["zenwebp", "image-webp"]):
            enc[k] = Codec(challengers, i)
            dec[k] = Codec(challengers, i)
    return enc, dec


def read(path):
    with Image.open(path) as im:
        return im.width, im.height, im.convert("RGBA").tobytes()


def validate(image, encoders, decoders, include_z6=False):
    w, h, raw = image
    files = {
        k: checked_encode(image, e, k) if k in QUICK_MODES else e.encode(image, True)
        for k, e in encoders.items()
    }
    if include_z6:
        files["libwebp z6"] = Codec(stock, 7).encode(image, True)
    for source, data in files.items():
        for k, dec in decoders.items():
            output = C.create_string_buffer(len(raw))
            C.memset(output, 0xA5, len(raw))
            try:
                dec.decode(image, data, output)
            except Exception as exc:
                raise ValueError((k, source, w, h)) from exc
            if output.raw != raw:
                raise ValueError(f"Pixel mismatch {source} {k} {w}x{h}")
    return files
