"""The still WebP and video adapters used by the VP8 latency study."""

import ctypes as C
import struct
import subprocess
from pathlib import Path

from bench import Codec, challengers, library, stock, tuned
from native_timer import decode_ms, encode_ms

ROOT = Path(".work/vp8")
GO = Path(".work/rivals/go-vpx")
GOOGLE, HEAD, VIDEO = (
    library(f"../.work/vp8/build/{s}") for s in ("google", "head", "other")
)
REF = Codec(GOOGLE, 0)
GOOGLE.quality.restype = None
GOOGLE.quality.argtypes = [
    C.c_void_p,
    C.c_void_p,
    C.c_int,
    C.c_int,
    C.POINTER(C.c_uint64),
    C.POINTER(C.c_double),
]


def quality(img, reconstructed):
    w, h, rgba = img
    if len(rgba) != len(reconstructed) or len(rgba) != 4 * w * h:
        raise ValueError("Mismatched quality inputs")
    sse, ssim = C.c_uint64(), C.c_double()
    GOOGLE.quality(rgba, reconstructed, w, h, C.byref(sse), C.byref(ssim))
    return dict(sse=sse.value, ssim=ssim.value)


class Go:
    """One helper per setting. A zero-count call supplies the next input.

    Timed replies contain the duration measured inside Go and the result
    length. No pipes, process management or Python calls enter that clock.
    """

    def __init__(self, threads, q=None):
        if q == 0:
            raise ValueError("The Go encoder uses zero to select its default quality")
        self.mode = (4 if q is None else 3 | (q << 8)) | (threads << 16)
        self.process = subprocess.Popen(
            [GO], stdin=subprocess.PIPE, stdout=subprocess.PIPE
        )

    def call(self, img, data, count):
        p = self.process
        w, h, rgba = img
        payload = rgba if data is None else data
        p.stdin.write(struct.pack("<5I", w, h, len(payload), count, self.mode))
        if not count:
            p.stdin.write(payload)
        p.stdin.flush()
        reply = p.stdout.read(16)
        if len(reply) != 16:
            raise RuntimeError(f"Go helper failed on {w}x{h}")
        ns, n = struct.unpack("<2Q", reply)
        if count:
            if n != self.expected:
                raise ValueError("Go result size changed between runs")
            return ns / (1e6 * count)
        self.expected = n
        result = p.stdout.read(n)
        if len(result) != n:
            raise RuntimeError("Incomplete Go result")
        return result

    def close(self):
        self.process.stdin.close()
        self.process.stdout.close()
        if self.process.wait():
            raise RuntimeError("Go helper failed")


def encode(c, img):
    if isinstance(c, Go):
        return c.call(img, None, 0)
    return c.encode(img, True)


def decode(c, img, data):
    if isinstance(c, Go):
        return c.call(img, data, 0)
    out = C.create_string_buffer(4 * img[0] * img[1])
    c.decode(img, data, out)
    return out.raw


def timer(c, img, data, decoded=None, out=None):
    if isinstance(c, Go):
        return lambda count: c.call(img, None if decoded is None else data, count)
    if decoded is None:
        return lambda count: encode_ms(c, img, len(data), count)
    checked = (*img[:2], decoded)
    return lambda count: decode_ms(c, checked, data, out, count)


def libvpx(quantizer, threads=4, speed=-16, partitions=0):
    # Constant quantizer, real-time deadline, a forced keyframe per image.
    mode = quantizer | (abs(speed) << 6) | (partitions << 11) | ((speed < 0) << 13)
    return Codec(VIDEO, mode, threads)


def google(q, method=0, threads=1, lib=GOOGLE, flags=0):
    return Codec(lib, q | (method << 7) | flags, threads)


def encoders(suite, q):
    if suite in ("wpd", "decode"):
        return {}
    cs = {"Quick": Codec(tuned, 256 + q, 0), "Quick1": Codec(tuned, 256 + q, 1)}
    for label, lib in (("Google", GOOGLE), ("Head", HEAD)):
        for t in (0, 1):
            cs[label + ("1" if t else "")] = google(q, threads=t, lib=lib)
    if suite == "core":
        return cs
    if suite == "field":
        cs.update(
            {
                "HeadRawAlpha": google(q, threads=0, lib=HEAD, flags=1 << 12),
                "Head1Segment": google(q, threads=0, lib=HEAD, flags=1 << 15),
                "HeadFast": google(q, threads=0, lib=HEAD, flags=(1 << 15) | (1 << 12)),
                "Head8Parts": google(q, threads=0, lib=HEAD, flags=3 << 10),
                "Head4": google(q, 4, 0, HEAD),
                "Zen": Codec(challengers, 1024 + q),
            }
        )
        if q:
            cs.update({"Go": Go(0, q), "Go1": Go(1, q)})
    elif suite == "video":
        for t in (1, 2, 4, 8):
            for speed in (-16, 16):
                for parts in (0, 3):
                    cs[f"VPX{t}/{speed}/{1 << parts}"] = libvpx(20, t, speed, parts)
    elif suite == "curve":
        cs.update(
            {
                f"VPXQ{n}": libvpx(n)
                for n in (
                    4,
                    8,
                    12,
                    14,
                    16,
                    17,
                    18,
                    19,
                    20,
                    21,
                    22,
                    24,
                    28,
                    32,
                    40,
                    52,
                    63,
                )
            }
        )
        for method in (1, 2, 3, 4, 5, 6):
            cs[f"HeadM{method}"] = google(q, method, 0, HEAD)
    return cs


def decoders(suite):
    if suite == "curve":
        return {}
    cs = {"Quick": Codec(tuned, 0, 0), "Quick1": Codec(tuned, 0, 1)}
    workers = (1, 2, 3, 4, 6, 8, 0) if suite in ("wpd", "decode") else (1, 2, 3, 8, 0)
    for t in workers:
        cs["WPD" + (str(t) if t else "")] = Codec(stock, 2, t)
    if suite in ("wpd", "decode"):
        for t in (2, 3, 4, 6, 8):
            cs[f"Quick{t}"] = Codec(tuned, 0, t)
    for label, lib in (("Google", GOOGLE), ("Head", HEAD)):
        for t in (0, 1):
            cs[label + ("1" if t else "")] = Codec(lib, 0, t)
    if suite == "field":
        cs.update(
            {
                "Zen": Codec(challengers, 0),
                "Image": Codec(challengers, 1),
                "Rusty": Codec(challengers, 2),
                "ImageIO": Codec(stock, 3),
            }
        )
    elif suite == "video":
        for t in (1, 2, 4, 8):
            for k, name in enumerate(("VPX", "FFvp8", "FFwebp")):
                cs[f"{name}{t}"] = Codec(VIDEO, k, t)
        # Request actual RGBA output. For opaque images the premultiplied and
        # straight formats coincide.
        cs.update({"Go": Go(0), "Go1": Go(1)})
    return cs
