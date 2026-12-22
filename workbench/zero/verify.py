"""Verify the AArch64 leaf with Zerolang, check the exact native bytes and time them."""

import argparse
import ctypes as C
import hashlib
import json
import platform
import random
import statistics
import subprocess
from pathlib import Path

HERE = Path(__file__).resolve().parent
PROJECT = HERE.parent.parent
DIGEST = "465994f44bbaa18e996669b5b6ce359a8881c4bf8b0cf447e905ae6d9bb6d7ff"
BOTH_DIGEST = "a0fae140ddc56b539ccfe8808012cdf73aa579e3561f64a115dea0b0372fc09b"
ROWS_DIGEST = "8f48712a0b6df9ddc63ceb8827fee04569d767de5f01a6618d9e1de2d22750e5"
PROFILE = "zerolang-neon-arm64-v1"
LIMIT = 4096
MASK = (1 << 64) - 1
NAMES = ["current", "intrinsics", "pairwise", "quickwebp_zero_equal64"]


DUAL = ["dual_current", "dual_intrinsics", "dual_pairwise", "quickwebp_zero_neighbors"]


class Masks(C.Structure):
    _fields_ = [("left", C.c_uint64), ("top", C.c_uint64)]


def verify(tool, dest, both=False):
    return verify_leaf(
        tool, dest, "neighbors" if both else "equal64", BOTH_DIGEST if both else DIGEST
    )


def verify_leaf(tool, dest, name, digest):
    def execute(*args):
        p = subprocess.run([tool, *args], text=True, capture_output=True)
        if p.returncode != 0:
            raise RuntimeError(p.stdout + p.stderr)
        obj = json.loads(p.stdout)
        if not obj["ok"]:
            raise RuntimeError(obj)
        return obj

    src = HERE / (name + ".hex")
    contract = [] if name == "equal64" else ["--contract", HERE / (name + ".json")]
    target = ["--target", "linux-aarch64"]
    execute("lint", *target, "--file", src)
    result = execute(
        "verify-leaf", *target, "--profile", PROFILE, *contract, "--file", src
    )
    output = dest / (name + ".bin")
    execute("pack", "--file", src, "--out", output)
    code = output.read_bytes()
    if (
        hashlib.sha256(code).hexdigest() != digest
        or code != bytes.fromhex(result["leaf"]["hex"])
        or result["leaf"]["profile"] != PROFILE
        or result["waived"]
        or result["disagreements"]
        or not result["oracle"]["used"]
        or result["oracle"]["checked"] != result["facts"]["instructions"]
    ):
        raise ValueError("The reviewed bytes and the verification report must agree")
    print("Zerolang verified", len(code), "bytes", result["facts"], flush=True)
    (
        dest / ("verified.json" if name == "equal64" else name + "-verified.json")
    ).write_text(json.dumps(result, indent=2) + "\n")
    return code


def symbols(dest):
    return "".join(
        f'.text\n.p2align 4\n.globl _quickwebp_zero_{name}\n_quickwebp_zero_{name}:\n.incbin "{(dest / (name + ".bin")).resolve()}"\n'
        for name in ("equal64", "neighbors")
    )


def loaded(lib, code, dual):
    for fn, raw in [
        (lib.quickwebp_zero_equal64, code),
        (lib.quickwebp_zero_neighbors, dual),
    ]:
        if C.string_at(fn, len(raw)) != raw:
            raise ValueError("The loaded bytes differ from the verified leaf")


def build(dest, native, code, dual):
    if (platform.system(), platform.machine()) != ("Darwin", "arm64"):
        raise RuntimeError("The native timing harness requires an Apple Silicon Mac")
    # There is no assembly translation step. Embed the packed bytes as a
    # normal Mach-O text symbol. Check the loaded symbol before any call.
    (dest / "leaf.s").write_text(symbols(dest))
    subprocess.run(
        [
            "clang",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-Wno-unused-function",
            "-O3",
            "-mcpu=native",
            "-std=c11",
            "-dynamiclib",
            "-fblocks",
            "-I",
            native.resolve(),
            HERE / "kernel.c",
            "leaf.s",
            "-o",
            "leaf.dylib",
        ],
        cwd=dest,
        check=True,
    )
    lib = C.CDLL(str((dest / "leaf.dylib").resolve()))
    loaded(lib, code, dual)
    for name in DUAL:
        fn = getattr(lib, name)
        fn.argtypes = [C.c_void_p, C.c_void_p]
        fn.restype = Masks
    for name in NAMES:
        fn = getattr(lib, name)
        fn.argtypes = [C.c_void_p, C.c_size_t]
        fn.restype = C.c_uint64
    lib.measure.argtypes = [
        C.c_void_p,
        C.c_void_p,
        C.c_size_t,
        C.c_size_t,
        C.c_int,
        C.c_int,
        C.POINTER(C.c_uint64),
    ]
    lib.measure.restype = C.c_uint64
    lib.measure_dual.argtypes = [*lib.measure.argtypes[:-1], C.POINTER(Masks)]
    lib.measure_dual.restype = C.c_uint64
    return lib


