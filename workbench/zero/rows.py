"""Embed verified instructions in the real top predictor and compare native decodes."""

import argparse
import ctypes as C
import gzip
import json
import platform
import random
import statistics
import sys
from pathlib import Path

import verify
from row_math import MASK, ROW

sys.path.insert(0, str(verify.HERE.parent))
import candidates
import qoi
from corpus import bench, load
from native_timer import decode_ms
from partition import diagnostic

MODES = ("production", "three_c", "three_zero", "counted")


def replace(text, old, new):
    if text.count(old) != 1:
        raise ValueError(f"Expected one match for {old!r}")
    return text.replace(old, new)


def injected(source):
    start = source.index("static void top_rows(")
    stop = source.index("static void process_rows(", start)
    head = source[:start] + '#include "rows.h"\n'
    section = replace(
        source[start:stop],
        "    if (y + 4 <= end) {",
        """    const int triple = y + 3 <= end && w >= 64;
    if (triple) {
      for (; x + 64 <= w; x += 64)
        restore_rows(st->rgba + (size_t)y * stride + 4 * x, stride, in + x, w);
    } else if (y + 4 <= end) {""",
    )
    section = replace(
        section,
        "const int take = y + 4 <= end ? 4 : 1;",
        "const int take = triple ? 3 : y + 4 <= end ? 4 : 1;",
    )
    return head + section + source[stop:]


def build(zero, dest):
    if not Path("native/dec.c").is_file():
        raise SystemExit("Use the v0.4.0 source and matching tools for this historical experiment")
    if (platform.system(), platform.machine()) != ("Darwin", "arm64"):
        raise RuntimeError("The decoder trial requires an Apple Silicon Mac")
    raw = verify.verify_leaf(zero, dest, "rows", verify.ROWS_DIGEST)
    asm = dest / "rows.s"
    asm.write_text(
        ".text\n.p2align 4\n.globl _quickwebp_zero_rows\n_quickwebp_zero_rows:\n"
        f'.incbin "{(dest / "rows.bin").resolve()}"\n'
    )
    src = injected(Path("native/dec.c").read_text())
    libs = {"production": bench.tuned}
    for i, key in enumerate(MODES[1:], 1):
        variant = "row_" + key
        flags = [f"-I{verify.HERE}", f"-DROW_CASE={i}", "-Wall", "-Wextra", "-Werror"]
        if i != 1:
            flags.append(str(asm.resolve()))
        candidates.build(variant, {"dec.c": src}, flags)
        lib = libs[key] = bench.library(variant)
        if i != 1 and C.string_at(lib.quickwebp_zero_rows, len(raw)) != raw:
            raise ValueError("The loaded instructions differ from the packed leaf")
        if bytes((C.c_uint8 * 32).in_dll(lib, "quickwebp_row_masks")) != MASK:
            raise ValueError("Unexpected loaded permutation table")
    return libs


def restore(above, rows):
    result = []
    for row in rows:
        acc = bytearray(above)
        for i in range(0, ROW, 4):
            b, g, r, a = row[i : i + 4]
            acc[i] = (acc[i] + r + g) & 255
            acc[i + 1] = (acc[i + 1] + g) & 255
            acc[i + 2] = (acc[i + 2] + b + g) & 255
            acc[i + 3] = (acc[i + 3] + a) & 255
        result.append(bytes(acc))
        above = acc
    return result


