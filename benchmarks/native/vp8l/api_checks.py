"""Check one-shot and reusable C encoding against the libwebp decoder."""

import argparse
import ctypes as C
import itertools
import json

import verify
from corpus import bench, load
from results_dir import artifact

ptr = C.c_void_p
size = C.c_size_t
integer = C.c_int
into = C.POINTER


class Options(C.Structure):
    _fields_ = [("lossless", integer), ("quality", integer), ("effort", integer)]


def bind(lib):
    signatures = {
        "qw_encode_rgba": (
            ptr,
            integer,
            integer,
            size,
            into(Options),
            into(ptr),
            into(size),
        ),
        "qw_decode_rgba": (ptr, size, into(ptr), into(integer), into(integer)),
        "qw_get_info": (ptr, size, into(integer), into(integer)),
        "qw_encoder_new": (),
        "qw_decoder_new": (),
        "qw_encoder_free": (ptr,),
        "qw_decoder_free": (ptr,),
        "qw_encoder_set_cache_limit": (ptr, size),
        "qw_decoder_set_cache_limit": (ptr, size),
        "qw_encoder_encode": (
            ptr,
            ptr,
            integer,
            integer,
            size,
            into(Options),
            into(ptr),
            into(size),
        ),
        "qw_decoder_decode": (ptr, ptr, size, ptr, integer, integer, size),
        "qw_free": (ptr,),
    }
    signatures["qw_encoder_set_threads"] = (ptr, integer)
    signatures["qw_decoder_set_threads"] = (ptr, integer)
    for name, signature in signatures.items():
        fn = getattr(lib, name)
        fn.argtypes = signature
        fn.restype = (
            ptr
            if name.endswith("_new")
            else None
            if name.endswith("_free")
            else integer
        )
    return lib


def encode(lib, image, handle=None, effort=0):
    w, h, raw = image
    result, length = ptr(), size()
    args = (
        raw,
        w,
        h,
        4 * w,
        C.byref(Options(1, 75, effort)),
        C.byref(result),
        C.byref(length),
    )
    status = (
        lib.qw_encoder_encode(handle, *args) if handle else lib.qw_encode_rgba(*args)
    )
    if status or not result:
        raise ValueError(f"QuickWebP encoder status {status}")
    try:
        return C.string_at(result, length.value)
    finally:
        lib.qw_free(result)


def verify_decode(lib, data, image, handle):
    w, h, raw = image
    width, height, rgba = integer(), integer(), ptr()
    shape = C.byref(width), C.byref(height)
    if lib.qw_get_info(data, len(data), *shape) or (width.value, height.value) != (
        w,
        h,
    ):
        raise ValueError("Wrong dimensions")
    width, height = integer(), integer()
    status = lib.qw_decode_rgba(
        data, len(data), C.byref(rgba), C.byref(width), C.byref(height)
    )
    if status or not rgba:
        raise ValueError(f"QuickWebP decoder status {status}")
    try:
        if (width.value, height.value) != (w, h) or C.string_at(rgba, len(raw)) != raw:
            raise ValueError("Single-call decoder mismatch")
    finally:
        lib.qw_free(rgba)
    out = C.create_string_buffer(len(raw))
    for n in bench.WORKERS:
        C.memset(out, 0xD5, len(raw))
        if (
            lib.qw_decoder_set_threads(handle, n)
            or lib.qw_decoder_decode(handle, data, len(data), out, w, h, 4 * w)
            or out.raw != raw
        ):
            raise ValueError(f"Reusable decoder mismatch with threads={n}")


def inputs(seed):
    for group, key, img, _ in load(kinds=()):
        yield group + "/" + key, img
    yield from verify.patterns(seed)


def check(lib, seed=7, limit=None):
    bind(lib)
    ref = bench.Codec(bench.stock, 1)
    enc = lib.qw_encoder_new()
    explicit = lib.qw_encoder_new()
    dec = lib.qw_decoder_new()
    count = pixels = 0
    try:
        if not enc or not explicit or not dec:
            raise MemoryError("QuickWebP context")
        for name, image in itertools.islice(inputs(seed), limit):
            cache = (0, 131072, 256 << 20)[(count + seed) % 3]
            if (
                lib.qw_encoder_set_cache_limit(enc, cache)
                or lib.qw_encoder_set_cache_limit(explicit, cache)
                or lib.qw_decoder_set_cache_limit(dec, cache)
            ):
                raise ValueError(f"{name} cache setting")
            payload = encode(lib, image)
            if encode(lib, image, enc) != payload:
                raise ValueError(f"{name} context reuse changed lossless output")
            streams = {0: payload}
            for effort in range(3):
                for n in bench.WORKERS:
                    if lib.qw_encoder_set_threads(explicit, n):
                        raise ValueError(f"{name} cannot select threads={n}")
                    data = encode(lib, image, explicit, effort)
                    if streams.setdefault(effort, data) != data:
                        raise ValueError((name, effort, n, "different output"))
            for data in dict.fromkeys(streams.values()):
                verify_decode(lib, data, image, dec)
                out = C.create_string_buffer(len(image[2]))
                C.memset(out, 0xA5, len(image[2]))
                ref.decode(image, data, out)
                if out.raw != image[2]:
                    raise ValueError(f"{name} libwebp mismatch")
            pixels += image[0] * image[1]
            count += 1
    finally:
        lib.qw_decoder_free(dec)
        lib.qw_encoder_free(enc)
        lib.qw_encoder_free(explicit)
    return dict(seed=seed, images=count, pixel_count=pixels)


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--smoke", action="store_true")
    args = p.parse_args()
    reports = []
    for seed in (7,) if args.smoke else (7, 29, 381):
        report = check(bench.tuned, seed, 2 if args.smoke else None)
        reports.append(report)
        print(report, flush=True)
    if not args.smoke:
        artifact("lossless-api.json").write_text(json.dumps(reports, indent=2) + "\n")