def reference(data):
    n = len(data)
    if n < 256:
        return 0
    shift = n - 256
    return sum(
        int(data[i : i + 4] == data[i + shift : i + shift + 4]) << (i // 4)
        for i in range(0, 256, 4)
    )


def check(lib):
    rng = random.Random(38491)
    counts = {k: 0 for k in NAMES}

    def compare(data, offset=0):
        expected = reference(data)
        buf = C.create_string_buffer(bytes(offset) + data)
        for key in NAMES:
            if key != "quickwebp_zero_equal64" and (len(data) % 4 or offset % 4):
                continue
            got = getattr(lib, key)(C.byref(buf, offset), len(data))
            if got != expected:
                raise ValueError((key, len(data), offset, hex(expected), hex(got)))
            counts[key] += 1

    for n in range(LIMIT + 1):
        compare(rng.randbytes(n), n % 16)
        compare(bytes(n))
    # Every singleton, every missing bit, and mixed patterns across all lanes.
    patterns = [1 << i for i in range(64)] + [MASK ^ (1 << i) for i in range(64)]
    patterns.extend(rng.getrandbits(64) for _ in range(4096))
    for j, mask in enumerate(patterns):
        data = bytearray(rng.randbytes(512))
        for i in range(64):
            start = 4 * i
            data[start + 256 : start + 260] = data[start : start + 4]
            if not (mask >> i) & 1:
                data[start + 256 + (j % 4)] ^= 1 << (j % 8)
        compare(bytes(data), 4 * (j % 4))
        # One-pixel displacement, as used for adjacent pixels across a row.
        value = 0
        data = bytearray(4)
        for i in range(64):
            value += 1 - ((mask >> i) & 1)
            data.extend(value.to_bytes(4, "little"))
        compare(bytes(data), 4 * (j % 4))
    print("Exact mask checks", counts, flush=True)
    return counts


def time_kernel(lib):
    rng = random.Random(926751)
    values = []
    for step, count, reps in [(256, 128, 1024), (256, 16384, 8)]:
        for span in (260, 512, 2304, 4096):
            data = bytearray(rng.randbytes(step * count + span))
            for i in range(0, len(data) - 1024, 1024):
                data[i : i + 512] = data[i : i + 4] * 128
            data = bytes(data)
            expected = (
                sum(reference(data[k * step : k * step + span]) for k in range(count))
                * reps
            ) & MASK
            times = {key: [] for key in NAMES}
            order = list(times)
            for run in range(3):
                samples = {key: [] for key in order}
                for r in range(10):
                    rng.shuffle(order)
                    for key in order:
                        checksum = C.c_uint64()
                        ns = lib.measure(
                            getattr(lib, key),
                            data,
                            span,
                            step,
                            count,
                            reps,
                            C.byref(checksum),
                        )
                        if checksum.value != expected:
                            raise ValueError((key, checksum.value, expected))
                        if r:
                            samples[key].append(ns / (reps * count))
                for key in times:
                    times[key].append(statistics.median(samples[key]))
            print(
                step * count,
                span,
                {k: round(statistics.median(v), 3) for k, v in times.items()},
                flush=True,
            )
            values.append(
                dict(working_bytes=step * count, span=span, ns_per_call=times)
            )
    return values


def neighbors(left, top):
    return (
        reference(left[:260]),
        reference(left[4:260] + top[:256]),
    )


def check_dual(lib):
    rng = random.Random(389412)
    counts = {k: 0 for k in DUAL}

    def compare(data, offset, first, second):
        expected = neighbors(data[first : first + 260], data[second : second + 256])
        buf = C.create_string_buffer(bytes(offset) + bytes(data))
        for name in DUAL:
            if name != "quickwebp_zero_neighbors" and (
                (offset + first) % 4 or (offset + second) % 4
            ):
                continue
            got = getattr(lib, name)(
                C.byref(buf, offset + first), C.byref(buf, offset + second)
            )
            if (got.left, got.top) != expected:
                raise ValueError((name, first, second, expected, (got.left, got.top)))
            counts[name] += 1

    # Every singleton bit for both outputs. Independent random masks test
    # the ordering and polarity of all eight 16-pixel reductions.
    patterns = [1 << i for i in range(64)] + [MASK ^ (1 << i) for i in range(64)]
    patterns.extend([0, MASK])
    for j in range(8192):
        left_mask = patterns[j] if j < len(patterns) else rng.getrandbits(64)
        top_mask = patterns[-1 - j] if j < len(patterns) else rng.getrandbits(64)
        value = rng.getrandbits(32)
        data = bytearray(value.to_bytes(4, "little"))
        top = bytearray()
        for i in range(64):
            if not (left_mask >> i) & 1:
                value ^= 1 << rng.randrange(32)
            data.extend(value.to_bytes(4, "little"))
            upper = value if (top_mask >> i) & 1 else value ^ (1 << rng.randrange(32))
            top.extend(upper.to_bytes(4, "little"))
        compare(data + top, j % 16 if j % 5 == 1 else 4 * (j % 4), 0, 260)
    # The upper row starts before the left pixel. For narrow images the
    # ranges overlap. The ABI also permits either pointer to be unaligned.
    for j in range(1024):
        compare(rng.randbytes(260 + j), j % 16, j, 0)
        compare(rng.randbytes(260 + j * 4), (j % 4) * 4, j * 4, 0)
        compare(bytes(260 + j * 4), (j % 4) * 4, j * 4, 0)
    print("Exact neighbor checks", counts, flush=True)
    return counts


def time_dual(lib):
    rng = random.Random(392875)
    values = []
    step = 256
    for count, reps in [(128, 1024), (16384, 8)]:
        for width in (1, 64, 960, 4096):
            shift = 4 * width - 4
            data = bytearray(rng.randbytes(step * count + shift + 260))
            for i in range(0, len(data) - 1024, 1024):
                data[i : i + 512] = data[i : i + 4] * 128
            data = bytes(data)
            masks = [
                neighbors(data[i + shift : i + shift + 260], data[i : i + 256])
                for i in range(0, step * count, step)
            ]
            expected = tuple((sum(r) * reps) & MASK for r in zip(*masks))
            times = {key: [] for key in DUAL}
            order = list(times)
            for _ in range(3):
                samples = {key: [] for key in order}
                for r in range(10):
                    rng.shuffle(order)
                    for key in order:
                        checksum = Masks()
                        ns = lib.measure_dual(
                            getattr(lib, key),
                            data,
                            width,
                            step,
                            count,
                            reps,
                            C.byref(checksum),
                        )
                        if (checksum.left, checksum.top) != expected:
                            raise ValueError(
                                (key, checksum.left, checksum.top, expected)
                            )
                        if r:
                            samples[key].append(ns / (reps * count))
                for key in times:
                    times[key].append(statistics.median(samples[key]))
            print(
                step * count,
                width,
                {k: round(statistics.median(v), 3) for k, v in times.items()},
                flush=True,
            )
            values.append(
                dict(working_bytes=step * count, width=width, ns_per_call=times)
            )
    return values


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--zero", default="zero")
    parser.add_argument("--dest", type=Path, default=PROJECT / ".work/zero")
    parser.add_argument("--src", type=Path, default=PROJECT / "native")
    parser.add_argument("--verify-only", action="store_true")
    args = parser.parse_args()
    args.dest.mkdir(exist_ok=True, parents=True)
    code = verify(args.zero, args.dest)
    dual = verify(args.zero, args.dest, both=True)
    if args.verify_only:
        return
    lib = build(args.dest, args.src, code, dual)
    result = dict(
        sha256=DIGEST,
        neighbors_sha256=BOTH_DIGEST,
        profile=PROFILE,
        checks=check(lib),
        neighbor_checks=check_dual(lib),
        kernel=time_kernel(lib),
        neighbors=time_dual(lib),
    )
    (args.dest / "kernel.json").write_text(json.dumps(result, indent=2) + "\n")


if __name__ == "__main__":
    main()