def direct(lib):
    fn = lib.quickwebp_zero_rows
    fn.argtypes = [C.c_void_p] * 8
    fn.restype = C.c_uint64
    rng = random.Random(81943)
    count = 0
    for i in range(2048):

        def pattern(j):
            if i < 32:
                return bytes([((i + 1) * (j + 1) * 127) & 255]) * ROW
            return rng.randbytes(ROW)

        data = [pattern(j) for j in range(4)]
        pref = [rng.randbytes(16 + (i + j * 7) % 16) for j in range(8)]
        post = [rng.randbytes(32) for _ in range(8)]
        diff = restore(data[0], data[1:])
        buffers = [
            C.create_string_buffer(p + block + s)
            for p, block, s in zip(
                pref, [b"\x55" * ROW] * 3 + data + [MASK], post, strict=True
            )
        ]
        if fn(*(C.byref(buf, len(p)) for buf, p in zip(buffers, pref))):
            raise ValueError(f"Unexpected return on trial {i}")
        for j, block in enumerate(diff + data + [MASK]):
            if buffers[j].raw != pref[j] + block + post[j] + b"\0":
                raise ValueError((i, j, "output, input or boundary mismatch"))
        count += 1
    return count


def inputs(dev):
    for group, key, img, files in load(kinds=("rust",)):
        yield group + "/" + key, img, files["rust"]
    if not dev:
        for record in diagnostic():
            yield record["name"], qoi.read_png(record), qoi.source_data(record)["rust"]


def run(args):
    dest = args.dest
    dest.mkdir(exist_ok=True, parents=True)
    libs = build(args.zero, dest)
    checked = direct(libs["three_zero"])
    counted = libs.pop("counted")
    reset = counted.row_blocks_reset
    reset.restype = C.c_uint64
    reset.argtypes = []
    rng = random.Random(507171)
    passes = []
    with gzip.open(dest / "rows.jsonl.gz", "wt") as file:
        for p in range(args.passes):
            for threads in (1, 0):
                check = bench.Codec(counted, 0, threads)
                dec = {k: bench.Codec(lib, 0, threads) for k, lib in libs.items()}
                totals = {k: 0.0 for k in libs}
                active = totals.copy()
                count = used = blocks = 0
                for name, img, webp in inputs(args.dev):
                    out = C.create_string_buffer(len(img[2]))
                    reset()
                    decode_ms(check, img, webp, out, 1)
                    runs = reset()
                    count += 1
                    blocks += runs
                    used += int(runs > 0)
                    timings = {k: [] for k in dec}
                    keys = list(dec)
                    loops = max(1, min(12, 65536 // (img[0] * img[1])))
                    for j in range(args.rounds + 1):
                        rng.shuffle(keys)
                        for k in keys:
                            time = decode_ms(dec[k], img, webp, out, loops if j else 1)
                            if j:
                                timings[k].append(time)
                    for k, v in timings.items():
                        dt = statistics.median(v)
                        totals[k] += dt
                        if runs:
                            active[k] += dt
                    print(
                        json.dumps(
                            dict(
                                run=p,
                                threads=threads,
                                name=name,
                                blocks=runs,
                                loops=loops,
                                ms=timings,
                            ),
                            separators=(",", ":"),
                        ),
                        file=file,
                    )
                if not used:
                    raise ValueError("No row blocks were exercised")
                passes.append(
                    dict(
                        run=p,
                        threads=threads,
                        images=count,
                        used=used,
                        blocks=blocks,
                        ms=totals,
                        active_ms=active,
                    )
                )
                print(
                    p,
                    threads,
                    used,
                    count,
                    blocks,
                    {k: round(v, 3) for k, v in totals.items()},
                    flush=True,
                )
    report = dict(
        leaf_sha256=verify.ROWS_DIGEST,
        direct_cases=checked,
        samples=args.rounds,
        passes=passes,
    )
    (dest / "decoder.json").write_text(json.dumps(report, indent=2) + "\n")


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--zero", default="zero")
    p.add_argument("--dest", type=Path, default=verify.PROJECT / ".work/zero")
    p.add_argument("--passes", type=int, default=3)
    p.add_argument("--rounds", type=int, default=7)
    p.add_argument("--dev", action="store_true")
    args = p.parse_args()
    if args.passes < 1 or args.rounds < 1:
        p.error("Expected positive pass and round counts")
    run(args)
