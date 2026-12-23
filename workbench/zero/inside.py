"""Interleave full lossless encodes with the same pixel comparisons written five ways."""

import argparse
import ctypes as C
import gzip
import json
import random
import statistics
import sys
from pathlib import Path

import verify

sys.path.insert(0, str(verify.HERE.parent))
import candidates
import qoi
from corpus import bench, load
from native_timer import decode_ms, encode_ms
from partition import diagnostic

CASES = ("production", "one_mask", "two_masks", "intrinsics", "pairwise", "original")


def build(zero, dest, src):
    if not (src / "encoder_shared.h").is_file():
        raise SystemExit("Use the v0.4.0 source and matching tools for this historical experiment")
    code = verify.verify(zero, dest)
    both = verify.verify(zero, dest, True)
    asm = dest / "leaf.s"
    asm.write_text(verify.symbols(dest))
    common = {f.name: f.read_text() for f in src.glob("*.[ch]")}
    file = "encoder_shared.h"
    text = common[file]
    start = text.index("static void masks_neon(")
    opening = "for (; k + 64 <= end; k += 64) {"
    i = text.index(opening, start) + len(opening)
    j = text.index("\n  }\n  for (; k + 16 <= end;", i)
    injected = (
        text[:start]
        + '#include "compare.h"\n'
        + text[start:i]
        + '\n#include "masks.h"'
        + text[j:]
    )
    libs = {}
    for case, name in enumerate(CASES):
        flags = [
            f"-I{verify.HERE}",
            f"-DTEST_MASK={case}",
            str(asm.resolve()),
            "-Wall",
            "-Wextra",
            "-Werror",
            "-Wno-unused-function",
        ]
        ident = "zero_" + name
        candidates.build(ident, {**common, file: injected if case else text}, flags)
        lib = bench.library(ident)
        verify.loaded(lib, code, both)
        libs[name] = lib
    return libs


def inputs(dev):
    for group, name, img, files in load(kinds=("fast",)):
        yield group, name, img, files["fast"]
    if not dev:
        for record in diagnostic():
            yield (
                "diagnostic",
                record["id"],
                qoi.read_png(record),
                qoi.source_data(record)["fast"],
            )


def run(args, libs):
    rng = random.Random(427119)
    ref = bench.Codec(bench.stock, 1, 1)
    report = []
    data = args.dest / "inside.jsonl.gz"
    with gzip.open(data, "wt", encoding="utf-8") as file:
        for run in range(args.passes):
            for mode in (0, 1):
                for threads in (1, 0):
                    enc = {k: bench.Codec(v, mode, threads) for k, v in libs.items()}
                    total = {k: 0.0 for k in libs}
                    count = 0
                    for group, name, img, fast in inputs(args.dev):
                        expected = (
                            fast if mode == 0 else enc["production"].encode(img, True)
                        )
                        out = C.create_string_buffer(len(img[2]))
                        decode_ms(ref, img, expected, out, 1)
                        times = {k: [] for k in libs}
                        keys = list(libs)
                        rng.shuffle(keys)
                        for k in keys:
                            if enc[k].encode(img, True) != expected:
                                raise ValueError(
                                    (
                                        k,
                                        mode,
                                        threads,
                                        group,
                                        name,
                                        "different WebP bytes",
                                    )
                                )
                        loops = max(1, min(12, 65536 // (img[0] * img[1])))
                        for _ in range(args.rounds):
                            rng.shuffle(keys)
                            for k in keys:
                                times[k].append(
                                    encode_ms(enc[k], img, len(expected), loops)
                                )
                        medians = {k: statistics.median(v) for k, v in times.items()}
                        for k in libs:
                            total[k] += medians[k]
                        file.write(
                            json.dumps(
                                dict(
                                    run=run,
                                    mode=mode,
                                    threads=threads,
                                    group=group,
                                    name=name,
                                    pixels=img[0] * img[1],
                                    bytes=len(expected),
                                    loops=loops,
                                    ms=times,
                                )
                            )
                            + "\n"
                        )
                        count += 1
                    file.flush()
                    print(
                        run,
                        mode,
                        threads,
                        count,
                        {k: round(v, 3) for k, v in total.items()},
                        flush=True,
                    )
                    report.append(
                        dict(run=run, mode=mode, threads=threads, count=count, ms=total)
                    )
    result = dict(
        equal64=verify.DIGEST,
        neighbors=verify.BOTH_DIGEST,
        rounds=args.rounds,
        passes=args.passes,
        results=report,
    )
    (args.dest / "inside.json").write_text(json.dumps(result, indent=2) + "\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--zero", default="zero")
    parser.add_argument("--src", type=Path, default=Path("native"))
    parser.add_argument("--dest", type=Path, default=Path(".work/zero"))
    parser.add_argument("--passes", type=int, default=3)
    parser.add_argument("--rounds", type=int, default=7)
    parser.add_argument(
        "--dev", action="store_true", help="only the 64 development images"
    )
    args = parser.parse_args()
    args.dest.mkdir(exist_ok=True, parents=True)
    if args.rounds < 1 or args.passes < 1:
        parser.error("Choose at least one pass and one round.")
    run(args, build(args.zero, args.dest, args.src))


if __name__ == "__main__":
    main()
