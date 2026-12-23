"""Call every implementation through the same C timer and verification loop."""

import ctypes as C
import subprocess
from pathlib import Path

path = Path(".cache/timer.dylib")
source = Path("benchmarks/native/timer.c")
if not path.exists() or path.stat().st_mtime < source.stat().st_mtime:
    subprocess.run(
        [
            "clang",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-O3",
            "-std=c11",
            "-mcpu=native",
            "-dynamiclib",
            str(source),
            "-o",
            str(path),
        ],
        check=True,
    )
timer = C.CDLL(str(path.resolve()))
vp, n, i = C.c_void_p, C.c_size_t, C.c_int
timer.time_encode.argtypes = [vp, vp, vp, i, vp, i, i, n, i]
timer.time_decode.argtypes = [vp, vp, i, vp, n, i, i, vp, vp, i]
timer.time_decode.restype = timer.time_encode.restype = C.c_uint64
failure = (1 << 64) - 1


def encode_ms(codec, img, expected_size, count):
    w, h, rgba = img
    dt = timer.time_encode(
        codec.lib.encode_image,
        codec.lib.release_image,
        codec.ctx,
        codec.mode,
        rgba,
        w,
        h,
        expected_size,
        count,
    )
    if dt == failure:
        raise ValueError("Encode or size check failed")
    return dt / (count * 1e6)


def decode_ms(codec, img, data, out, count):
    w, h, rgba = img
    # A WPD borrowed buffer must survive through the next open or context release.
    previous = getattr(codec, "_borrow", None)
    codec._borrow = (data, out)
    dt = timer.time_decode(
        codec.lib.decode_image,
        codec.ctx,
        codec.mode,
        data,
        len(data),
        w,
        h,
        out,
        rgba,
        count,
    )
    del previous
    if dt == failure:
        raise ValueError("Decode or RGBA check failed")
    return dt / (count * 1e6)
