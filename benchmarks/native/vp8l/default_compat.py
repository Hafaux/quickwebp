"""Check C defaults, every lossless effort and WLL interoperability."""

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


def bind(lib, *, control=False):
    signatures = {
        "wll_encode_rgba": (ptr, integer, integer, size, into(ptr), into(size)),
        "wll_decode_rgba": (ptr, size, into(ptr), into(integer), into(integer)),
        "wll_get_info": (ptr, size, into(integer), into(integer)),
        "wll_encoder_new": (),
        "wll_encoder_set_level": (ptr, integer),
        "wll_decoder_new": (),
        "wll_encoder_free": (ptr,),
        "wll_decoder_free": (ptr,),
        "wll_encoder_set_cache_limit": (ptr, size),
        "wll_decoder_set_cache_limit": (ptr, size),
        "wll_encoder_encode": (ptr, ptr, integer, integer, size, into(ptr), into(size)),
        "wll_decoder_decode": (ptr, ptr, size, ptr, integer, integer, size),
        "wll_free": (ptr,),
    }
    if not control:
        signatures["wll_encoder_set_threads"] = (ptr, integer)
        signatures["wll_decoder_set_threads"] = (ptr, integer)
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


def encode(lib, image, handle=None):
    w, h, raw = image
    result, length = ptr(), size()
    args = raw, w, h, 4 * w, C.byref(result), C.byref(length)
    status = (
        lib.wll_encoder_encode(handle, *args) if handle else lib.wll_encode_rgba(*args)
    )
    if status or not result:
        raise ValueError(f"WLL encoder status {status}")
    try:
        return C.string_at(result, length.value)
    finally:
        lib.wll_free(result)


def verify_decode(lib, data, image, handle):
    w, h, raw = image
    width, height, rgba = integer(), integer(), ptr()
    shape = C.byref(width), C.byref(height)
    if lib.wll_get_info(data, len(data), *shape) or (width.value, height.value) != (
        w,
        h,
    ):
        raise ValueError("Wrong dimensions")
    width, height = integer(), integer()
    status = lib.wll_decode_rgba(
        data, len(data), C.byref(rgba), C.byref(width), C.byref(height)
    )
    if status or not rgba:
        raise ValueError(f"WLL decoder status {status}")
    try:
        if (width.value, height.value) != (w, h) or C.string_at(rgba, len(raw)) != raw:
            raise ValueError("Single-call decoder mismatch")
    finally:
        lib.wll_free(rgba)
    out = C.create_string_buffer(len(raw))
    for n in bench.WORKERS:
        C.memset(out, 0xD5, len(raw))
        if (
            lib.wll_decoder_set_threads(handle, n)
            or lib.wll_decoder_decode(handle, data, len(data), out, w, h, 4 * w)
            or out.raw != raw
        ):
            raise ValueError(f"Reusable decoder mismatch with threads={n}")


def inputs(seed):
    for group, key, img, _ in load(kinds=()):
        yield group + "/" + key, img
    yield from verify.patterns(seed)


def check(lib, seed=7, limit=None):
    bind(lib)
    base = bind(bench.stock, control=True)
    ref = bench.Codec(base, 1)
    enc = lib.wll_encoder_new()
    explicit = lib.wll_encoder_new()
    dec = lib.wll_decoder_new()
    count = pixels = matched = 0
    try:
        if not enc or not explicit or not dec:
            raise MemoryError("WLL context")
        for name, image in itertools.islice(inputs(seed), limit):
            cache = (0, 131072, 256 << 20)[(count + seed) % 3]
            if (
                lib.wll_encoder_set_cache_limit(enc, cache)
                or lib.wll_encoder_set_cache_limit(explicit, cache)
                or lib.wll_decoder_set_cache_limit(dec, cache)
            ):
                raise ValueError(f"{name} cache setting")
            payload = encode(lib, image)
            if encode(lib, image, enc) != payload:
                raise ValueError(f"{name} context reuse changed default bytes")
            # C levels differ from bridge mode numbers. A new context uses
            # Fast, while the historical WLL_LEVEL_DEFAULT aliases High.
            streams = {"fast": payload}
            for mode, level in (("fast", 0), ("high", 1), ("compact", 2)):
                if lib.wll_encoder_set_level(explicit, level):
                    raise ValueError(f"{name} cannot select {mode}")
                for n in bench.WORKERS:
                    if lib.wll_encoder_set_threads(explicit, n):
                        raise ValueError(f"{name} cannot select threads={n}")
                    data = encode(lib, image, explicit)
                    if streams.setdefault(mode, data) != data:
                        raise ValueError((name, mode, n, "different output"))
            streams["wll"] = encode(base, image)
            matched += streams["high"] == streams["wll"]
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
        lib.wll_decoder_free(dec)
        lib.wll_encoder_free(enc)
        lib.wll_encoder_free(explicit)
    return dict(
        seed=seed, images=count, pixel_count=pixels, upstream_byte_matches=matched
    )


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
        artifact("legacy.json").write_text(json.dumps(reports, indent=2) + "\n")
