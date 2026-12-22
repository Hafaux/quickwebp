"""Time both latency and cumulative process CPU use on the fixed 96-image sample."""

import argparse
import ctypes as C
import gzip
import json
import random
import subprocess
from pathlib import Path
from statistics import median

import measure as m
from analyze import EXTERNAL
from implementations import codec, encoders
from results_dir import artifact

WRITE = (
    "Fast 1",
    "Fast 2",
    "Fast auto",
    "Compact 1",
    "Compact auto",
    "WLL Fast",
    "image-webp",
)
READ = ("Quick 1", "Quick 2", "Quick auto", "WPD 1", "WPD 2", "WPD auto", "libwebp")
vp, i, n, u64 = C.c_void_p, C.c_int, C.c_size_t, C.c_uint64


class Implementation(C.Structure):
    _fields_ = [
        ("encode", vp),
        ("release", vp),
        ("decode", vp),
        ("ctx", vp),
        ("mode", i),
    ]

    def __init__(self, c):
        self.codec = c  # Own the context as long as any of its pointers are in use.
        lib = c.lib
        super().__init__(
            C.cast(lib.encode_image, vp),
            C.cast(lib.release_image, vp),
            C.cast(lib.decode_image, vp),
            c.ctx,
            c.mode,
        )


def build():
    p = Path(".work/cpu")
    p.mkdir(parents=True, exist_ok=True)
    lib = p / "cost.dylib"
    subprocess.run(
        [
            "clang",
            "-std=c11",
            "-O3",
            "-mcpu=native",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-dynamiclib",
            "workbench/cpu.c",
            "-o",
            lib,
        ],
        check=True,
    )
    fn = C.CDLL(str(lib.resolve())).measure_work
    fn.argtypes = [C.POINTER(Implementation), vp, i, i, vp, n, vp, i, C.POINTER(u64)]
    fn.restype = i
    return fn


def trial(fn, image, files, enc, dec, reference, rng):
    w, h, raw = image
    out = C.create_string_buffer(len(raw))
    result = (u64 * 2)()
    loops = min(128, max(1, (131072 + w * h - 1) // (w * h)))
    sample = {}
    sizes = {}
    compact = None
    for name in m.ordered(enc, rng):
        data = enc[name].codec.encode(image, True)
        kind = encoders[name][3]
        if kind == "compact" and compact is None:
            compact = data
            reference.decode(image, data, out)
            if out.raw != raw:
                raise ValueError(f"{name} reference")
        elif data != (compact if kind == "compact" else files[kind]):
            raise ValueError(f"{name} different bytes")
        sizes[name] = len(data)
    for op in m.ordered(("encode", *EXTERNAL), rng):
        payload = files.get(op)
        group = dec if payload else enc
        timings = {name: [] for name in group}
        for rep in range(m.ROUNDS + 1):
            for key in m.ordered(group, rng):
                imp = group[key]
                count = loops if rep else 1
                length = len(payload) if payload else sizes[key]
                if not fn(C.byref(imp), raw, w, h, payload, length, out, count, result):
                    raise ValueError(
                        (op, key, w, h, "unexpected size, pixels or clock")
                    )
                if payload:
                    # WPD borrows both buffers through opening its next input.
                    imp.codec._borrow = (payload, out)
                if rep:
                    timings[key].append([x / (count * 1e6) for x in result])
        sample[op] = timings
    return dict(loops=loops, ms=sample)


def summarize(rows, seeds):
    report = {}
    groups = {
        "encode": ("encode",),
        "external_decode": EXTERNAL,
        **{k: (k,) for k in EXTERNAL},
    }
    for label, inputs in groups.items():
        stats = report[label] = {}
        for name in WRITE if label == "encode" else READ:
            totals = []
            for seed in seeds:
                block = [r for r in rows if r["seed"] == seed]
                totals.append(
                    [
                        sum(
                            median(item[d] for item in r["ms"][op][name])
                            for op in inputs
                            for r in block
                        )
                        for d in (0, 1)
                    ]
                )
            clock, cpu = map(median, zip(*totals))
            stats[name] = dict(
                wall_ms=clock,
                cpu_ms=cpu,
                cpu_per_wall=cpu / clock,
                passes_wall_cpu_ms=totals,
            )
    return report


def run(smoke):
    fn = build()
    records = m.records("qoi", api=True)
    seeds = m.SEEDS[:1] if smoke else m.SEEDS
    if len(records) != 96:
        raise ValueError("Incomplete fixed sample")
    if smoke:
        records = records[:2]
    rows = []
    for seed in seeds:
        rng = random.Random(seed)
        enc = {k: Implementation(codec(k, True)) for k in WRITE}
        dec = {k: Implementation(codec(k, False)) for k in READ}
        reference = codec("libwebp", False)
        for rec in m.ordered(records, rng):
            image, files = m.read(rec)
            item = trial(fn, image, files, enc, dec, reference, rng)
            rows.append(
                dict(
                    name=rec["name"],
                    pool=rec["pool"],
                    seed=seed,
                    w=rec["w"],
                    h=rec["h"],
                    **item,
                )
            )
        print("Finished seed", seed, flush=True)
    report = summarize(rows, seeds)
    for label in ("encode", "external_decode"):
        for key, record in report[label].items():
            print(
                label,
                key,
                *(round(record[k], 3) for k in ("wall_ms", "cpu_ms", "cpu_per_wall")),
            )
    if not smoke:
        meta = dict(
            notes="Native warm calls in milliseconds. Cumulative CPU time covers all threads of the process. It is not a measurement of energy.",
            images=len(records),
            seeds=seeds,
            rounds=m.ROUNDS,
            stats=report,
        )
        artifact("cpu.json").write_text(json.dumps(meta, indent=2) + "\n")
        with gzip.open(artifact("cpu.jsonl.gz"), "wt") as f:
            for row in rows:
                print(json.dumps(row, separators=(",", ":")), file=f)


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--smoke", action="store_true")
    run(p.parse_args().smoke)
